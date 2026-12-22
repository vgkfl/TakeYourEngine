#pragma once
#include "../ProjectSources.hpp"
#include <charconv>
#include <fstream>

namespace tye::package::format {
inline tye::Result<std::string> ReadDiscoveryInput(const std::filesystem::path& input) {
    std::ifstream stream(input,std::ios::binary|std::ios::ate);
    const auto bytes=stream.tellg();
    if(!stream || bytes<0 || bytes>16*1024*1024)
        return tye::Result<std::string>::Failure("project.discovery_input_invalid","Discovery input is unavailable or exceeds capacity.");
    std::string contents(static_cast<std::size_t>(bytes),'\0');stream.seekg(0);
    if(!stream.read(contents.data(),bytes) || stream.peek()!=std::char_traits<char>::eof())
        return tye::Result<std::string>::Failure("project.discovery_input_invalid","Discovery input could not be read completely.");
    return tye::Result<std::string>::Success(std::move(contents));
}
// The source planner needs physical directories while compiling. At runtime
// the same package can move to a new Hub release after a module-only link.
// Normalize only planner-owned path fields. Keep the project root, package
// configurations, file lists and independent input hashes exact.
inline void NormalizeReleasePaths(Json& inventory) {
    auto* plan = inventory.AsObject();
    if (!plan) return;
    auto root = plan->find("sharedModules");
    if (root == plan->end() || !root->second.AsString()) return;
    const auto prefix = *root->second.AsString() + "/";
    if (prefix.size() <= 1 || prefix.front() != '/') return;
    const auto normalize = [&](Json& field) {
        const auto* path = field.AsString();
        if (path && path->starts_with(prefix))
            field = Json("shared:" + path->substr(prefix.size()));
    };
    for (const auto key : {"owners", "files", "rules"}) {
        auto list = plan->find(key);
        if (list == plan->end() || !list->second.AsArray()) continue;
        for (auto& item : *list->second.AsArray()) {
            if (auto* object = item.AsObject()) {
                for (const auto name : {"root", "sourceRoot", "path"})
                    if (auto it = object->find(name); it != object->end()) normalize(it->second);
            } else normalize(item);
        }
    }
    plan->erase(root);
}

// Consume a prepared authoring result. No rule execution or domain tags live
// in ProjectManager; all entries still pass the original profile/Host validators.
inline bool ApplyDiscoveredAssembly(const std::filesystem::path& root,
    const Json::Object& project, Json::Object& profile, const InputTracker& track,
    tye::abi::ModuleError* error, const std::filesystem::path& releaseModules = {}) {
    const auto* configured=Find(profile,"discovery");
    if(!configured)return true;
    const auto reject=[&](std::string_view message) {
        tye::abi::SetModuleError(error,"project.discovery_invalid",message);return false;
    };
    const auto* logical=configured->AsString();std::filesystem::path path;
    if(!logical || !ResolvePlanInput(root,*logical,path,error,"project.discovery_path_invalid",track))return false;
    Json::Object active;std::string failure,code;
    if(!LoadObject(path,active,failure,code) || !Schema(active,1))return reject("Build a valid discovery result before opening this profile.");
    std::string scope,projectRoot;
    if(!RequiredString(active,"scope",scope) || scope!="runtime")
        return reject("The launch profile needs runtime discovery. Rebuild the project's runtime target.");
    if(!RequiredString(active,"projectRoot",projectRoot) || projectRoot!=root.string())
        return reject("Project location differs from the build record. Rebuild the project in this folder to refresh runtime discovery.");
    const auto* inventory=Find(active,"sourceInventory");
    std::string expected,current;
    if(!inventory || !inventory->AsObject())return reject("Discovery source inventory is missing.");
    auto prepared = *inventory;
    auto selected = tye::project::sources::Collect(root,project,profile,releaseModules);
    NormalizeReleasePaths(prepared);
    NormalizeReleasePaths(selected);
    AppendJson(expected,prepared);
    AppendJson(current,selected);
    if(expected!=current)return reject("Selected package/source inventory changed; rebuild discovery.");
    const auto* checksValue=Find(active,"inputChecks");
    const auto* checks=checksValue?checksValue->AsArray():nullptr;
    if(!checks || checks->size()>65536)return reject("Discovery input checks are missing or exceed capacity.");
    for(const auto& value:*checks) {
        const auto* check=value.AsObject();std::string logicalInput,hash;
        if(!check || !Only(*check,{"path","hash"}) || !RequiredString(*check,"path",logicalInput) ||
            !RequiredString(*check,"hash",hash) || hash.size()!=16)return reject("Invalid discovery input check.");
        std::filesystem::path input;
        const bool shared = IsSharedPackage(logicalInput);
        if (shared && releaseModules.empty()) return reject("A shared discovery input needs the selected Hub release.");
        if (!ResolvePlanInput(shared ? releaseModules : root,
                std::string_view(logicalInput).substr(shared ? 7 : 0), input, error,
                "project.discovery_input_invalid",track)) return false;
        auto contents=ReadDiscoveryInput(input);
        std::uint64_t expectedHash=0;
        const auto parsed=std::from_chars(hash.data(),hash.data()+hash.size(),expectedHash,16);
        if(parsed.ec!=std::errc{} || parsed.ptr!=hash.data()+hash.size())
            return reject("Invalid discovery hash. Rebuild the project.");
        if(!contents)return reject("Cannot read discovery input: "+logicalInput);
        if(tye::MakeTypeId(contents.Value())!=expectedHash)
            return reject("Rebuild the project. Discovery input changed: "+logicalInput);
    }
    const auto* assemblyValue=Find(active,"assembly");
    const auto* assembly=assemblyValue?assemblyValue->AsObject():nullptr;
    if(!assembly || !Only(*assembly,{"modules","resources"}))return reject("Discovery assembly is invalid.");
    const auto merge=[&](Json::Object& destination,const Json::Object& addition,
        std::string_view key,std::string_view identity,bool explicitWins) {
        auto target=destination.find(key);const auto* addedValue=Find(addition,key);
        auto* targetArray=target==destination.end()?nullptr:target->second.AsArray();
        const auto* added=addedValue?addedValue->AsArray():nullptr;
        if(!targetArray || !added)return false;
        std::map<std::string,std::string> seen;
        for(const auto& item:*targetArray) {
            std::string id,text;
            if(!item.AsObject() || !RequiredString(*item.AsObject(),identity,id))return false;
            AppendJson(text,item);if(!seen.emplace(id,text).second)return false;
        }
        const auto explicitEntries=seen;
        for(const auto& item:*added) {
            std::string id,text;
            if(!item.AsObject() || !RequiredString(*item.AsObject(),identity,id))return false;
            if(explicitWins && explicitEntries.contains(id))continue;
            AppendJson(text,item);
            const auto [old,inserted]=seen.emplace(id,text);
            if(!inserted && old->second!=text)return false;
            if(inserted)targetArray->push_back(item);
        }
        return true;
    };
    auto target=profile.find("resources");const auto* resourceValue=Find(*assembly,"resources");
    auto* resources=target==profile.end()?nullptr:target->second.AsObject();
    const auto* added=resourceValue?resourceValue->AsObject():nullptr;
    if(!resources || !added || !Only(*added,{"dataCatalogs","importers","representations"}) ||
        !merge(profile,*assembly,"modules","manifest",false) ||
        !merge(*resources,*added,"dataCatalogs","id",false) ||
        !merge(*resources,*added,"importers","id",false) ||
        !merge(*resources,*added,"representations","stableType",true))
        return reject("Conflicting discovery registrations require an explicit project provider selection.");
    return true;
}
}

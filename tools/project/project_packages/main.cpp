// Offline frontend of the same ProjectManager owner implementation.
#include TYE_PROJECT_MANAGER_MODULE_SOURCE
#include "../../../engine/source/Bootstrapper/default/service/SharedEngineRelease.hpp"
#include <iostream>
#include <sstream>
namespace {
bool SamePackageFiles(const std::filesystem::path& left,const std::filesystem::path& right) {
    const auto inventory=[](const std::filesystem::path& root) {
        std::map<std::filesystem::path,std::uintmax_t> files;
        for(const auto& entry:std::filesystem::recursive_directory_iterator(root)) {
            const auto status=entry.symlink_status();
            if(std::filesystem::is_directory(status))continue;
            if(!std::filesystem::is_regular_file(status))throw std::runtime_error("Package input contains unsupported files");
            files.emplace(entry.path().lexically_relative(root),entry.file_size());
        }return files;
    };
    const auto files=inventory(left);if(files!=inventory(right))return false;
    for(const auto& [path,size]:files) {
        std::ifstream a(left/path,std::ios::binary),b(right/path,std::ios::binary);
        if(!a||!b)throw std::runtime_error("Cannot read package content");
        std::array<char,65536> x{},y{};
        while(a){a.read(x.data(),x.size());b.read(y.data(),y.size());if(a.gcount()!=b.gcount()||!std::equal(x.begin(),x.begin()+a.gcount(),y.begin()))return false;}
        if(!a.eof()||!b.eof())throw std::runtime_error("Cannot finish package content comparison");
    }return true;
}
}
int main(int argc,char** argv){
    try {
        std::string root,profile,discovery,updateSource,expectedVersion;std::vector<std::string> install,enable,disable;
        for(int i=1;i<argc;i+=2){if(i+1==argc)throw std::runtime_error("Missing package author option");std::string_view key=argv[i];if(key=="--project-root"&&root.empty())root=argv[i+1];else if(key=="--profile"&&profile.empty())profile=argv[i+1];else if(key=="--discovery"&&discovery.empty())discovery=argv[i+1];else if(key=="--install")install.emplace_back(argv[i+1]);else if(key=="--enable")enable.emplace_back(argv[i+1]);else if(key=="--disable")disable.emplace_back(argv[i+1]);else if(key=="--update"&&updateSource.empty())updateSource=argv[i+1];else if(key=="--expected-version"&&expectedVersion.empty())expectedVersion=argv[i+1];else throw std::runtime_error("Unknown/repeated package author option");}
        if(updateSource.empty()!=expectedVersion.empty())throw std::runtime_error("--update requires --expected-version");
        if(!updateSource.empty()&&(!install.empty()||!enable.empty()||!disable.empty()||!discovery.empty()))
            throw std::runtime_error("Use separate authoring and lifecycle calls: disable, update, then enable");
        auto canonical=tye::project::CanonicalizeApprovedRoot(std::filesystem::path(root));if(!canonical)throw std::runtime_error(std::string(canonical.GetError().Message()));
        const auto projectRoot=canonical.Value();root=projectRoot.string();tye::abi::ModuleError error{};
        auto api=Packages.Interface();
        for(const auto& source:install) {
            Json::Object catalog;std::unordered_map<std::string,PluginPackage> installed;
            if(!LoadInstalledPlugins(projectRoot,true,catalog,installed,&error))throw std::runtime_error(std::string(error.Code)+": "+error.Message);
            Json::Object descriptor;std::string failure,code;
            if(!LoadObject(std::filesystem::path(source)/"plugin.json",descriptor,failure,code))throw std::runtime_error(failure);
            PluginPackage package;if(!ParsePluginPackage(descriptor,package,&error))throw std::runtime_error(error.Message);
            if(installed.contains(package.Id)) {
                if(installed.at(package.Id).Version!=package.Version)throw std::runtime_error("Installed package version differs; use the explicit inactive lifecycle update");
                const auto current=projectRoot/tye::project::layout::Packages/std::filesystem::path(installed.at(package.Id).Manifest).parent_path();
                if(!SamePackageFiles(source,current))throw std::runtime_error("Installed package content differs; use the explicit inactive lifecycle update");
                continue;
            }
            if(!api.InstallLocal(api.Context,{root.data(),root.size()},{source.data(),source.size()},&error))throw std::runtime_error(std::string(error.Code)+": "+error.Message);
        }
        if(!updateSource.empty()) {
            const auto lifecycle=Packages.Lifecycle();
            if(!lifecycle.UpdateLocal(lifecycle.Context,{root.data(),root.size()},
                {updateSource.data(),updateSource.size()},{expectedVersion.data(),expectedVersion.size()},&error))
                throw std::runtime_error(std::string(error.Code)+": "+error.Message);
        }
        if(!enable.empty() || !disable.empty() || !discovery.empty()) {
            Json::Object project;std::string failure,code;
            if(!LoadObject(projectRoot/tye::project::layout::Manifest,project,failure,code))throw std::runtime_error(failure);
            if(profile.empty()&&!RequiredString(project,"defaultLaunchProfile",profile))throw std::runtime_error("No launch profile");
            std::filesystem::path path;if(!ResolveExisting(projectRoot,profile,path,&error,"project.profile_path_invalid"))throw std::runtime_error(error.Message);
            Json::Object edited;if(!LoadObject(path,edited,failure,code))throw std::runtime_error(failure);
            if(!Schema(edited,5))edited.insert_or_assign("schemaVersion",Json(Json::Number{4,"4"}));
            if(!Find(edited,"enabledPlugins"))edited.emplace("enabledPlugins",Json(Json::Array{}));
            Json::Array worlds;
            if(const auto* list=Find(edited,"worlds");list&&list->AsArray())for(const auto& value:*list->AsArray()){std::string key;if(!value.AsObject()||!RequiredString(*value.AsObject(),"key",key))throw std::runtime_error("Invalid author World");worlds.emplace_back(key);}
            auto* enabled=edited.at("enabledPlugins").AsArray();if(!enabled)throw std::runtime_error("Invalid package selection");
            for(const auto& id:disable)
                std::erase_if(*enabled,[&](const Json& item){std::string key;return item.AsObject()&&RequiredString(*item.AsObject(),"id",key)&&key==id;});
            for(const auto& id:enable) {
                const bool present=std::any_of(enabled->begin(),enabled->end(),[&](const Json& item){std::string key;return item.AsObject()&&RequiredString(*item.AsObject(),"id",key)&&key==id;});
                if(!present)enabled->emplace_back(Json::Object{{"id",Json(id)},{"worlds",Json(worlds)}});
            }
            if(!discovery.empty())edited.insert_or_assign("discovery",Json(discovery));
            else if(!Find(edited,"discovery")) {
                std::ostringstream identity;identity<<std::hex<<tye::MakeTypeId(profile);
                edited.emplace("discovery",Json(".tye/Build/discovery/profile-"+identity.str()+"/runtime/active.json"));
            }
            std::string text;AppendJson(text,Json(edited));
            auto release=tye::service::SharedEngineRelease::OpenForAuthoring(projectRoot);
            if(!release)throw std::runtime_error(std::string(release.GetError().Message()));
            const auto sharedRoot=release.Value()?release.Value()->Modules().string():std::string{};
            project_abi::ProjectOpenRequest request{sizeof(request),View(root),View(profile),View(sharedRoot)};
            auto sink=AuthoringSink(&Manager);project_abi::ProjectProfileEditHandle handle;
            if(!PrepareProfileEdit(&Manager,&request,View(text),&handle,&sink,&error))throw std::runtime_error(std::string(error.Code)+": "+error.Message);
            project_abi::ProjectProfileEditStatus status{};
            if(!CommitProfileEdit(&Manager,handle,&status,&error) || status!=project_abi::ProjectProfileEditStatus::Committed)throw std::runtime_error(std::string(error.Code)+": "+error.Message);
        }
        std::cout<<"Packages installed; selected author profile requires a matching build.\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

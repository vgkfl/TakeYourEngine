#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonString.hpp>
#include "base/ProjectJson.hpp"
#include "base/AuthorFiles.hpp"
#include "base/package/PackageManager.hpp"
#include "base/ProjectSources.hpp"
#include "base/package/AssemblyPlan.hpp"
#include <ProjectManager/include/Interface/tye/project/ProjectSourcePlanApi.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <fcntl.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ProjectManager/include/Support/tye/project/ProjectLayout.hpp>
#include <ProjectManager/include/Support/tye/project/WorldDocument.hpp>

namespace {

namespace project_abi = tye::project::abi;
using namespace tye::project::json;

using FileVersion=tye::project::detail::AuthorFileVersion;

std::optional<FileVersion> ReadFileVersion(const std::filesystem::path& path) {
    struct stat info{};
    if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return {};
    return tye::project::detail::AuthorVersion(info);
}

struct FileObservation final {
    std::filesystem::path Path;
    bool Exists = false;
    std::uintmax_t Size = 0;
    std::filesystem::file_time_type Modified{};
    std::optional<std::string> Content;

    friend bool operator==(
        const FileObservation&,
        const FileObservation&) = default;
};

std::vector<FileObservation> Observe(
    const std::vector<std::filesystem::path>& paths,
    bool captureContent = true) {
    std::vector<FileObservation> result;
    result.reserve(paths.size());
    for (const auto& path : paths) {
        FileObservation observation;
        observation.Path = path;
        std::error_code existsError;
        observation.Exists = std::filesystem::exists(path, existsError) &&
                             !existsError;
        if (observation.Exists) {
            std::error_code sizeError;
            observation.Size = std::filesystem::file_size(path, sizeError);
            if (sizeError) observation.Size = 0;
            std::error_code modifiedError;
            observation.Modified =
                std::filesystem::last_write_time(path, modifiedError);
            if (modifiedError) observation.Modified = {};
            if (captureContent) {
                const auto extension=path.extension().string();
                const bool source=extension==".h" || extension==".hpp" || extension==".c" || extension==".cpp" ||
                    extension==".cc" || extension==".cxx" || extension==".m" || extension==".mm" || extension==".py";
                auto content = source ? tye::package::format::ReadDiscoveryInput(path) : tye::ReadJsonInput(path);
                if (content) observation.Content = std::move(content).Value();
            }
        }
        result.push_back(std::move(observation));
    }
    return result;
}

struct ProjectCandidate final {
    project_abi::ProjectPlanCandidateHandle Handle;
    std::uint64_t ObservedGeneration = 0;
    std::uint64_t Fingerprint = 0;
    std::vector<std::filesystem::path> Inputs;
    std::vector<FileObservation> Observations;
    std::filesystem::path CacheRoot;
    std::filesystem::path ProfilePath;
    std::string ProfileContent;
};

void AppendFingerprint(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}

void AppendFingerprint(std::uint64_t& hash, std::string_view value) noexcept {
    AppendFingerprint(hash, value.size());
    for (const auto character : value) {
        AppendFingerprint(
            hash, static_cast<unsigned char>(character));
    }
}

std::uint64_t CandidateFingerprint(
    project_abi::ProjectPlanCandidateHandle handle,
    std::uint64_t generation,
    const std::vector<FileObservation>& observations) {
    std::uint64_t hash = 1469598103934665603ull;
    AppendFingerprint(hash, handle.Value);
    AppendFingerprint(hash, generation);
    AppendFingerprint(hash, observations.size());
    for (const auto& observation : observations) {
        AppendFingerprint(hash, observation.Path.generic_string());
        AppendFingerprint(hash, observation.Exists ? 1u : 0u);
        AppendFingerprint(
            hash, static_cast<std::uint64_t>(observation.Size));
        AppendFingerprint(
            hash,
            static_cast<std::uint64_t>(
                observation.Modified.time_since_epoch().count()));
        if (observation.Content) AppendFingerprint(hash, *observation.Content);
    }
    return hash == 0 ? 1 : hash;
}

bool InjectFailure(std::string_view stage) noexcept {
    const auto* configured =
        std::getenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
    return configured != nullptr && configured == stage;
}

struct ProjectSession final {
    std::string ProjectRoot;
    std::string SharedModuleRoot;
    std::string LaunchProfile;
    std::filesystem::path ProfilePath;
    std::string ProfileContent;
    std::filesystem::path CacheRoot;
    std::uint64_t ObservedGeneration = 1;
    std::vector<std::filesystem::path> ActiveInputs;
    std::vector<std::filesystem::path> ObservedInputs;
    std::vector<FileObservation> LastObserved;
    std::optional<ProjectCandidate> Candidate;
    bool RefreshPending = false;
    std::uint64_t ActiveBuild = 0;
    std::uint64_t ActiveArtifactGeneration = 0;
    std::string ActiveArtifact;
    std::map<std::string,std::shared_ptr<tye::package::detail::PackageUse>> PackageUses;
    std::shared_ptr<tye::project::detail::AuthorFiles> AuthorFiles;
};

struct ProjectBuild final {
    std::uint64_t Session = 0;
    project_abi::ProjectBuildPhase Phase = project_abi::ProjectBuildPhase::Prepared;
    std::filesystem::path CandidateDirectory;
    std::filesystem::path OutputArtifact;
    std::string DiagnosticCode;
    std::string Diagnostic;
    std::int32_t ExitCode = 0;
    bool HasExitCode = false;
    std::filesystem::path PublishTo;
    std::string PublishManifest;
    std::optional<FileVersion> PublishVersion;
    bool Completing = false;
    bool RetainCandidate = true;
};

struct ProjectProfileEdit final {
    std::filesystem::path ProjectRoot;
    std::filesystem::path ProfilePath;
    std::string Replacement;
    std::string Original;
    std::vector<FileObservation> Inputs;
    std::uint64_t Revision = 1;
    bool RequiresDiscovery = false;
    std::string SharedModuleRoot;
};

struct ProjectManagerState final {
    std::mutex Mutex;
    std::unordered_map<std::uint64_t, ProjectSession> Sessions;
    std::unordered_map<std::uint64_t, ProjectBuild> Builds;
    std::unordered_map<std::uint64_t, ProjectProfileEdit> ProfileEdits;
    std::uint64_t NextSession = 1;
    std::uint64_t NextCandidate = 1;
    std::uint64_t NextBuild = 1;
    std::uint64_t NextProfileEdit = 1;
};

// Private to this provider: counters remain owned and serialized by Manager.
// Zero permanently denies new identities; the final nonzero value is usable.
std::uint64_t TakeProjectIdentity(std::uint64_t& next) noexcept {
    const auto value = next;
    if (value != 0)
        next = value == UINT64_MAX ? 0 : value + 1;
    return value;
}


project_abi::StringView View(std::string_view value) noexcept {
    return {value.data(), value.size()};
}

std::string Copy(project_abi::StringView value) {
    return value.Data == nullptr ? std::string{} : std::string(value.Data, value.Size);
}


bool ParseProjectSettings(
    std::string_view content, Json::Object& project,
    bool& retainHistory, std::string& failure) {
    Json parsed(nullptr);
    if (!Parser(content).Parse(parsed, failure)) return false;
    const auto* object = parsed.AsObject();
    std::string id, name, profile, cacheRoot;
    if (object == nullptr || !Schema(*object, 1.0) ||
        !Only(*object, {"schemaVersion", "id", "name",
                        "defaultLaunchProfile", "cacheRoot", "retainHistory", "sourceRoot", "sharedAssets"}) ||
        !RequiredString(*object, "id", id) ||
        !RequiredString(*object, "name", name) ||
        !RequiredString(*object, "defaultLaunchProfile", profile) ||
        !OptionalString(*object, "cacheRoot", cacheRoot)) {
        failure = "project.json has invalid project identity or settings.";
        return false;
    }
    const auto* setting = Find(*object, "retainHistory");
    const auto* value = setting == nullptr ? nullptr : setting->AsBool();
    if (setting != nullptr && value == nullptr) {
        failure = "project.json retainHistory must be a boolean.";
        return false;
    }
    retainHistory = value != nullptr && *value;
    project = *object;
    return true;
}

std::uint64_t SettingsRevision(std::string_view content) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    AppendFingerprint(hash, content);
    return hash == 0 ? 1 : hash;
}

bool ValidProjectDisplayName(std::string_view value)noexcept{
    if(value.empty() || value.size()>256)return false;
    for(std::size_t i=0;i<value.size();){
        const auto lead=static_cast<unsigned char>(value[i++]);
        if(lead<0x80){if(lead<0x20 || lead==0x7f)return false;continue;}
        unsigned count=0,scalar=0,minimum=0;
        if(lead>=0xc2 && lead<=0xdf){count=1;scalar=lead&31;minimum=0x80;}
        else if(lead>=0xe0 && lead<=0xef){count=2;scalar=lead&15;minimum=0x800;}
        else if(lead>=0xf0 && lead<=0xf4){count=3;scalar=lead&7;minimum=0x10000;}
        else return false;
        if(count>value.size()-i)return false;
        while(count--){const auto next=static_cast<unsigned char>(value[i++]);if((next&0xc0)!=0x80)return false;scalar=(scalar<<6)|(next&63);}
        if(scalar<minimum || scalar>0x10ffff || (scalar>=0xd800 && scalar<=0xdfff) || (scalar>=0x80 && scalar<=0x9f) || scalar==0x2028 || scalar==0x2029)return false;
    }
    return true;
}

bool ResolveExisting(
    const std::filesystem::path& root,
    std::string_view logicalPath,
    std::filesystem::path& output,
    tye::abi::ModuleError* error,
    std::string_view code) {
    auto resolved = tye::project::ResolveExistingPathWithinRoot(
        root, logicalPath);
    if (!resolved) {
        tye::abi::SetModuleError(error, code, resolved.GetError().Message());
        return false;
    }
    output = std::move(resolved).Value();
    return true;
}

bool ResolveCreatable(
    const std::filesystem::path& root,
    std::string_view logicalPath,
    std::filesystem::path& output,
    tye::abi::ModuleError* error,
    std::string_view code) {
    auto resolved = tye::project::ResolveCreatablePathWithinRoot(
        root, logicalPath);
    if (!resolved) {
        tye::abi::SetModuleError(error, code, resolved.GetError().Message());
        return false;
    }
    output = std::move(resolved).Value();
    return true;
}


// An empty owner archive uses the ordinary World assembly path: each installed
// Control starts with its own default state. Never silently drop saved state
// until the corresponding owner restore transaction has been implemented.
bool IsWorldContentFile(const std::filesystem::path& path) {
    auto extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; });
    return extension == ".world";
}

bool ValidateWorldDocument(const std::filesystem::path& path,
                           tye::abi::ModuleError* error) {
    if (!IsWorldContentFile(path)) {
        tye::abi::SetModuleError(error, "project.world_extension_invalid",
            "World content uses the .world extension with JSON encoding.");
        return false;
    }
    auto document=tye::project::ReadWorldDocument(path);
    if(document)return true;
    tye::abi::SetModuleError(error,document.GetError().Code(),document.GetError().Message());
    return false;
}

void TrackPlanInput(
    const std::filesystem::path& path,
    std::vector<std::filesystem::path>& inputs,
    std::vector<FileObservation>* observations) {
    if (std::find(inputs.begin(), inputs.end(), path) != inputs.end()) return;
    inputs.push_back(path);
    if (observations != nullptr)
        observations->push_back(Observe({path}).front());
}

bool ResolvePlanInput(
    const std::filesystem::path& root, std::string_view logicalPath,
    std::filesystem::path& output, tye::abi::ModuleError* error,
    std::string_view code, std::vector<std::filesystem::path>* inputs,
    std::vector<FileObservation>* observations) {
    if (!ResolveExisting(root, logicalPath, output, error, code)) {
        if (inputs != nullptr) {
            auto missing = tye::project::ResolveCreatablePathWithinRoot(root, logicalPath);
            if (missing) TrackPlanInput(missing.Value(), *inputs, observations);
        }
        return false;
    }
    if (inputs != nullptr) TrackPlanInput(output, *inputs, observations);
    return true;
}

std::string CopySharedModuleRoot(const project_abi::ProjectOpenRequest& request) {
    return request.StructSize >= sizeof(request) ? Copy(request.SharedModuleRoot) : std::string{};
}

bool ResolveArtifact(const std::filesystem::path& projectRoot,
    const std::filesystem::path& sharedRoot, std::string_view reference,
    std::filesystem::path& output, tye::abi::ModuleError* error, std::string_view code) {
    constexpr std::string_view prefix = "shared:";
    if (!reference.starts_with(prefix)) return ResolveExisting(projectRoot, reference, output, error, code);
    if (!sharedRoot.is_absolute()) {
        tye::abi::SetModuleError(error, code, "This shared artifact requires an engine release selected at startup.");
        return false;
    }
    return ResolveExisting(sharedRoot, reference.substr(prefix.size()), output, error, code);
}

bool ValidateWorldContent(
    const std::filesystem::path& root, const Json::Object& world,
    project_abi::ProjectPlanSink& sink,
    std::vector<std::filesystem::path>& inputs,
    tye::abi::ModuleError* error,
    std::vector<FileObservation>* observations = nullptr) {
    if (Find(world, "content") == nullptr) return true;
    std::string content;
    if (!RequiredString(world, "content", content)) {
        tye::abi::SetModuleError(error, "project.world_content_invalid",
            "World content must be a non-empty project-relative path.");
        return false;
    }
    auto existing = tye::project::ResolveExistingPathWithinRoot(root, content);
    if (!existing) {
        auto missing = tye::project::ResolveCreatablePathWithinRoot(root, content);
        if (missing) TrackPlanInput(missing.Value(), inputs, observations);
        tye::abi::SetModuleError(error, "project.world_content_path_invalid",
            existing.GetError().Message());
        return false;
    }
    const auto path = std::move(existing).Value();
    TrackPlanInput(path, inputs, observations);
    return ValidateWorldDocument(path, error) &&
        sink.AddInputDependency(sink.Context, View(path.string()), error) != 0;
}

using tye::package::format::PluginPackage;
using tye::package::format::ParsePluginPackage;

bool LoadInstalledPlugins(
    const std::filesystem::path& root, bool allowMissing,
    Json::Object& catalog,
    std::unordered_map<std::string, PluginPackage>& packages,
    tye::abi::ModuleError* error,
    std::vector<std::filesystem::path>* inputs = nullptr,
    std::vector<FileObservation>* observations = nullptr,
    const std::filesystem::path& releaseModules = {}) {
    return tye::package::format::ReadCatalog(root, allowMissing, catalog, packages,
        error, [&](const std::filesystem::path& path) {
            if (inputs) TrackPlanInput(path, *inputs, observations);
        }, releaseModules);
}

bool ReadPluginEnvironment(
    const std::filesystem::path& root, const Json::Object& profile,
    const std::unordered_map<std::string, std::string>& moduleVersions,
    std::unordered_set<std::string>& staticRequirements,
    std::unordered_map<std::string, std::unordered_set<std::string>>& worldRequirements,
    tye::abi::ModuleError* error,
    std::vector<std::filesystem::path>& inputs,
    std::vector<FileObservation>* observations, bool authoring,
    const std::filesystem::path& releaseModules) {
    const auto* enabledValue = Find(profile, "enabledPlugins");
    const auto* enabled = enabledValue == nullptr ? nullptr : enabledValue->AsArray();
    if (enabled == nullptr) {
        tye::abi::SetModuleError(error, "project.plugins_invalid",
            "Profile schema 4 requires an enabledPlugins array.");
        return false;
    }
    if (enabled->empty()) return true;

    Json::Object catalog;
    std::unordered_map<std::string, PluginPackage> packages;
    if (!LoadInstalledPlugins(root, false, catalog, packages, error,
                              &inputs, observations, releaseModules)) return false;

    std::vector<tye::package::format::PackageSelection> selections;
    if (!tye::package::format::ResolveSelections(profile, packages, selections, error)) return false;
    for (const auto& selection : selections) {
        const auto& id = selection.Id;
        const auto& selectedKeys = selection.Worlds;
        for (const auto& requirement : packages.at(id).Requirements) {
            const auto found = moduleVersions.find(requirement.ModuleId);
            if (!authoring && (found == moduleVersions.end() ||
                found->second != requirement.Version)) {
                tye::abi::SetModuleError(error, "project.plugin_module_unavailable",
                    "A plugin needs a listed module at its exact required version: " +
                        id + " -> " + requirement.ModuleId);
                return false;
            }
            if (requirement.Static) {
                staticRequirements.insert(requirement.ModuleId);
            } else {
                if (selectedKeys.empty()) {
                    tye::abi::SetModuleError(error, "project.plugin_world_missing",
                        "A plugin with World module requirements needs a selected World.");
                    return false;
                }
                for (const auto& key : selectedKeys)
                    worldRequirements[key].insert(requirement.ModuleId);
            }
        }
    }
    return true;
}

bool SinkReady(const project_abi::ProjectPlanSink& sink) noexcept {
    return sink.StructSize >= sizeof(project_abi::ProjectPlanSink) &&
           sink.Context != nullptr && sink.SetIdentity != nullptr &&
           sink.SetCacheRoot != nullptr &&
           sink.AddInputDependency != nullptr &&
           sink.SetResourceRoots != nullptr && sink.AddDataCatalog != nullptr &&
           sink.SetResourceUpdatePolicy != nullptr &&
           sink.AddImporter != nullptr && sink.AddModule != nullptr &&
           sink.AddStaticInstall != nullptr && sink.AddWorld != nullptr &&
           sink.AddWorldInstall != nullptr && sink.AddResourceRepresentation != nullptr &&
           sink.AddWorldCommandPortDependency != nullptr &&
           sink.SetWorldStartActive != nullptr &&
           sink.AddWorldOptionalCommand != nullptr;
}

struct PlanSinkAttempt final {
    project_abi::ProjectPlanSink Original;
    bool* RetryPreparation;
    std::unordered_set<std::string> Dependencies;

    template <auto Operation, typename... Arguments>
    static std::uint32_t Forward(void* context, Arguments... arguments) noexcept {
        auto& attempt = *static_cast<PlanSinkAttempt*>(context);
        const auto accepted = (attempt.Original.*Operation)(attempt.Original.Context, arguments...);
        if (!accepted && attempt.RetryPreparation) *attempt.RetryPreparation = true;
        return accepted;
    }

    static std::uint32_t Dependency(void* context,project_abi::StringView path,tye::abi::ModuleError* error)noexcept {
        auto& attempt=*static_cast<PlanSinkAttempt*>(context);
        try {
            auto name=Copy(path);
            if(attempt.Dependencies.contains(name))return 1;
            const auto accepted=Forward<&project_abi::ProjectPlanSink::AddInputDependency>(context,path,error);
            if(accepted)attempt.Dependencies.insert(std::move(name));
            return accepted;
        }catch(...) {
            if(attempt.RetryPreparation)*attempt.RetryPreparation=true;
            tye::abi::SetModuleError(error,"project.input_dependency_prepare_failed","Cannot prepare the unique project input dependencies.");return 0;
        }
    }

    project_abi::ProjectPlanSink Sink() noexcept {
        auto sink = Original;
        sink.Context = this;
        sink.SetIdentity = &Forward<&project_abi::ProjectPlanSink::SetIdentity>;
        sink.SetCacheRoot = &Forward<&project_abi::ProjectPlanSink::SetCacheRoot>;
        sink.AddInputDependency = &Dependency;
        sink.SetResourceRoots = &Forward<&project_abi::ProjectPlanSink::SetResourceRoots>;
        sink.SetResourceUpdatePolicy = &Forward<&project_abi::ProjectPlanSink::SetResourceUpdatePolicy>;
        sink.AddDataCatalog = &Forward<&project_abi::ProjectPlanSink::AddDataCatalog>;
        sink.AddImporter = &Forward<&project_abi::ProjectPlanSink::AddImporter>;
        sink.AddModule = &Forward<&project_abi::ProjectPlanSink::AddModule>;
        sink.AddStaticInstall = &Forward<&project_abi::ProjectPlanSink::AddStaticInstall>;
        sink.AddWorld = &Forward<&project_abi::ProjectPlanSink::AddWorld>;
        sink.AddWorldInstall = &Forward<&project_abi::ProjectPlanSink::AddWorldInstall>;
        sink.AddResourceRepresentation = &Forward<&project_abi::ProjectPlanSink::AddResourceRepresentation>;
        sink.AddWorldCommandPortDependency = &Forward<&project_abi::ProjectPlanSink::AddWorldCommandPortDependency>;
        sink.SetWorldStartActive = &Forward<&project_abi::ProjectPlanSink::SetWorldStartActive>;
        sink.AddWorldOptionalCommand = &Forward<&project_abi::ProjectPlanSink::AddWorldOptionalCommand>;
        return sink;
    }
};

using ModuleDependencies=std::unordered_map<std::string,std::vector<std::string>>;
bool OrderWorldInstall(const Json::Object& world,std::vector<std::string>& install,
    const ModuleDependencies& modules,tye::abi::ModuleError* error) {
    const std::unordered_set<std::string> selected(install.begin(),install.end());
    std::unordered_map<std::string,std::set<std::string>> prerequisites;
    for(const auto& id:install)if(const auto found=modules.find(id);found!=modules.end())
        for(const auto& dependency:found->second)if(dependency!=id && selected.contains(dependency))prerequisites[id].insert(dependency);
    if(const auto* edges=Find(world,"commandPortDependencies");edges && edges->AsArray())
        for(const auto& value:*edges->AsArray())if(const auto* edge=value.AsObject()) {
            std::string activation,first,second;
            if(!OptionalString(*edge,"activationModule",activation) || activation.empty() ||
                !RequiredString(*edge,"firstModule",first) || !RequiredString(*edge,"secondModule",second))continue;
            for(const auto& provider:{first,second})
                if(provider!=activation && selected.contains(provider))prerequisites[activation].insert(provider);
        }
    std::vector<std::string> ordered;ordered.reserve(install.size());
    std::unordered_set<std::string> ready;std::vector<bool> emitted(install.size());
    while(ordered.size()!=install.size()) {
        bool progress=false;
        for(std::size_t i=0;i<install.size();++i) {
            if(emitted[i])continue;
            const auto& needs=prerequisites[install[i]];
            if(!std::all_of(needs.begin(),needs.end(),[&](const auto& id){return ready.contains(id);}))continue;
            ordered.push_back(install[i]);ready.insert(install[i]);emitted[i]=true;progress=true;
        }
        if(!progress){tye::abi::SetModuleError(error,"project.world_install_dependency_cycle",
            "World module requirements and command activation prerequisites form an installation cycle.");return false;}
    }
    install=std::move(ordered);return true;
}

std::uint32_t EmitPlan(
    const project_abi::ProjectOpenRequest* request,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error,
    std::vector<std::filesystem::path>* inputs,
    std::filesystem::path* outputCacheRoot,
    const std::string* profileOverride = nullptr,
    std::filesystem::path* outputProfilePath = nullptr,
    std::string* outputProfileContent = nullptr,
    std::filesystem::path* outputProjectRoot = nullptr,
    std::vector<FileObservation>* inputObservations = nullptr,
    bool* retryPreparation = nullptr, bool authoring = false,
    bool editing = false, bool* requiresDiscovery = nullptr) noexcept {
    if (retryPreparation) *retryPreparation = false;
    try {
        if (request == nullptr || request->StructSize < project_abi::ProjectOpenRequestPrefix ||
            sink == nullptr || !SinkReady(*sink) || inputs == nullptr ||
            outputCacheRoot == nullptr) {
            tye::abi::SetModuleError(
                error, "project.plan_request_invalid",
                "ProjectManager requires a complete request and ProjectPlanSink.");
            return 0;
        }
        PlanSinkAttempt attempt{*sink, retryPreparation,{}};
        auto forwarded = attempt.Sink();
        sink = &forwarded;
        const auto requestedRoot =
            std::filesystem::path(Copy(request->ProjectRoot));
        if (!requestedRoot.is_absolute()) {
            tye::abi::SetModuleError(
                error, "project.root_invalid",
                "ProjectManager requires a host-resolved absolute project root.");
            return 0;
        }
        auto canonicalRoot =
            tye::project::CanonicalizeApprovedRoot(requestedRoot);
        if (!canonicalRoot) {
            tye::abi::SetModuleError(
                error, "project.root_invalid",
                canonicalRoot.GetError().Message());
            return 0;
        }
        const auto root = std::move(canonicalRoot).Value();
        const auto sharedRoot = std::filesystem::path(CopySharedModuleRoot(*request));
        if (outputProjectRoot != nullptr) *outputProjectRoot = root;
        Json::Object project;
        std::string failure;
        std::string inputErrorCode;
        std::filesystem::path projectPath;
        if (!ResolveExisting(
                root, tye::project::layout::Manifest, projectPath, error,
                "project.manifest_path_invalid")) {
            return 0;
        }
        inputs->clear();
        if (inputObservations != nullptr) inputObservations->clear();
        TrackPlanInput(projectPath, *inputs, inputObservations);
        if (!LoadObject(projectPath, project, failure, inputErrorCode) ||
            !Schema(project, 1.0) || !Only(
                project,
                {"schemaVersion", "id", "name", "defaultLaunchProfile",
                 "cacheRoot", "retainHistory", "sourceRoot", "sharedAssets"})) {
            tye::abi::SetModuleError(
                error, inputErrorCode.empty() ? "project.manifest_invalid" : inputErrorCode,
                failure.empty() ? "project.json is invalid." : failure);
            return 0;
        }
        std::string id;
        std::string name;
        std::string defaultProfile;
        std::string cacheRoot;
        const auto* retainHistory = Find(project, "retainHistory");
        if (!RequiredString(project, "id", id) ||
            !RequiredString(project, "name", name) ||
            !RequiredString(project, "defaultLaunchProfile", defaultProfile) ||
            !OptionalString(project, "cacheRoot", cacheRoot) ||
            (retainHistory != nullptr && retainHistory->AsBool() == nullptr)) {
            tye::abi::SetModuleError(
                error, "project.manifest_invalid",
                "project.json requires id, name and defaultLaunchProfile strings.");
            return 0;
        }
        if (cacheRoot.empty()) cacheRoot = tye::project::layout::Cache;
        const auto requestedProfile = Copy(request->LaunchProfile);
        std::filesystem::path profilePath;
        if (!ResolvePlanInput(
                root,
                requestedProfile.empty() ? defaultProfile : requestedProfile,
                profilePath, error, "project.profile_path_invalid",
                inputs, inputObservations)) {
            return 0;
        }
        if (outputProfilePath != nullptr) *outputProfilePath = profilePath;
        Json::Object profile;
        bool profileLoaded = false;
        if (profileOverride == nullptr) {
            auto content = tye::ReadJsonInput(profilePath);
            if (!content) {
                inputErrorCode = content.GetError().Code();
                failure = content.GetError().Message();
            } else {
                Json parsed(nullptr);
                profileLoaded = Parser(content.Value()).Parse(parsed, failure);
                const auto* object = profileLoaded ? parsed.AsObject() : nullptr;
                profileLoaded = object != nullptr;
                if (profileLoaded) {
                    profile = *object;
                    if (outputProfileContent != nullptr)
                        *outputProfileContent = std::move(content).Value();
                } else if (failure.empty()) {
                    failure = "The launch profile root must be an object.";
                }
            }
        } else {
            auto checked = tye::CheckJsonInputLimits(*profileOverride, profilePath.string());
            if (!checked) {
                inputErrorCode = checked.GetError().Code();
                failure = checked.GetError().Message();
            } else {
                Json root(nullptr);
                profileLoaded = Parser(*profileOverride).Parse(root, failure);
                const auto* object = profileLoaded ? root.AsObject() : nullptr;
                profileLoaded = object != nullptr;
                if (profileLoaded) profile = *object;
                else if (failure.empty()) failure = "The launch profile root must be an object.";
            }
        }
        const bool worldFileProfile = profileLoaded && Schema(profile, 5.0);
        const bool pluginProfile = profileLoaded && (Schema(profile, 4.0) || worldFileProfile);
        if (!profileLoaded || (!Schema(profile, 3.0) && !pluginProfile) ||
            (pluginProfile
                ? !Only(profile, {"schemaVersion", "id", "resources", "modules",
                                  "staticInstall", "worlds", "enabledPlugins", "discovery"})
                : !Only(profile, {"schemaVersion", "id", "resources", "modules",
                                  "staticInstall", "worlds", "discovery"}))) {
            tye::abi::SetModuleError(
                error, inputErrorCode.empty() ? "project.profile_invalid" : inputErrorCode,
                failure.empty() ? "The launch profile is invalid." : failure);
            return 0;
        }
        const bool draftDiscovery = editing && Find(profile,"discovery");
        if(requiresDiscovery)*requiresDiscovery=draftDiscovery;
        const auto discoveryInputBegin=inputs->size();
        if(!authoring && !draftDiscovery && !tye::package::format::ApplyDiscoveredAssembly(root,project,profile,
            [&](const std::filesystem::path& path){TrackPlanInput(path,*inputs,inputObservations);},
            error,sharedRoot))return 0;
        for(auto i=discoveryInputBegin;i<inputs->size();++i)
            if(!sink->AddInputDependency(sink->Context,View((*inputs)[i].string()),error))return 0;
        std::string profileId;
        if (!RequiredString(profile, "id", profileId)) {
            tye::abi::SetModuleError(error, "project.profile_invalid", "A launch profile requires an id.");
            return 0;
        }
        if (sink->SetIdentity(sink->Context, View(id), View(name), error) == 0) return 0;
        std::filesystem::path cachePath;
        if (!ResolveCreatable(
                root, cacheRoot, cachePath, error,
                "project.cache_path_invalid")) {
            return 0;
        }
        const auto normalizedCacheRoot = cachePath.string();
        if (sink->SetCacheRoot(
                sink->Context, View(normalizedCacheRoot), error) == 0 ||
            sink->AddInputDependency(
                sink->Context, View(projectPath.string()), error) == 0 ||
            sink->AddInputDependency(
                sink->Context, View(profilePath.string()), error) == 0) {
            return 0;
        }

        const auto* resourcesValue = Find(profile, "resources");
        const auto* resources = resourcesValue == nullptr ? nullptr : resourcesValue->AsObject();
        if (resources == nullptr || !Only(
                *resources,
                {"assetRoot", "updates", "dataCatalogs", "importers", "representations"})) {
            tye::abi::SetModuleError(error, "project.resources_invalid", "A profile requires a resources object.");
            return 0;
        }
        std::string assetRoot;
        if (!RequiredString(*resources, "assetRoot", assetRoot)) {
            tye::abi::SetModuleError(error, "project.resources_invalid", "Resource roots must be non-empty strings.");
            return 0;
        }
        std::filesystem::path assetPath;
        if (!ResolveExisting(
                root, assetRoot, assetPath, error,
                "project.asset_path_invalid")) {
            return 0;
        }
        const auto assets = assetPath.string();
        const auto resourceCache =
            (std::filesystem::path(normalizedCacheRoot) / "Resources").string();
        if (sink->SetResourceRoots(
                sink->Context, View(assets), View(resourceCache), error) == 0) {
            return 0;
        }

        const auto* updatesValue = Find(*resources, "updates");
        const auto* updates = updatesValue == nullptr
                                  ? nullptr
                                  : updatesValue->AsObject();
        if (updates == nullptr || !Only(
                *updates,
                {"watch", "pollMilliseconds", "maxPendingMiB",
                 "maxPendingMiBPerSource", "maxConcurrentPrepares",
                 "dirtyPolicy"})) {
            tye::abi::SetModuleError(
                error,
                "project.resource_updates_invalid",
                "resources.updates is missing or contains an unknown field.");
            return 0;
        }
        const auto readUnsigned = [&](std::string_view key,
                                      std::uint64_t maximum,
                                      std::uint64_t& output) {
            const auto* value = Find(*updates, key);
            const auto* number = value == nullptr ? nullptr : value->AsNumber();
            if (number == nullptr || !std::isfinite(*number) ||
                *number < 1.0 || *number > static_cast<double>(maximum) ||
                std::trunc(*number) != *number) {
                return false;
            }
            output = static_cast<std::uint64_t>(*number);
            return true;
        };
        const auto* watchValue = Find(*updates, "watch");
        const auto* watch = watchValue == nullptr ? nullptr : watchValue->AsBool();
        const auto* dirtyValue = Find(*updates, "dirtyPolicy");
        const auto* dirty = dirtyValue == nullptr ? nullptr : dirtyValue->AsString();
        std::uint64_t poll = 0;
        std::uint64_t pendingMiB = 0;
        std::uint64_t sourceMiB = 0;
        std::uint64_t concurrent = 0;
        constexpr auto maxMiB =
            std::numeric_limits<std::uint64_t>::max() / (1024ull * 1024ull);
        constexpr auto maxCount = std::numeric_limits<std::uint32_t>::max();
        if ((watchValue != nullptr && watch == nullptr) || dirty == nullptr || *dirty != "reject" ||
            !readUnsigned("pollMilliseconds", maxCount, poll) ||
            !readUnsigned("maxPendingMiB", maxMiB, pendingMiB) ||
            !readUnsigned("maxPendingMiBPerSource", maxMiB, sourceMiB) ||
            !readUnsigned("maxConcurrentPrepares", maxCount, concurrent) ||
            sourceMiB > pendingMiB) {
            tye::abi::SetModuleError(
                error,
                "project.resource_updates_invalid",
                "resources.updates contains an invalid update policy.");
            return 0;
        }
        project_abi::ProjectResourceUpdateView updateView;
        updateView.PollMilliseconds = static_cast<std::uint32_t>(poll);
        updateView.MaxPendingBytes = pendingMiB * 1024ull * 1024ull;
        updateView.MaxPendingBytesPerSource = sourceMiB * 1024ull * 1024ull;
        updateView.MaxConcurrentPrepares =
            static_cast<std::uint32_t>(concurrent);
        updateView.Watch = watch != nullptr && *watch ? 1 : 0;
        if (sink->SetResourceUpdatePolicy(
                sink->Context, &updateView, error) == 0) {
            return 0;
        }

        const auto emitCatalogs = [&]() -> bool {
            const auto* value = Find(*resources, "dataCatalogs");
            const auto* array = value == nullptr ? nullptr : value->AsArray();
            if (array == nullptr) return false;
            for (const auto& item : *array) {
                const auto* object = item.AsObject();
                std::string catalogId, buildId, library;
                if (object == nullptr || !Only(*object, {"id", "buildId", "library"}) ||
                    !RequiredString(*object, "id", catalogId) ||
                    !RequiredString(*object, "buildId", buildId) ||
                    !RequiredString(*object, "library", library)) return false;
                std::filesystem::path resolvedPath;
                if (!ResolveArtifact(
                        root, sharedRoot, library, resolvedPath, error,
                        "project.catalog_path_invalid")) {
                    return false;
                }
                const auto path = resolvedPath.string();
                if (sink->AddDataCatalog(
                        sink->Context, View(catalogId), View(buildId), View(path), error) == 0) return false;
            }
            return true;
        };
        const auto emitImporters = [&]() -> bool {
            const auto* value = Find(*resources, "importers");
            const auto* array = value == nullptr ? nullptr : value->AsArray();
            if (array == nullptr) return false;
            for (const auto& item : *array) {
                const auto* object = item.AsObject();
                std::string moduleId, buildId, version, library;
                if (object == nullptr || !Only(*object, {"id", "buildId", "version", "library", "extensions"}) ||
                    !RequiredString(*object, "id", moduleId) ||
                    !RequiredString(*object, "buildId", buildId) ||
                    !RequiredString(*object, "version", version) ||
                    !RequiredString(*object, "library", library)) return false;
                const auto* extensionValue = Find(*object, "extensions");
                const auto* extensionArray = extensionValue == nullptr ? nullptr : extensionValue->AsArray();
                if (extensionArray == nullptr || extensionArray->empty()) return false;
                std::vector<std::string> extensions;
                std::vector<project_abi::StringView> views;
                extensions.reserve(extensionArray->size());
                views.reserve(extensionArray->size());
                for (const auto& extension : *extensionArray) {
                    const auto* text = extension.AsString();
                    if (text == nullptr || text->empty()) return false;
                    extensions.push_back(*text);
                }
                for (const auto& extension : extensions) views.push_back(View(extension));
                std::filesystem::path resolvedPath;
                if (!ResolveArtifact(
                        root, sharedRoot, library, resolvedPath, error,
                        "project.importer_path_invalid")) {
                    return false;
                }
                const auto path = resolvedPath.string();
                if (sink->AddImporter(
                        sink->Context, View(moduleId), View(buildId), View(version), View(path),
                        views.data(), static_cast<std::uint32_t>(views.size()), error) == 0) return false;
            }
            return true;
        };
        if (!emitCatalogs() || !emitImporters()) {
            if (error != nullptr && error->Code[0] == '\0') {
                tye::abi::SetModuleError(error, "project.resources_invalid", "A resource catalog or importer entry is invalid.");
            }
            return 0;
        }

        // IDs are exactly 16 hexadecimal digits, never JSON doubles. This
        // preserves all 64 bits of published type/codec identities.
        const auto* selectionsValue = Find(*resources, "representations");
        const auto* selections = selectionsValue ? selectionsValue->AsArray() : nullptr;
        if (!selections) {
            tye::abi::SetModuleError(error, "project.representations_invalid",
                                    "resources.representations must be an explicit array.");
            return 0;
        }
        std::unordered_set<std::uint64_t> selectedTypes;
        for (const auto& item : *selections) {
            const auto* object = item.AsObject();
            project_abi::ProjectResourceRepresentationView selection;
            std::string catalog, provider;
            const auto readId = [&](std::string_view key, std::uint64_t& output) {
                std::string text;
                if (!object || !RequiredString(*object, key, text) || text.size() != 16)
                    return false;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), output, 16);
                return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
            };
            if (!object || !Only(*object, {"stableType", "representation", "recipe",
                                          "catalogId", "providerModuleId", "codecId"}) ||
                !readId("stableType", selection.StableType) || !selection.StableType ||
                !readId("representation", selection.Representation) || !selection.Representation ||
                !readId("recipe", selection.Recipe) || !selection.Recipe ||
                !readId("codecId", selection.CodecId) ||
                !RequiredString(*object, "catalogId", catalog) ||
                !OptionalString(*object, "providerModuleId", provider) ||
                provider.empty() != (selection.CodecId == 0) ||
                !selectedTypes.insert(selection.StableType).second) {
                tye::abi::SetModuleError(error, "project.representation_invalid",
                    "Each stable type requires one explicit representation, recipe, catalog and matching provider/codec pair.");
                return 0;
            }
            selection.CatalogId = View(catalog);
            selection.ProviderModuleId = View(provider);
            if (!sink->AddResourceRepresentation(sink->Context, &selection, error)) return 0;
        }

        const auto* modulesValue = Find(profile, "modules");
        const auto* modules = modulesValue == nullptr ? nullptr : modulesValue->AsArray();
        if (modules == nullptr) {
            tye::abi::SetModuleError(error, "project.modules_invalid", "modules must be an array.");
            return 0;
        }
        const auto pluginInputBegin = inputs->size();
        std::unordered_map<std::string, std::string> moduleVersions;
        ModuleDependencies moduleDependencies;
        for (const auto& item : *modules) {
            const auto* object = item.AsObject();
            std::string manifest;
            if (object == nullptr || !Only(*object, {"manifest", "watch"}) ||
                !RequiredString(*object, "manifest", manifest)) {
                tye::abi::SetModuleError(error, "project.modules_invalid", "A module entry is invalid.");
                return 0;
            }
            bool watch = false;
            if (const auto* watchValue = Find(*object, "watch")) {
                const auto* boolean = watchValue->AsBool();
                if (boolean == nullptr) {
                    tye::abi::SetModuleError(error, "project.modules_invalid", "module.watch must be boolean.");
                    return 0;
                }
                watch = *boolean;
            }
            std::filesystem::path resolvedPath;
            if (manifest.starts_with("shared:")) {
                if (watch) {
                    tye::abi::SetModuleError(error, "project.shared_module_watch_invalid",
                        "A shared module version is fixed until the project reopens.");
                    return 0;
                }
                if (!ResolveArtifact(root, sharedRoot, manifest, resolvedPath, error,
                        "project.module_path_invalid")) return 0;
            } else if (!ResolvePlanInput(
                    root, manifest, resolvedPath, error,
                    "project.module_path_invalid",
                    pluginProfile ? inputs : nullptr, inputObservations)) {
                return 0;
            }
            const auto path = resolvedPath.string();
            if (pluginProfile) {
                Json::Object descriptor;
                std::string moduleFailure, moduleCode;
                std::string moduleId, version;
                if (!LoadObject(resolvedPath, descriptor, moduleFailure, moduleCode) ||
                    !RequiredString(descriptor, "id", moduleId) ||
                    !RequiredString(descriptor, "version", version) ||
                    !moduleVersions.emplace(moduleId, version).second) {
                    tye::abi::SetModuleError(error, "project.plugin_module_catalog_invalid",
                        moduleFailure.empty()
                            ? "Profile schema 4 requires unique module IDs and versions."
                            : moduleFailure);
                    return 0;
                }
                if(const auto* dependencies=Find(descriptor,"dependencies");dependencies && dependencies->AsArray())
                    for(const auto& value:*dependencies->AsArray())if(const auto* dependency=value.AsObject()) {
                        std::string id;if(RequiredString(*dependency,"id",id))moduleDependencies[moduleId].push_back(std::move(id));
                    }
            }
            if (sink->AddModule(sink->Context, View(path), watch ? 1u : 0u, error) == 0) return 0;
        }

        std::unordered_set<std::string> pluginStaticRequirements;
        std::unordered_map<std::string, std::unordered_set<std::string>>
            pluginWorldRequirements;
        if (pluginProfile && !ReadPluginEnvironment(
                root, profile, moduleVersions, pluginStaticRequirements,
                pluginWorldRequirements, error, *inputs, inputObservations,
                draftDiscovery || authoring, sharedRoot)) return 0;
        for (auto index = pluginInputBegin; index < inputs->size(); ++index) {
            if (sink->AddInputDependency(sink->Context,
                    View((*inputs)[index].string()), error) == 0) return 0;
        }

        const auto emitStringArray = [&](std::string_view key, auto callback) -> bool {
            const auto* value = Find(profile, key);
            const auto* array = value == nullptr ? nullptr : value->AsArray();
            if (array == nullptr) return false;
            for (const auto& item : *array) {
                const auto* text = item.AsString();
                if (text == nullptr || text->empty() || callback(*text) == 0) return false;
            }
            return true;
        };
        std::unordered_set<std::string> explicitStatic;
        if (!emitStringArray("staticInstall", [&](const std::string& module) {
                explicitStatic.insert(module);
                return sink->AddStaticInstall(sink->Context, View(module), error);
            })) {
            if (error != nullptr && error->Code[0] == '\0')
                tye::abi::SetModuleError(error, "project.static_install_invalid", "staticInstall must contain strings.");
            return 0;
        }
        std::vector<std::string> addedStatic;
        for (const auto& module : pluginStaticRequirements)
            if (!explicitStatic.contains(module)) addedStatic.push_back(module);
        std::sort(addedStatic.begin(), addedStatic.end());
        for (const auto& module : addedStatic) {
            if (sink->AddStaticInstall(sink->Context, View(module), error) == 0)
                return 0;
        }

        // Profile 5 stores routing only. Expand the one author source into the
        // existing normalized sink input; never write this projection to disk.
        if(worldFileProfile) {
            auto found=profile.find("worlds");auto* entries=found==profile.end()?nullptr:found->second.AsArray();
            if(!entries){tye::abi::SetModuleError(error,"project.worlds_invalid","A profile requires World file routes.");return 0;}
            for(auto& entry:*entries) {
                const auto* route=entry.AsObject();std::string key,content;
                if(!route || !Only(*route,{"key","content","startActive"}) || !RequiredString(*route,"key",key) || !RequiredString(*route,"content",content)) {
                    tye::abi::SetModuleError(error,"project.world_route_invalid","World routes contain key, content and optional startActive; execution selection belongs to the World file.");return 0;
                }
                std::filesystem::path path;
                if(!ResolvePlanInput(root,content,path,error,"project.world_content_path_invalid",inputs,inputObservations))return 0;
                if(!IsWorldContentFile(path)){tye::abi::SetModuleError(error,"project.world_extension_invalid","A World route requires a .world file.");return 0;}
                auto document=tye::project::ReadWorldDocument(path);
                if(!document){tye::abi::SetModuleError(error,document.GetError().Code(),document.GetError().Message());return 0;}
                Json::Object projected=std::move(document).Value().Object;
                projected.erase("schemaVersion");projected.erase("entities");projected.erase("instances");
                projected.emplace("key",Json(key));projected.emplace("content",Json(content));
                if(const auto* active=Find(*route,"startActive"))projected.emplace("startActive",*active);
                entry=Json(std::move(projected));
            }
        }
        const auto* worldsValue = Find(profile, "worlds");
        const auto* worlds = worldsValue == nullptr ? nullptr : worldsValue->AsArray();
        if (worlds == nullptr) {
            tye::abi::SetModuleError(error, "project.worlds_invalid", "worlds must be an array.");
            return 0;
        }
        for (const auto& item : *worlds) {
            const auto* object = item.AsObject();
            std::string key, worldName, validation;
            if (object == nullptr || !Only(*object, pluginProfile
                    ? std::initializer_list<std::string_view>{"key", "name", "validation", "install", "commandPortDependencies", "startActive", "optionalCommands", "content"}
                    : std::initializer_list<std::string_view>{"key", "name", "validation", "install", "commandPortDependencies", "startActive", "content"}) ||
                !RequiredString(*object, "key", key) ||
                !RequiredString(*object, "name", worldName) ||
                !RequiredString(*object, "validation", validation)) {
                tye::abi::SetModuleError(error, "project.worlds_invalid", "A World entry is invalid.");
                return 0;
            }
            project_abi::ProjectValidationMode mode;
            if (validation == "release") mode = project_abi::ProjectValidationMode::Release;
            else if (validation == "debug") mode = project_abi::ProjectValidationMode::Debug;
            else if (validation == "safe") mode = project_abi::ProjectValidationMode::Safe;
            else {
                tye::abi::SetModuleError(error, "project.world_validation_invalid", "World validation is invalid.");
                return 0;
            }
            if (!ValidateWorldContent(root, *object, *sink, *inputs, error,
                                      inputObservations)) return 0;
            if (sink->AddWorld(sink->Context, View(key), View(worldName), mode, error) == 0) return 0;
            if (const auto* activation = Find(*object, "startActive")) {
                const auto* active = activation->AsBool();
                if (active == nullptr ||
                    sink->SetWorldStartActive(sink->Context, View(key), *active ? 1 : 0, error) == 0) {
                    if (error != nullptr && error->Code[0] == '\0')
                        tye::abi::SetModuleError(error, "project.world_start_invalid",
                                                 "World startActive must be a boolean.");
                    return 0;
                }
            }
            const auto* installValue = Find(*object, "install");
            const auto* install = installValue == nullptr ? nullptr : installValue->AsArray();
            if (install == nullptr) {
                tye::abi::SetModuleError(error, "project.worlds_invalid", "World install must be an array.");
                return 0;
            }
            std::unordered_set<std::string> explicitWorld;
            std::vector<std::string> effectiveInstall;
            for (const auto& installed : *install) {
                const auto* module = installed.AsString();
                if (module == nullptr || module->empty()) return 0;
                effectiveInstall.push_back(*module);
                explicitWorld.insert(*module);
            }
            if (const auto required = pluginWorldRequirements.find(key);
                required != pluginWorldRequirements.end()) {
                std::vector<std::string> added;
                for (const auto& module : required->second)
                    if (!explicitWorld.contains(module)) {
                        if(worldFileProfile){tye::abi::SetModuleError(error,"project.world_install_missing","A selected package requires an explicit installation in the World file: "+module);return 0;}
                        added.push_back(module);
                    }
                std::sort(added.begin(), added.end());
                for (const auto& module : added) {
                    effectiveInstall.push_back(module);
                }
            }
            if(pluginProfile && !OrderWorldInstall(*object,effectiveInstall,moduleDependencies,error))return 0;
            for(const auto& module:effectiveInstall)
                if(!sink->AddWorldInstall(sink->Context,View(key),View(module),error))return 0;
            if (pluginProfile) {
                if (const auto* selectionValue = Find(*object, "optionalCommands")) {
                    const auto* selection = selectionValue->AsArray();
                    if (selection == nullptr) {
                        tye::abi::SetModuleError(error, "project.world_optional_commands_invalid",
                            "World optionalCommands must be an array of stable keys.");
                        return 0;
                    }
                    std::unordered_set<std::string> selected;
                    for (const auto& entry : *selection) {
                        const auto* command = entry.AsString();
                        if (command == nullptr || command->empty() ||
                            !selected.insert(*command).second ||
                            sink->AddWorldOptionalCommand(sink->Context,
                                View(key), View(*command), error) == 0) {
                            if (error != nullptr && error->Code[0] == '\0')
                                tye::abi::SetModuleError(error,
                                    "project.world_optional_commands_invalid",
                                    "World optional Commands require unique non-empty stable keys.");
                            return 0;
                        }
                    }
                }
            }
            if (const auto* dependenciesValue = Find(*object, "commandPortDependencies")) {
                const auto* dependencies = dependenciesValue->AsArray();
                if (dependencies == nullptr) {
                    tye::abi::SetModuleError(error, "project.world_command_ports_invalid",
                                             "World commandPortDependencies must be an array.");
                    return 0;
                }
                for (const auto& dependencyValue : *dependencies) {
                    const auto* dependency = dependencyValue.AsObject();
                    std::string firstModule, firstPort, secondModule, secondPort, activationModule;
                    if (dependency == nullptr ||
                        !Only(*dependency, {"firstModule", "firstPort", "secondModule", "secondPort", "activationModule"}) ||
                        !RequiredString(*dependency, "firstModule", firstModule) ||
                        !RequiredString(*dependency, "firstPort", firstPort) ||
                        !RequiredString(*dependency, "secondModule", secondModule) ||
                        !RequiredString(*dependency, "secondPort", secondPort) ||
                        !RequiredString(*dependency, "activationModule", activationModule) ||
                        sink->AddWorldCommandPortDependency(
                            sink->Context, View(key), View(firstModule), View(firstPort),
                            View(secondModule), View(secondPort), View(activationModule), error) == 0) {
                        if (error != nullptr && error->Code[0] == '\0')
                            tye::abi::SetModuleError(error, "project.world_command_ports_invalid",
                                                     "A World Command Port dependency is invalid.");
                        return 0;
                    }
                }
            }
        }
        *outputCacheRoot = std::move(cachePath);
        return 1;
    } catch (const std::exception& exception) {
        if (retryPreparation) *retryPreparation = true;
        tye::abi::SetModuleError(error, "project.plan_exception", exception.what());
        return 0;
    } catch (...) {
        if (retryPreparation) *retryPreparation = true;
        tye::abi::SetModuleError(error, "project.plan_exception", "ProjectManager threw an unknown exception.");
        return 0;
    }
}

ProjectManagerState Manager;

ProjectManagerState& State(void* context) {
    return *static_cast<ProjectManagerState*>(context);
}

bool RetainSessionPackages(ProjectSession& session,std::string_view profileText,tye::abi::ModuleError* error) {
    Json parsed(nullptr);std::string failure;
    if(!Parser(profileText).Parse(parsed,failure) || !parsed.AsObject())return false;
    if(!Find(*parsed.AsObject(),"enabledPlugins"))return true;
    Json::Object catalog;std::unordered_map<std::string,PluginPackage> packages;
    if(!LoadInstalledPlugins(session.ProjectRoot,true,catalog,packages,error,nullptr,nullptr,session.SharedModuleRoot))return false;
    std::vector<tye::package::format::PackageSelection> selected;
    if(!tye::package::format::ResolveSelections(*parsed.AsObject(),packages,selected,error))return false;
    for(const auto& selection:selected) {
        if(session.PackageUses.contains(selection.Id))continue;
        auto use=std::make_shared<tye::package::detail::PackageUse>();
        if(!use->Acquire(session.ProjectRoot,selection.Id,false,error))return false;
        session.PackageUses.emplace(selection.Id,std::move(use));
    }
    return true;
}

std::uint32_t OpenProject(
    void* context,
    const project_abi::ProjectOpenRequest* request,
    project_abi::ProjectSessionHandle* output,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || output == nullptr) {
            tye::abi::SetModuleError(
                error,
                "project.session_request_invalid",
                "ProjectManager requires a context and session output.");
            return 0;
        }
        *output = {};
        std::vector<std::filesystem::path> inputs;
        std::filesystem::path cacheRoot;
        ProjectSession session;
        if (EmitPlan(request, sink, error, &inputs, &cacheRoot, nullptr,
                &session.ProfilePath, &session.ProfileContent, nullptr,
                &session.LastObserved) == 0) return 0;
        if (Observe(inputs) != session.LastObserved) {
            tye::abi::SetModuleError(error, "project.open_inputs_changed",
                "Project plan inputs changed while opening the session.");
            return 0;
        }
        session.ProjectRoot = std::filesystem::canonical(
            std::filesystem::path(Copy(request->ProjectRoot))).string();
        if(!RetainSessionPackages(session,session.ProfileContent,error) || Observe(inputs)!=session.LastObserved)return 0;
        session.LaunchProfile = Copy(request->LaunchProfile);
        session.SharedModuleRoot = CopySharedModuleRoot(*request);
        session.CacheRoot = std::move(cacheRoot);
        session.ActiveInputs = std::move(inputs);
        session.ObservedInputs = session.ActiveInputs;

        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto handle = TakeProjectIdentity(manager.NextSession);
        if (handle == 0) {
            tye::abi::SetModuleError(error, "project.session_identity_exhausted",
                "The project session identity space is exhausted.");
            return 0;
        }
        manager.Sessions.emplace(handle, std::move(session));
        output->Value = handle;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(
            error, "project.session_open_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(
            error,
            "project.session_open_failed",
            "ProjectManager could not open the project session.");
        return 0;
    }
}

std::uint32_t PrepareRefresh(
    void* context,
    project_abi::ProjectSessionHandle handle,
    project_abi::ProjectRefreshResult* output,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || output == nullptr ||
            output->StructSize < sizeof(*output) || sink == nullptr ||
            !SinkReady(*sink)) {
            tye::abi::SetModuleError(
                error,
                "project.refresh_request_invalid",
                "ProjectManager requires a valid session, result and Sink.");
            return 0;
        }
        *output = {};
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.Sessions.find(handle.Value);
        if (found == manager.Sessions.end()) {
            tye::abi::SetModuleError(
                error,
                "project.session_stale",
                "The project session is stale or already closed.");
            return 0;
        }
        auto& session = found->second;
        auto observations = Observe(session.ObservedInputs);
        const bool inputsChanged = observations != session.LastObserved;
        if (!inputsChanged && !session.RefreshPending) {
            output->ObservedGeneration = session.ObservedGeneration;
            return 1;
        }

        if ((inputsChanged && session.ObservedGeneration == UINT64_MAX) || manager.NextCandidate == 0) {
            tye::abi::SetModuleError(error, "project.refresh_identity_exhausted",
                "The project refresh identity space is exhausted.");
            return 0;
        }
        if (inputsChanged) {
            session.LastObserved = std::move(observations);
            ++session.ObservedGeneration;
            session.Candidate.reset();
        }
        // Preserve exceptional exits, then classify an ordinary input rejection
        // separately from a sink's failed preparation; error text is not a type.
        session.RefreshPending = true;

        const project_abi::ProjectOpenRequest request{
            sizeof(project_abi::ProjectOpenRequest),
            {session.ProjectRoot.data(), session.ProjectRoot.size()},
            {session.LaunchProfile.data(), session.LaunchProfile.size()},
            View(session.SharedModuleRoot),
        };
        std::vector<std::filesystem::path> inputs;
        std::filesystem::path cacheRoot;
        ProjectCandidate candidate;
        if (EmitPlan(&request, sink, error, &inputs, &cacheRoot, nullptr,
                &candidate.ProfilePath, &candidate.ProfileContent, nullptr,
                &candidate.Observations, &session.RefreshPending) == 0) {
            if (!inputs.empty()) {
                session.ObservedInputs = std::move(inputs);
                session.LastObserved = std::move(candidate.Observations);
            }
            return 0;
        }
        session.RefreshPending = true;
        // Bind the candidate to the versions read, never to a newer version
        // observed after parsing. Retain the attempted baseline so the next
        // poll notices a change that invalidated this preparation.
        if (Observe(inputs) != candidate.Observations) {
            session.ObservedInputs = std::move(inputs);
            session.LastObserved = std::move(candidate.Observations);
            tye::abi::SetModuleError(error, "project.refresh_inputs_changed",
                "Project plan inputs changed while preparing the refresh.");
            return 0;
        }

        candidate.Handle.Value = TakeProjectIdentity(manager.NextCandidate);
        candidate.ObservedGeneration = session.ObservedGeneration;
        candidate.Inputs = std::move(inputs);
        candidate.CacheRoot = std::move(cacheRoot);
        candidate.Fingerprint = CandidateFingerprint(
            candidate.Handle,
            candidate.ObservedGeneration,
            candidate.Observations);
        session.ObservedInputs = candidate.Inputs;
        session.LastObserved = candidate.Observations;
        session.Candidate.emplace(std::move(candidate));
        session.RefreshPending = false;
        output->Kind = project_abi::ProjectRefreshKind::CandidateReady;
        output->ObservedGeneration = session.ObservedGeneration;
        output->Candidate = session.Candidate->Handle;
        output->CandidateFingerprint = session.Candidate->Fingerprint;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(
            error, "project.refresh_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(
            error,
            "project.refresh_failed",
            "ProjectManager could not refresh the project session.");
        return 0;
    }
}

std::uint32_t CommitRefresh(
    void* context,
    project_abi::ProjectSessionHandle handle,
    project_abi::ProjectPlanCandidateHandle candidate,
    project_abi::ProjectCommitResult* output,
    tye::abi::ModuleError* error) noexcept {
    if (context == nullptr || !handle.IsValid() || !candidate.IsValid() ||
        output == nullptr || output->StructSize < sizeof(*output)) {
        tye::abi::SetModuleError(
            error,
            "project.refresh_commit_invalid",
            "ProjectManager requires a valid session, candidate and commit result.");
        return 0;
    }
    *output = {};
    try {
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.Sessions.find(handle.Value);
        if (found == manager.Sessions.end() ||
            !found->second.Candidate.has_value() ||
            found->second.Candidate->Handle.Value != candidate.Value) {
            output->Status = project_abi::ProjectCommitStatus::Stale;
            tye::abi::SetModuleError(
                error,
                "project.refresh_candidate_stale",
                "The project refresh candidate was superseded or cancelled.");
            return 1;
        }
        auto& session = found->second;
        auto& pending = *session.Candidate;
        if (InjectFailure("commit")) {
            output->Status = project_abi::ProjectCommitStatus::RetryableFailure;
            tye::abi::SetModuleError(
                error,
                "project.refresh_commit_retryable",
                "ProjectManager injected a retryable commit failure.");
            return 1;
        }
        if (Observe(pending.Inputs) != pending.Observations) {
            found->second.Candidate.reset();
            output->Status = project_abi::ProjectCommitStatus::Stale;
            tye::abi::SetModuleError(
                error,
                "project.refresh_candidate_stale",
                "The project refresh candidate inputs changed before commit.");
            return 1;
        }
        if(!RetainSessionPackages(session,pending.ProfileContent,error))return 0;
        output->CommittedGeneration = pending.ObservedGeneration;
        output->Candidate = pending.Handle;
        output->CandidateFingerprint = pending.Fingerprint;
        session.ActiveInputs.swap(pending.Inputs);
        session.LastObserved.swap(pending.Observations);
        session.CacheRoot.swap(pending.CacheRoot);
        session.ProfilePath.swap(pending.ProfilePath);
        session.ProfileContent.swap(pending.ProfileContent);
        session.Candidate.reset();
        output->Status = project_abi::ProjectCommitStatus::Committed;
        return 1;
    } catch (...) {
        output->Status = project_abi::ProjectCommitStatus::RetryableFailure;
        tye::abi::SetModuleError(
            error,
            "project.refresh_commit_retryable",
            "ProjectManager could not commit the refresh candidate; it remains retryable.");
        return 1;
    }
}

void CancelRefresh(
    void* context,
    project_abi::ProjectSessionHandle handle,
    project_abi::ProjectPlanCandidateHandle candidate) noexcept {
    try {
        if (context == nullptr) return;
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.Sessions.find(handle.Value);
        if (found != manager.Sessions.end() &&
            found->second.Candidate.has_value() &&
            found->second.Candidate->Handle.Value == candidate.Value) {
            found->second.Candidate.reset();
        }
    } catch (...) {
    }
}

std::uint32_t CloseProject(
    void* context,
    project_abi::ProjectSessionHandle handle,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid()) {
            tye::abi::SetModuleError(
                error,
                "project.session_close_invalid",
                "ProjectManager requires a valid session to close.");
            return 0;
        }
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        if (InjectFailure("close")) {
            tye::abi::SetModuleError(
                error,
                "project.session_close_retryable",
                "ProjectManager injected a retryable close failure.");
            return 0;
        }
        const auto session = manager.Sessions.find(handle.Value);
        if (session != manager.Sessions.end() && session->second.ActiveBuild != 0) {
            tye::abi::SetModuleError(
                error, "project.build_active",
                "The Host must cancel and reap the active build before closing the project.");
            return 0;
        }
        if(session!=manager.Sessions.end() && session->second.AuthorFiles)session->second.AuthorFiles->Retire();
        if (manager.Sessions.erase(handle.Value) != 1) {
            tye::abi::SetModuleError(
                error,
                "project.session_stale",
                "The project session is stale or already closed.");
            return 0;
        }
        for (auto build = manager.Builds.begin(); build != manager.Builds.end();) {
            build = build->second.Session == handle.Value
                ? manager.Builds.erase(build) : std::next(build);
        }
        return 1;
    } catch (...) {
        tye::abi::SetModuleError(
            error,
            "project.session_close_retryable",
            "ProjectManager could not close the project session.");
        return 0;
    }
}

std::uint32_t ResolveWorldFile(
    void* context, project_abi::ProjectSessionHandle handle,
    project_abi::StringView requestedPath, project_abi::ProjectWorldFile* output,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (!context || !handle.IsValid() || !output || output->StructSize < sizeof(*output) ||
            !requestedPath.Data || !requestedPath.Size || requestedPath.Size > 4096) {
            tye::abi::SetModuleError(error, "project.world_open_request_invalid",
                "A live session, bounded project path and complete output are required.");
            return 0;
        }
        auto& manager = *static_cast<ProjectManagerState*>(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.Sessions.find(handle.Value);
        if (found == manager.Sessions.end()) {
            tye::abi::SetModuleError(error, "project.session_missing", "The project session is not open.");
            return 0;
        }
        const auto& session = found->second;
        const std::filesystem::path root(session.ProjectRoot);
        std::error_code io;
        if (std::filesystem::canonical(root, io) != root || io) {
            tye::abi::SetModuleError(error, "project.root_changed", "The project root changed.");
            return 0;
        }
        auto file = tye::project::ResolveExistingPathWithinRoot(root, Copy(requestedPath));
        if (!file) {
            tye::abi::SetModuleError(error, "project.world_content_path_invalid", file.GetError().Message());
            return 0;
        }
        auto profile = tye::ReadJsonInput(session.ProfilePath);
        if (!profile || profile.Value() != session.ProfileContent) {
            tye::abi::SetModuleError(error, "project.world_profile_stale",
                "Commit the changed Profile before opening a World.");
            return 0;
        }
        Json parsed(nullptr);
        std::string failure;
        if (!Parser(session.ProfileContent).Parse(parsed, failure) || !parsed.AsObject()) return 0;
        const auto* value = Find(*parsed.AsObject(), "worlds");
        const auto* worlds = value ? value->AsArray() : nullptr;
        project_abi::ProjectWorldFile result;
        bool matched = false;
        if (worlds) for (const auto& entry : *worlds) {
            const auto* world = entry.AsObject();
            std::string content, key, name;
            if (!world || !RequiredString(*world, "content", content)) continue;
            auto declared = tye::project::ResolveExistingPathWithinRoot(root, content);
            if (!declared || declared.Value() != file.Value()) continue;
            if (matched) {
                tye::abi::SetModuleError(error, "project.world_content_ambiguous",
                    "This content is bound to more than one World key.");
                return 0;
            }
            bool named=RequiredString(*world,"name",name);
            if(Schema(*parsed.AsObject(),5)) {
                auto definition=tye::project::ReadWorldDocument(file.Value());
                if(!definition){tye::abi::SetModuleError(error,definition.GetError().Code(),definition.GetError().Message());return 0;}
                named=RequiredString(definition.Value().Object,"name",name);
            }
            if (!RequiredString(*world, "key", key) || !named ||
                key.size() >= sizeof(result.Key) || name.size() >= sizeof(result.Name)) {
                tye::abi::SetModuleError(error, "project.world_identity_invalid", "World identity exceeds its limit.");
                return 0;
            }
            std::memcpy(result.Key, key.data(), key.size());
            std::memcpy(result.Name, name.data(), name.size());
            matched = true;
        }
        if (!matched) {
            tye::abi::SetModuleError(error, "project.world_content_unbound",
                "Bind this World file in the project's Profile before opening it.");
            return 0;
        }
        if (!ValidateWorldDocument(file.Value(), error)) return 0;
        *output = result;
        return 1;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.world_open_failed", "World content resolution failed.");
        return 0;
    }
}

std::uint32_t ListDirectory(
    void* context,
    project_abi::ProjectSessionHandle handle,
    project_abi::StringView requestedDirectory,
    project_abi::ProjectDirectorySink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || sink == nullptr ||
            sink->StructSize < sizeof(*sink) || sink->Context == nullptr ||
            sink->AddEntry == nullptr ||
            (requestedDirectory.Data == nullptr && requestedDirectory.Size != 0)) {
            tye::abi::SetModuleError(error, "project.directory_request_invalid",
                "A live project session and complete directory sink are required.");
            return 0;
        }
        auto& manager = *static_cast<ProjectManagerState*>(context);
        std::filesystem::path root;
        {
            std::lock_guard lock(manager.Mutex);
            const auto found = manager.Sessions.find(handle.Value);
            if (found == manager.Sessions.end()) {
                tye::abi::SetModuleError(error, "project.session_missing",
                    "The project session is not open.");
                return 0;
            }
            root = found->second.ProjectRoot;
        }

        std::error_code ioError;
        if (std::filesystem::canonical(root, ioError) != root || ioError) {
            tye::abi::SetModuleError(error, "project.root_changed",
                "The opened project root no longer resolves to its original path.");
            return 0;
        }
        const auto logical = Copy(requestedDirectory);
        std::filesystem::path directory = root;
        if (!logical.empty() && !ResolveExisting(root, logical, directory, error,
                "project.directory_path_invalid")) {
            return 0;
        }
        if (!std::filesystem::is_directory(directory, ioError) || ioError) {
            tye::abi::SetModuleError(error, "project.directory_not_directory",
                "The requested project path is not a directory.");
            return 0;
        }

        struct Entry final {
            std::string Path;
            std::string Name;
            project_abi::ProjectEntryKind Kind;
        };
        std::vector<Entry> entries;
        for (std::filesystem::directory_iterator it(directory, ioError), end;
             !ioError && it != end; it.increment(ioError)) {
            if (entries.size() == 8192) {
                tye::abi::SetModuleError(error, "project.directory_capacity_exceeded",
                    "A project directory cannot expose more than 8192 entries in one listing.");
                return 0;
            }
            const auto status = it->symlink_status(ioError);
            if (ioError) break;
            const auto name = it->path().filename().generic_string();
            const auto relative = logical.empty()
                ? name : (std::filesystem::path(logical) / name).generic_string();
            const auto kind = std::filesystem::is_symlink(status)
                ? project_abi::ProjectEntryKind::Symlink
                : std::filesystem::is_directory(status)
                    ? project_abi::ProjectEntryKind::Directory
                    : std::filesystem::is_regular_file(status)
                        ? project_abi::ProjectEntryKind::File
                        : project_abi::ProjectEntryKind::Other;
            entries.push_back({relative, name, kind});
        }
        if (ioError) {
            tye::abi::SetModuleError(error, "project.directory_read_failed",
                "The project directory could not be enumerated.");
            return 0;
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& left, const Entry& right) {
            return left.Name < right.Name;
        });
        for (const auto& entry : entries) {
            const project_abi::ProjectDirectoryEntryView view{
                sizeof(project_abi::ProjectDirectoryEntryView), entry.Kind, 0, 0,
                View(entry.Path), View(entry.Name)};
            if (sink->AddEntry(sink->Context, &view, error) == 0) return 0;
        }
        return 1;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.directory_failed",
            "The project directory listing failed.");
        return 0;
    }
}

struct BuildDescription final {
    std::vector<std::string> Sources;
    std::vector<std::string> IncludeRoots;
    std::string Output;
    std::string CmakeDirectory;
    std::string CmakeTarget;
    std::string CmakeArtifact;
    std::filesystem::path PublishTo;
    std::string PublishManifest;
    std::optional<FileVersion> PublishVersion;
    bool RetainCandidate = true;
};

bool BuildPaths(
    const Json::Object& object,
    std::string_view key,
    const std::filesystem::path& root,
    bool requireFiles,
    std::vector<std::string>& output,
    tye::abi::ModuleError* error) {
    const auto* value = Find(object, key);
    const auto* paths = value == nullptr ? nullptr : value->AsArray();
    if (paths == nullptr || paths->size() > 256 ||
        (requireFiles && paths->empty())) {
        tye::abi::SetModuleError(error, "project.build_description_invalid",
            "Build path lists must be arrays of at most 256 entries; sources cannot be empty.");
        return false;
    }
    std::unordered_set<std::string> unique;
    for (const auto& entry : *paths) {
        const auto* logical = entry.AsString();
        if (logical == nullptr) {
            tye::abi::SetModuleError(error, "project.build_description_invalid",
                "Every build path must be a string.");
            return false;
        }
        std::filesystem::path resolved;
        if (!ResolveExisting(root, *logical, resolved, error,
                "project.build_path_invalid")) return false;
        std::error_code statusError;
        const bool valid = requireFiles
            ? std::filesystem::is_regular_file(resolved, statusError)
            : std::filesystem::is_directory(resolved, statusError);
        const auto extension = resolved.extension();
        const bool sourceKind = !requireFiles || extension == ".cpp" ||
            extension == ".cc" || extension == ".cxx" || extension == ".c";
        if (statusError || !valid || !sourceKind ||
            !unique.insert(resolved.string()).second) {
            tye::abi::SetModuleError(error, "project.build_path_invalid",
                "Build paths must resolve to distinct C/C++ sources or include directories.");
            return false;
        }
        output.push_back(resolved.string());
    }
    return true;
}

bool ReadBuildDescription(
    const std::filesystem::path& root,
    std::string_view name,
    BuildDescription& output,
    tye::abi::ModuleError* error) {
    std::filesystem::path path;
    if (!ResolveExisting(root, name, path, error,
            "project.build_description_path_invalid")) return false;
    Json::Object object;
    std::string failure;
    std::string failureCode;
    if (!LoadObject(path, object, failure, failureCode) ||
        !(Schema(object, 1.0) || Schema(object, 2.0)) ||
        !Only(object, {"schemaVersion", "target", "sources", "includeRoots", "output",
            "buildDirectory", "cmakeTarget", "artifact", "publishTo", "retainCandidate"})) {
        tye::abi::SetModuleError(error,
            failureCode.empty() ? "project.build_description_invalid" : failureCode,
            failure.empty() ? "The build description is invalid." : failure);
        return false;
    }
    std::string target;
    if (!RequiredString(object, "target", target) ||
        !(target == "shared_library" || target == "cmake_library") ||
        !RequiredString(object, "output", output.Output) ||
        !tye::project::ValidateLogicalPath(output.Output) ||
        std::filesystem::path(output.Output).has_parent_path()) {
        tye::abi::SetModuleError(error, "project.build_description_invalid",
            "The build target must be shared_library or cmake_library with a relative output filename.");
        return false;
    }
#if defined(__APPLE__)
    if (std::filesystem::path(output.Output).extension() != ".dylib") {
        tye::abi::SetModuleError(error, "project.build_description_invalid",
            "A macOS shared library output must end in .dylib.");
        return false;
    }
#endif
    if (target == "cmake_library") {
        std::string directory, artifact;
        if (!Schema(object, 2.0) ||
            !Only(object, {"schemaVersion", "target", "output", "buildDirectory",
                "cmakeTarget", "artifact", "publishTo", "retainCandidate"}) ||
            !RequiredString(object, "buildDirectory", directory) ||
            !RequiredString(object, "cmakeTarget", output.CmakeTarget) ||
            !RequiredString(object, "artifact", artifact) ||
            output.CmakeTarget.empty() || output.CmakeTarget.size() > 128 ||
            !std::all_of(output.CmakeTarget.begin(), output.CmakeTarget.end(),
                [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.' || c == '-'; }) ||
            output.CmakeTarget.front() == '-') {
            tye::abi::SetModuleError(error, "project.build_description_invalid", "Invalid CMake build description.");
            return false;
        }
        std::filesystem::path resolvedDirectory;
        if (!tye::project::ValidateLogicalPath(artifact)) return false;
        const auto artifactPath = root / artifact;
        const bool artifactExists = std::filesystem::exists(artifactPath);
        auto resolvedArtifact = artifactExists
            ? tye::project::ValidateExistingPathWithinRoot(root, artifactPath)
            : tye::project::ValidateCreatablePathWithinRoot(root, artifactPath);
        if (!ResolveExisting(root, directory, resolvedDirectory, error, "project.build_path_invalid") ||
            !std::filesystem::is_directory(resolvedDirectory) || !resolvedArtifact ||
            std::filesystem::is_symlink(artifactPath) ||
            (artifactExists && !std::filesystem::is_regular_file(artifactPath)) ||
            resolvedArtifact.Value().parent_path() != resolvedDirectory / "bin" ||
            resolvedArtifact.Value().filename() != output.Output) {
            tye::abi::SetModuleError(error, "project.build_path_invalid", "CMake artifact must be in the project build's bin directory.");
            return false;
        }
        output.CmakeDirectory = resolvedDirectory.string();
        output.CmakeArtifact = resolvedArtifact.Value().string();
        const auto* retain = Find(object, "retainCandidate");
        if (retain && (!retain->AsBool() || !Find(object, "publishTo"))) {
            tye::abi::SetModuleError(error, "project.build_description_invalid",
                "retainCandidate must be a boolean on a publishing build.");
            return false;
        }
        if (Find(object, "publishTo")) {
            output.RetainCandidate = retain && *retain->AsBool();
            std::string publish;
            if (!RequiredString(object, "publishTo", publish) ||
                !ResolveExisting(root, publish, output.PublishTo, error, "project.build_publish_invalid") ||
                output.PublishTo.parent_path() != root / "Modules" ||
                output.PublishTo.filename() != output.Output ||
                std::filesystem::is_symlink(root / publish) ||
                !std::filesystem::is_regular_file(output.PublishTo)) return false;
            auto manifestPath = tye::project::ValidateExistingPathWithinRoot(root,
                output.PublishTo.string() + ".manifest.json");
            if (!manifestPath || manifestPath.Value() != output.PublishTo.string() + ".manifest.json") return false;
            auto manifest = tye::ReadJsonInput(manifestPath.Value());
            if (!manifest) return false;
            output.PublishManifest = manifest.Value();
            output.PublishVersion = ReadFileVersion(output.PublishTo);
            if (!output.PublishVersion) return false;
        }
        return true;
    }
    if (!Schema(object, 1.0) ||
        !Only(object, {"schemaVersion", "target", "sources", "includeRoots", "output"})) return false;
    return BuildPaths(object, "sources", root, true, output.Sources, error) &&
           BuildPaths(object, "includeRoots", root, false,
               output.IncludeRoots, error);
}

bool BuildSinkReady(const project_abi::ProjectBuildPlanSink& sink) noexcept {
    return sink.StructSize >= sizeof(sink) && sink.Context != nullptr &&
           sink.SetCandidateDirectory != nullptr &&
           sink.SetOutputArtifact != nullptr && sink.AddSource != nullptr &&
           sink.AddIncludeRoot != nullptr;
}

bool StatusSinkReady(const project_abi::ProjectBuildStatusSink& sink) noexcept {
    return sink.StructSize >= sizeof(sink) && sink.Context != nullptr &&
           sink.SetActiveArtifact != nullptr &&
           sink.SetDiagnosticCode != nullptr && sink.SetDiagnostic != nullptr;
}

bool Terminal(project_abi::ProjectBuildPhase phase) noexcept {
    return phase == project_abi::ProjectBuildPhase::Succeeded ||
           phase == project_abi::ProjectBuildPhase::Failed ||
           phase == project_abi::ProjectBuildPhase::Cancelled;
}

bool RemoveDirectoryContents(int directory) noexcept {
    const int scan = ::dup(directory);
    if (scan < 0) return false;
    DIR* entries = ::fdopendir(scan);
    if (entries == nullptr) {
        ::close(scan);
        return false;
    }
    bool removed = true;
    while (removed) {
        errno = 0;
        const auto* entry = ::readdir(entries);
        if (entry == nullptr) {
            removed = errno == 0;
            break;
        }
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") continue;
        struct stat metadata {};
        if (::fstatat(directory, entry->d_name, &metadata,
                      AT_SYMLINK_NOFOLLOW) != 0) {
            removed = false;
        } else if (S_ISDIR(metadata.st_mode)) {
            const int child = ::openat(directory, entry->d_name,
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child < 0) {
                removed = false;
            } else {
                removed = RemoveDirectoryContents(child);
                if (::close(child) != 0) removed = false;
                if (removed && ::unlinkat(directory, entry->d_name,
                                          AT_REMOVEDIR) != 0) removed = false;
            }
        } else if (::unlinkat(directory, entry->d_name, 0) != 0) {
            removed = false;
        }
    }
    if (::closedir(entries) != 0) removed = false;
    return removed;
}

bool RemoveBuildCandidate(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate) {
    const auto relative = candidate.parent_path().lexically_relative(root);
    if (relative.empty() || relative.is_absolute()) return false;
    int directory = -1;
    int child = -1;
    struct DirectoryCleanup final {
        int& Directory;
        int& Child;
        ~DirectoryCleanup() {
            if (Child >= 0) ::close(Child);
            if (Directory >= 0) ::close(Directory);
        }
    } cleanup{directory, child};
    directory = ::open(root.c_str(),
        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return false;
    for (const auto& component : relative) {
        if (component == "." || component == ".." || component.empty()) return false;
        const int next = ::openat(directory, component.c_str(),
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        ::close(std::exchange(directory, next));
        if (next < 0) return false;
    }
    child = ::openat(directory, candidate.filename().c_str(),
        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (child < 0) return false;
    bool removed = RemoveDirectoryContents(child);
    if (::close(std::exchange(child, -1)) != 0) removed = false;
    if (removed && ::unlinkat(directory, candidate.filename().c_str(),
                              AT_REMOVEDIR) != 0) removed = false;
    if (::close(std::exchange(directory, -1)) != 0) removed = false;
    return removed;
}

std::uint32_t PrepareBuild(
    void* context,
    project_abi::ProjectSessionHandle sessionHandle,
    const project_abi::ProjectBuildRequest* request,
    project_abi::ProjectBuildHandle* output,
    project_abi::ProjectBuildPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !sessionHandle.IsValid() || request == nullptr ||
            request->StructSize < sizeof(*request) ||
            (request->Description.Size != 0 && request->Description.Data == nullptr) ||
            output == nullptr || sink == nullptr || !BuildSinkReady(*sink)) {
            tye::abi::SetModuleError(error, "project.build_request_invalid",
                "A project session, build request, output and complete plan sink are required.");
            return 0;
        }
        *output = {};
        auto& manager = State(context);
        std::filesystem::path root;
        std::filesystem::path cacheRoot;
        std::uint64_t buildId = 0;
        {
            std::lock_guard lock(manager.Mutex);
            const auto session = manager.Sessions.find(sessionHandle.Value);
            if (session == manager.Sessions.end()) {
                tye::abi::SetModuleError(error, "project.session_stale",
                    "The project session is stale or already closed.");
                return 0;
            }
            if (session->second.ActiveBuild != 0) {
                tye::abi::SetModuleError(error, "project.build_active",
                    "Only one active build is allowed for a project session.");
                return 0;
            }
            if (manager.NextBuild == 0 || manager.NextBuild == UINT64_MAX) {
                tye::abi::SetModuleError(error, "project.build_capacity",
                    "The build identity space is exhausted.");
                return 0;
            }
            root = session->second.ProjectRoot;
            cacheRoot = session->second.CacheRoot;
            buildId = manager.NextBuild++;
        }
        BuildDescription description;
        const auto name = Copy(request->Description);
        if (!ReadBuildDescription(root,
                name.empty() ? "build.json" : name,
                description, error)) return 0;
        std::filesystem::path candidate;
        // Handles restart with each Host. Build history outlives that process,
        // so the directory also needs a process and time component.
        const auto candidateName = std::to_string(sessionHandle.Value) + "-" +
            std::to_string(buildId) + "-" + std::to_string(::getpid()) + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        auto validatedCandidate = tye::project::ValidateCreatablePathWithinRoot(
            root, cacheRoot / "build-candidates" / candidateName);
        if (!validatedCandidate) {
            tye::abi::SetModuleError(error, "project.build_candidate_invalid",
                validatedCandidate.GetError().Message());
            return 0;
        }
        candidate = std::move(validatedCandidate).Value();
        const auto artifact = candidate / description.Output;
        const auto candidateText = candidate.string();
        const auto artifactText = artifact.string();
        if (sink->SetCandidateDirectory(sink->Context, View(candidateText), error) == 0 ||
            sink->SetOutputArtifact(sink->Context, View(artifactText), error) == 0) return 0;
        for (const auto& source : description.Sources) {
            if (sink->AddSource(sink->Context, View(source), error) == 0) return 0;
        }
        for (const auto& include : description.IncludeRoots) {
            if (sink->AddIncludeRoot(sink->Context, View(include), error) == 0) return 0;
        }
        if (!description.CmakeDirectory.empty()) {
            const project_abi::ProjectCmakeBuild build{sizeof(project_abi::ProjectCmakeBuild),
                View(description.CmakeDirectory), View(description.CmakeTarget), View(description.CmakeArtifact)};
            if (!sink->SetCmakeBuild || !sink->SetCmakeBuild(sink->Context, &build, error)) return 0;
        }
        {
            std::lock_guard lock(manager.Mutex);
            const auto session = manager.Sessions.find(sessionHandle.Value);
            if (session == manager.Sessions.end() || session->second.ActiveBuild != 0) {
                tye::abi::SetModuleError(error, "project.build_active",
                    "The project session closed or another build was admitted.");
                return 0;
            }
            if (session->second.CacheRoot != cacheRoot) {
                tye::abi::SetModuleError(error, "project.build_plan_stale",
                    "The project cache root changed while preparing the build.");
                return 0;
            }
            auto parent = candidate.parent_path();
            std::error_code ioError;
            std::filesystem::create_directories(parent, ioError);
            if (ioError ||
                !tye::project::ValidateExistingPathWithinRoot(root, parent) ||
                !std::filesystem::create_directory(candidate, ioError) || ioError) {
                tye::abi::SetModuleError(error, "project.build_candidate_invalid",
                    "Could not create a unique candidate directory inside the project workspace.");
                return 0;
            }
            try {
                manager.Builds.emplace(buildId,
                    ProjectBuild{sessionHandle.Value,
                        project_abi::ProjectBuildPhase::Prepared,
                        candidate, artifact, {}, {}, 0, false,
                        description.PublishTo, description.PublishManifest, description.PublishVersion,
                        false, description.RetainCandidate});
            } catch (...) {
                std::filesystem::remove(candidate, ioError);
                throw;
            }
            session->second.ActiveBuild = buildId;
        }
        output->Value = buildId;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.build_prepare_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.build_prepare_failed",
            "Could not prepare the project build.");
        return 0;
    }
}

std::uint32_t MarkBuildRunning(
    void* context,
    project_abi::ProjectBuildHandle handle,
    tye::abi::ModuleError* error) noexcept {
    if (context == nullptr || !handle.IsValid()) {
        tye::abi::SetModuleError(error, "project.build_request_invalid",
            "A valid build request is required.");
        return 0;
    }
    auto& manager = State(context);
    std::lock_guard lock(manager.Mutex);
    const auto found = manager.Builds.find(handle.Value);
    if (found == manager.Builds.end() ||
        found->second.Phase != project_abi::ProjectBuildPhase::Prepared) {
        tye::abi::SetModuleError(error, "project.build_state_invalid",
            "Only a prepared build can enter the running state.");
        return 0;
    }
    found->second.Phase = project_abi::ProjectBuildPhase::Running;
    return 1;
}

std::uint32_t QueryBuild(
    void* context,
    project_abi::ProjectBuildHandle handle,
    project_abi::ProjectBuildStatus* output,
    project_abi::ProjectBuildStatusSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || output == nullptr ||
            output->StructSize < sizeof(*output) || sink == nullptr ||
            !StatusSinkReady(*sink)) {
            tye::abi::SetModuleError(error, "project.build_query_invalid",
                "A valid build, status output and complete sink are required.");
            return 0;
        }
        project_abi::ProjectBuildStatus status;
        std::string artifact;
        std::string diagnosticCode;
        std::string diagnostic;
        {
            auto& manager = State(context);
            std::lock_guard lock(manager.Mutex);
            const auto build = manager.Builds.find(handle.Value);
            if (build == manager.Builds.end()) {
                tye::abi::SetModuleError(error, "project.build_stale",
                    "The build request is stale or released.");
                return 0;
            }
            const auto session = manager.Sessions.find(build->second.Session);
            if (session == manager.Sessions.end()) return 0;
            status.Phase = build->second.Phase;
            status.ActiveArtifactGeneration = session->second.ActiveArtifactGeneration;
            status.ExitCode = build->second.ExitCode;
            status.HasExitCode = build->second.HasExitCode ? 1u : 0u;
            diagnosticCode = build->second.DiagnosticCode;
            diagnostic = build->second.Diagnostic;
            status.DiagnosticBytes = diagnostic.size();
            artifact = session->second.ActiveArtifact;
        }
        if (sink->SetActiveArtifact(sink->Context, View(artifact), error) == 0 ||
            sink->SetDiagnosticCode(sink->Context, View(diagnosticCode), error) == 0 ||
            sink->SetDiagnostic(sink->Context, View(diagnostic), error) == 0) return 0;
        *output = status;
        return 1;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.build_query_failed",
            "Could not query the build request.");
        return 0;
    }
}

std::uint32_t CancelBuild(
    void* context,
    project_abi::ProjectBuildHandle handle,
    tye::abi::ModuleError* error) noexcept {
    if (context == nullptr || !handle.IsValid()) return 0;
    auto& manager = State(context);
    std::lock_guard lock(manager.Mutex);
    const auto found = manager.Builds.find(handle.Value);
    if (found == manager.Builds.end()) {
        tye::abi::SetModuleError(error, "project.build_stale",
            "The build request is stale or released.");
        return 0;
    }
    if (found->second.Phase == project_abi::ProjectBuildPhase::Prepared) {
        const auto session = manager.Sessions.find(found->second.Session);
        if (session == manager.Sessions.end()) {
            tye::abi::SetModuleError(error, "project.session_stale",
                "The build's project session no longer exists.");
            return 0;
        }
        found->second.Phase = project_abi::ProjectBuildPhase::Cancelled;
        session->second.ActiveBuild = 0;
    } else if (found->second.Phase == project_abi::ProjectBuildPhase::Running) {
        found->second.Phase = project_abi::ProjectBuildPhase::CancelRequested;
    }
    return 1;
}

struct PreparedBuildPublication final {
    std::string Temporary;
    std::optional<FileVersion> CandidateVersion, ManifestVersion, LiveManifestVersion, TemporaryVersion;
    ~PreparedBuildPublication() { if (!Temporary.empty()) ::unlink(Temporary.c_str()); }
};

bool PrepareBuildPublication(const ProjectBuild& build, const std::string& projectRoot,
    PreparedBuildPublication& prepared, tye::abi::ModuleError* error) {
    if (build.PublishTo.empty()) return true;
    const auto reject = [&](const char* message) {
        tye::abi::SetModuleError(error, "project.build_publish_failed", message);
        return false;
    };
    auto target = tye::project::ValidateExistingPathWithinRoot(projectRoot, build.PublishTo);
    auto sidecar = tye::project::ValidateExistingPathWithinRoot(projectRoot,
        build.OutputArtifact.string() + ".manifest.json");
    auto liveSidecar = tye::project::ValidateExistingPathWithinRoot(projectRoot,
        build.PublishTo.string() + ".manifest.json");
    if (!target || target.Value() != build.PublishTo || !sidecar || !liveSidecar ||
        sidecar.Value() != build.OutputArtifact.string() + ".manifest.json" ||
        liveSidecar.Value() != build.PublishTo.string() + ".manifest.json")
        return reject("Publication paths changed during the build.");
    prepared.ManifestVersion = ReadFileVersion(sidecar.Value());
    prepared.LiveManifestVersion = ReadFileVersion(liveSidecar.Value());
    auto manifest = tye::ReadJsonInput(sidecar.Value());
    auto currentManifest = tye::ReadJsonInput(liveSidecar.Value());
    if (!manifest || !currentManifest || manifest.Value() != build.PublishManifest ||
        currentManifest.Value() != build.PublishManifest ||
        !build.PublishVersion || ReadFileVersion(build.PublishTo) != build.PublishVersion ||
        !prepared.ManifestVersion || !prepared.LiveManifestVersion ||
        ReadFileVersion(sidecar.Value()) != prepared.ManifestVersion ||
        ReadFileVersion(liveSidecar.Value()) != prepared.LiveManifestVersion)
        return reject("The module declaration or live library changed; explicit contract migration is required.");
    // A no-op build must not queue a needless module replacement.
    if (build.PublishVersion->Size == prepared.CandidateVersion->Size) {
        std::ifstream live(build.PublishTo, std::ios::binary), candidate(build.OutputArtifact, std::ios::binary);
        std::array<char, 65536> left{}, right{};
        bool equal = true;
        while (live && candidate && equal) {
            live.read(left.data(), left.size()); candidate.read(right.data(), right.size());
            equal = live.gcount() == candidate.gcount() &&
                std::equal(left.begin(), left.begin() + live.gcount(), right.begin());
        }
        if (equal && live.eof() && candidate.eof() && !live.bad() && !candidate.bad()) return true;
    }
    prepared.Temporary = (build.PublishTo.parent_path() / ".tye-build-publish-XXXXXX").string();
    const auto fd = ::mkstemp(prepared.Temporary.data());
    // Never unlink the unexpanded pattern if creation failed.
    if (fd < 0) prepared.Temporary.clear();
    if (fd < 0) return reject("Could not create a module publication temporary file.");
    struct TemporaryFile final {
        int Descriptor;
        ~TemporaryFile() { if (Descriptor >= 0) ::close(Descriptor); }
    } cleanup{fd};
    bool success = true;
    std::ifstream input(build.OutputArtifact, std::ios::binary);
    std::array<char, 65536> buffer{};
    while (input && success) {
        input.read(buffer.data(), buffer.size());
        const auto bytes = input.gcount();
        for (std::streamsize offset = 0; offset < bytes;) {
            const auto written = ::write(fd, buffer.data() + offset, bytes - offset);
            if (written > 0) offset += written;
            else if (written < 0 && errno == EINTR) continue;
            else { success = false; break; }
        }
    }
    success = success && input.eof() && !input.bad();
    struct stat original{};
    if (::stat(build.PublishTo.c_str(), &original) != 0 ||
        ::fchmod(fd, original.st_mode & 0777) != 0) success = false;
    if (success) {
        while (::fsync(fd) != 0) {
            if (errno != EINTR) { success = false; break; }
        }
    }
    if (::close(fd) != 0) success = false;
    cleanup.Descriptor = -1;
    if (!success) return reject("Could not prepare the project module; the previous library remains active.");
    prepared.TemporaryVersion = ReadFileVersion(prepared.Temporary);
    if (!prepared.TemporaryVersion) return reject("The prepared module disappeared.");
    return true;
}

// Only short identity checks and the atomic rename remain under manager.Mutex.
bool CommitBuildPublication(const ProjectBuild& build, const std::string& projectRoot,
    const PreparedBuildPublication& prepared, tye::abi::ModuleError* error) {
    const auto reject = [&](const char* message) {
        tye::abi::SetModuleError(error, "project.build_publish_failed", message);
        return false;
    };
    const auto candidate = tye::project::ValidateExistingPathWithinRoot(projectRoot, build.OutputArtifact);
    if (!candidate || candidate.Value() != build.OutputArtifact ||
        ReadFileVersion(build.OutputArtifact) != prepared.CandidateVersion)
        return reject("The candidate library changed while preparing publication.");
    if (build.PublishTo.empty()) return true;
    const auto target = tye::project::ValidateExistingPathWithinRoot(projectRoot, build.PublishTo);
    if (!target || target.Value() != build.PublishTo ||
        ReadFileVersion(build.PublishTo) != build.PublishVersion ||
        ReadFileVersion(build.OutputArtifact.string() + ".manifest.json") != prepared.ManifestVersion ||
        ReadFileVersion(build.PublishTo.string() + ".manifest.json") != prepared.LiveManifestVersion)
        return reject("Publication inputs changed; the previous library remains active.");
    if (!prepared.Temporary.empty() &&
        (ReadFileVersion(prepared.Temporary) != prepared.TemporaryVersion ||
         InjectFailure("build_publish_replace") ||
         ::rename(prepared.Temporary.c_str(), build.PublishTo.c_str()) != 0))
        return reject("Could not atomically publish the project module; the previous library remains active.");
    return true;
}

std::uint32_t ReportBuildResult(
    void* context,
    project_abi::ProjectBuildHandle handle,
    const project_abi::ProjectBuildCompletionReport* report,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || report == nullptr ||
            report->StructSize < sizeof(*report) ||
            (report->DiagnosticMessage.Size != 0 &&
                report->DiagnosticMessage.Data == nullptr) ||
            (report->DiagnosticCode.Size != 0 &&
                report->DiagnosticCode.Data == nullptr) ||
            report->DiagnosticMessage.Size > 65536 ||
            report->DiagnosticCode.Size > 128 || report->HasExitCode > 1) {
            tye::abi::SetModuleError(error, "project.build_result_invalid",
                "A valid report with bounded diagnostic code and message is required.");
            return 0;
        }
        std::string diagnosticCode = Copy(report->DiagnosticCode);
        std::string diagnostic = Copy(report->DiagnosticMessage);
        auto& manager = State(context);
        std::unique_lock lock(manager.Mutex);
        auto found = manager.Builds.find(handle.Value);
        if (found == manager.Builds.end() ||
            found->second.Completing ||
            (found->second.Phase != project_abi::ProjectBuildPhase::Running &&
             found->second.Phase != project_abi::ProjectBuildPhase::CancelRequested) ||
            (found->second.Phase == project_abi::ProjectBuildPhase::CancelRequested &&
             report->Completion != project_abi::ProjectBuildCompletion::Cancelled)) {
            tye::abi::SetModuleError(error, "project.build_state_invalid",
                "The completion does not match a running or cancel-requested build.");
            return 0;
        }
        if (report->Completion == project_abi::ProjectBuildCompletion::Succeeded) {
            if (report->HasExitCode == 0 || report->ExitCode != 0) {
                tye::abi::SetModuleError(error, "project.build_result_invalid",
                    "A successful compiler run must report exit code zero.");
                return 0;
            }
            if (manager.Sessions.at(found->second.Session).ActiveArtifactGeneration == UINT64_MAX) {
                tye::abi::SetModuleError(error, "project.build_generation_exhausted",
                    "The project artifact generation space is exhausted.");
                return 0;
            }
            const auto build = found->second;
            const auto root = manager.Sessions.at(build.Session).ProjectRoot;
            auto artifact = (build.RetainCandidate ? build.OutputArtifact : build.PublishTo).string();
            found->second.Completing = true;
            struct CompletionGuard final {
                ProjectManagerState& Manager;
                std::unique_lock<std::mutex>& Lock;
                std::uint64_t Build;
                ~CompletionGuard() {
                    if (!Lock.owns_lock()) Lock.lock();
                    const auto found = Manager.Builds.find(Build);
                    if (found != Manager.Builds.end()) found->second.Completing = false;
                }
            } completing{manager, lock, handle.Value};
            lock.unlock();
            PreparedBuildPublication prepared;
            prepared.CandidateVersion = ReadFileVersion(build.OutputArtifact);
            std::error_code ioError;
            const auto directory = std::filesystem::canonical(build.CandidateDirectory, ioError);
            const auto candidate = tye::project::ValidateExistingPathWithinRoot(root, build.OutputArtifact);
            if (ioError || directory != build.CandidateDirectory || !candidate ||
                candidate.Value() != build.OutputArtifact || !prepared.CandidateVersion ||
                !prepared.CandidateVersion->Size) {
                tye::abi::SetModuleError(error, "project.build_artifact_invalid",
                    "The successful build did not produce a regular artifact in its candidate directory.");
                return 0;
            }
            if (!PrepareBuildPublication(build, root, prepared, error)) return 0;
            lock.lock();
            // Cancel can win while copying. An in-flight completion keeps its
            // own candidate alive, but can never publish after cancellation.
            found = manager.Builds.find(handle.Value);
            auto session = manager.Sessions.find(build.Session);
            if (found == manager.Builds.end() || !found->second.Completing ||
                found->second.Phase != project_abi::ProjectBuildPhase::Running ||
                session == manager.Sessions.end() || session->second.ActiveBuild != handle.Value) {
                tye::abi::SetModuleError(error, "project.build_state_invalid",
                    "The build was cancelled or changed before publication.");
                return 0;
            }
            if (!CommitBuildPublication(build, root, prepared, error)) return 0;
            session->second.ActiveArtifact.swap(artifact);
            ++session->second.ActiveArtifactGeneration;
            found->second.Phase = project_abi::ProjectBuildPhase::Succeeded;
        } else if (report->Completion == project_abi::ProjectBuildCompletion::Failed) {
            found->second.Phase = project_abi::ProjectBuildPhase::Failed;
        } else if (report->Completion == project_abi::ProjectBuildCompletion::Cancelled) {
            found->second.Phase = project_abi::ProjectBuildPhase::Cancelled;
        } else {
            tye::abi::SetModuleError(error, "project.build_result_invalid",
                "The build completion kind is invalid.");
            return 0;
        }
        found->second.DiagnosticCode.swap(diagnosticCode);
        found->second.Diagnostic.swap(diagnostic);
        found->second.ExitCode = report->ExitCode;
        found->second.HasExitCode = report->HasExitCode != 0;
        manager.Sessions.at(found->second.Session).ActiveBuild = 0;
        return 1;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.build_result_failed",
            "Could not record the build completion.");
        return 0;
    }
}

std::uint32_t ReleaseBuild(
    void* context,
    project_abi::ProjectBuildHandle handle,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid()) return 0;
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.Builds.find(handle.Value);
        if (found == manager.Builds.end() || !Terminal(found->second.Phase)) {
            tye::abi::SetModuleError(error, "project.build_release_invalid",
                "Only a completed build can be released.");
            return 0;
        }
        if (found->second.Phase != project_abi::ProjectBuildPhase::Succeeded ||
            !found->second.RetainCandidate) {
            const auto session = manager.Sessions.find(found->second.Session);
            if (session == manager.Sessions.end()) {
                tye::abi::SetModuleError(error, "project.session_stale",
                    "The build's project session no longer exists.");
                return 0;
            }
            const auto root = std::filesystem::path(session->second.ProjectRoot);
            bool retainHistory = false;
            if (found->second.Phase != project_abi::ProjectBuildPhase::Succeeded) {
                std::filesystem::path manifestPath;
                if (!ResolveExisting(root, tye::project::layout::Manifest, manifestPath, error,
                                     "project.manifest_path_invalid")) return 0;
                auto manifest = tye::ReadJsonInput(manifestPath);
                Json::Object project;
                std::string failure;
                if (!manifest || !ParseProjectSettings(manifest.Value(), project,
                                                        retainHistory, failure)) {
                    tye::abi::SetModuleError(error, "project.build_settings_invalid",
                        manifest ? failure : manifest.GetError().Message());
                    return 0;
                }
            }
            if (!retainHistory) {
                const auto& candidate = found->second.CandidateDirectory;
                const auto expectedName = std::to_string(found->second.Session) +
                    "-" + std::to_string(handle.Value);
                std::error_code ioError;
                const auto resolved = tye::project::ValidateExistingPathWithinRoot(
                    root, candidate);
                if ((candidate.filename() != expectedName &&
                     !candidate.filename().string().starts_with(expectedName + "-")) ||
                    candidate.parent_path().filename() != "build-candidates" ||
                    !resolved || resolved.Value() != candidate ||
                    !std::filesystem::is_directory(candidate, ioError) || ioError) {
                    tye::abi::SetModuleError(error, "project.build_cleanup_invalid",
                        "The completed build candidate is not an owned directory.");
                    return 0;
                }
                if (InjectFailure("build_cleanup")) {
                    tye::abi::SetModuleError(error, "project.build_cleanup_failed",
                        "ProjectManager injected a retryable build cleanup failure.");
                    return 0;
                }
                if (!RemoveBuildCandidate(root, candidate)) {
                    tye::abi::SetModuleError(error, "project.build_cleanup_failed",
                        "Could not remove the completed build candidate.");
                    return 0;
                }
            }
        }
        manager.Builds.erase(found);
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.build_release_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.build_release_failed",
            "Could not release the completed build.");
        return 0;
    }
}

bool ObserveProfileEditInputs(
    const std::filesystem::path& root, std::string_view profile,
    std::vector<std::filesystem::path> paths,
    std::vector<FileObservation>& observations,
    tye::abi::ModuleError* error,
    const std::vector<FileObservation>* validatedInputs,
    const std::filesystem::path& sharedRoot) {
    if (validatedInputs != nullptr && Observe(paths) != *validatedInputs) {
        tye::abi::SetModuleError(error, "project.edit_input_changed",
            "A project plan input changed while validating the edit.");
        return false;
    }
    Json parsed(nullptr);
    std::string failure;
    if (!Parser(profile).Parse(parsed, failure)) {
        tye::abi::SetModuleError(error, "project.edit_profile_invalid", failure);
        return false;
    }
    const auto* object = parsed.AsObject();
    const auto* modulesValue = object == nullptr ? nullptr : Find(*object, "modules");
    const auto* modules = modulesValue == nullptr ? nullptr : modulesValue->AsArray();
    if (modules == nullptr) {
        tye::abi::SetModuleError(error, "project.edit_profile_invalid",
                                 "The profile edit has no module list.");
        return false;
    }
    for (const auto& item : *modules) {
        const auto* entry = item.AsObject();
        std::string manifest;
        if (entry == nullptr || !RequiredString(*entry, "manifest", manifest)) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid",
                                     "A profile module has no manifest path.");
            return false;
        }
        std::filesystem::path resolved;
        if (!ResolveArtifact(root, sharedRoot, manifest, resolved, error,
                             "project.edit_module_manifest_invalid")) return false;
        if (std::find(paths.begin(), paths.end(), resolved) == paths.end())
            paths.push_back(std::move(resolved));
    }
    if (object != nullptr && (Schema(*object, 4.0) || Schema(*object,5.0))) {
        const auto* enabledValue = Find(*object, "enabledPlugins");
        const auto* enabled = enabledValue == nullptr ? nullptr
            : enabledValue->AsArray();
        if (enabled == nullptr) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid",
                "Plugin profiles require enabledPlugins.");
            return false;
        }
        if (!enabled->empty()) {
            Json::Object catalog;
            std::unordered_map<std::string, PluginPackage> packages;
            if (!LoadInstalledPlugins(root, false, catalog, packages, error, &paths,
                                      nullptr, sharedRoot)) return false;
        }
    }
    const auto* worldsValue = Find(*object, "worlds");
    const auto* worlds = worldsValue == nullptr ? nullptr : worldsValue->AsArray();
    if (worlds != nullptr) {
        for (const auto& item : *worlds) {
            const auto* world = item.AsObject();
            if (world == nullptr || Find(*world, "content") == nullptr) continue;
            std::string content;
            std::filesystem::path resolved;
            if (!RequiredString(*world, "content", content) ||
                !ResolveExisting(root, content, resolved, error,
                    "project.world_content_path_invalid")) return false;
            if (std::find(paths.begin(), paths.end(), resolved) == paths.end())
                paths.push_back(std::move(resolved));
        }
    }
    std::sort(paths.begin(), paths.end());
    observations = Observe(paths, true);
    if (std::any_of(observations.begin(), observations.end(),
            [](const FileObservation& observation) {
                return !observation.Exists || !observation.Content.has_value();
            })) {
        tye::abi::SetModuleError(error, "project.edit_input_changed",
            "A project plan input could not be read while observing the edit.");
        return false;
    }
    if (validatedInputs != nullptr && std::any_of(
            validatedInputs->begin(), validatedInputs->end(),
            [&](const FileObservation& input) {
                const auto found = std::find_if(observations.begin(), observations.end(),
                    [&](const auto& observed) { return observed.Path == input.Path; });
                return found == observations.end() || found->Exists != input.Exists ||
                    found->Size != input.Size || found->Modified != input.Modified;
            })) {
        tye::abi::SetModuleError(error, "project.edit_input_changed",
            "A project plan input changed while validating the edit.");
        return false;
    }
    return true;
}

std::uint32_t PrepareProfileEdit(
    void* context, const project_abi::ProjectOpenRequest* request,
    project_abi::StringView replacement,
    project_abi::ProjectProfileEditHandle* output,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || output == nullptr ||
            (replacement.Data == nullptr && replacement.Size != 0)) {
            tye::abi::SetModuleError(error, "project.edit_request_invalid",
                                     "A profile edit requires a context, content and output.");
            return 0;
        }
        *output = {};
        auto content = Copy(replacement);
        std::vector<std::filesystem::path> inputs;
        std::filesystem::path cacheRoot;
        std::filesystem::path profilePath;
        std::filesystem::path projectRoot;
        std::vector<FileObservation> validatedInputs;
        bool requiresDiscovery=false;
        if (EmitPlan(request, sink, error, &inputs, &cacheRoot,
                     &content, &profilePath, nullptr, &projectRoot,
                     &validatedInputs, nullptr, false, true, &requiresDiscovery) == 0) return 0;
        if (inputs.size() < 2 || profilePath == inputs.front()) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid",
                                     "A profile edit must target a separate profile file.");
            return 0;
        }
        auto original = tye::ReadJsonInput(profilePath);
        if (!original) {
            tye::abi::SetModuleError(error, original.GetError().Code(),
                                     original.GetError().Message());
            return 0;
        }
        std::vector<FileObservation> observations;
        if (!ObserveProfileEditInputs(projectRoot, content,
                inputs, observations, error, &validatedInputs, CopySharedModuleRoot(*request))) return 0;
        ProjectProfileEdit edit{
            projectRoot, std::move(profilePath),
            std::move(content), std::move(original).Value(),
            std::move(observations)};
        edit.RequiresDiscovery=requiresDiscovery;
        edit.SharedModuleRoot = CopySharedModuleRoot(*request);
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto value = TakeProjectIdentity(manager.NextProfileEdit);
        if (value == 0) {
            tye::abi::SetModuleError(error, "project.edit_identity_exhausted",
                "The profile edit identity space is exhausted.");
            return 0;
        }
        manager.ProfileEdits.emplace(value, std::move(edit));
        output->Value = value;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.edit_prepare_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.edit_prepare_failed",
                                 "Could not prepare the profile edit.");
        return 0;
    }
}

std::uint32_t BeginProfileEdit(
    void* context, const project_abi::ProjectOpenRequest* request,
    project_abi::ProjectProfileEditHandle* output,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || output == nullptr) {
            tye::abi::SetModuleError(error, "project.edit_request_invalid",
                                     "A profile edit requires a context and output.");
            return 0;
        }
        *output = {};
        std::vector<std::filesystem::path> inputs;
        std::filesystem::path cacheRoot;
        std::filesystem::path profilePath;
        std::filesystem::path projectRoot;
        std::string original;
        std::vector<FileObservation> validatedInputs;
        bool requiresDiscovery=false;
        if (EmitPlan(request, sink, error, &inputs, &cacheRoot,
                     nullptr, &profilePath, &original, &projectRoot,
                     &validatedInputs, nullptr, false, true, &requiresDiscovery) == 0) return 0;
        if (inputs.size() < 2 || profilePath == inputs.front()) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid",
                                     "A profile edit must target a separate profile file.");
            return 0;
        }
        auto current = tye::ReadJsonInput(profilePath);
        if (!current || current.Value() != original) {
            tye::abi::SetModuleError(error, "project.edit_input_changed",
                "The profile changed while preparing the edit.");
            return 0;
        }
        std::vector<FileObservation> observations;
        if (!ObserveProfileEditInputs(projectRoot, original,
                inputs, observations, error, &validatedInputs, CopySharedModuleRoot(*request))) return 0;
        ProjectProfileEdit edit{
            projectRoot, std::move(profilePath),
            original, std::move(original),
            std::move(observations)};
        edit.RequiresDiscovery=requiresDiscovery;
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto value = TakeProjectIdentity(manager.NextProfileEdit);
        if (value == 0) {
            tye::abi::SetModuleError(error, "project.edit_identity_exhausted",
                "The profile edit identity space is exhausted.");
            return 0;
        }
        manager.ProfileEdits.emplace(value, std::move(edit));
        output->Value = value;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.edit_begin_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.edit_begin_failed",
                                 "Could not begin the profile edit.");
        return 0;
    }
}

std::uint32_t ApplyProfileEdit(
    void* context, project_abi::ProjectProfileEditHandle handle,
    const project_abi::ProjectProfileEditOperation* operation,
    project_abi::ProjectPlanSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || operation == nullptr ||
            operation->StructSize < sizeof(*operation) || operation->Reserved != 0 ||
            operation->Enabled > 1 ||
            (operation->WorldKey.Data == nullptr && operation->WorldKey.Size != 0) ||
            (operation->Value.Data == nullptr && operation->Value.Size != 0)) {
            tye::abi::SetModuleError(error, "project.edit_operation_invalid",
                                     "A profile edit operation has an invalid shape.");
            return 0;
        }
        auto& manager = State(context);
        ProjectProfileEdit candidate;
        {
            std::lock_guard lock(manager.Mutex);
            const auto found = manager.ProfileEdits.find(handle.Value);
            if (found == manager.ProfileEdits.end()) {
                tye::abi::SetModuleError(error, "project.edit_candidate_stale",
                                         "The profile edit candidate is stale or cancelled.");
                return 0;
            }
            candidate = found->second;
        }
        std::vector<std::filesystem::path> observedPaths;
        observedPaths.reserve(candidate.Inputs.size());
        for (const auto& input : candidate.Inputs) observedPaths.push_back(input.Path);
        if (Observe(observedPaths, true) != candidate.Inputs) {
            tye::abi::SetModuleError(error, "project.edit_input_changed",
                                     "A project plan input changed after the edit began.");
            return 0;
        }
        Json root(nullptr);
        std::string parseError;
        if (!Parser(candidate.Replacement).Parse(root, parseError)) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid", parseError);
            return 0;
        }
        auto* profile = root.AsObject();
        const auto worldKey = Copy(operation->WorldKey);
        const auto value = Copy(operation->Value);
        if (profile == nullptr) return 0;
        const auto mutableField = [&](std::string_view key) -> Json* {
            const auto found = profile->find(key);
            return found == profile->end() ? nullptr : &found->second;
        };
        const auto worldOperation =
            operation->Kind == project_abi::ProjectProfileEditOperationKind::WorldModule ||
            operation->Kind == project_abi::ProjectProfileEditOperationKind::WorldStartActive ||
            operation->Kind == project_abi::ProjectProfileEditOperationKind::WorldValidation ||
            operation->Kind == project_abi::ProjectProfileEditOperationKind::PluginWorld ||
            operation->Kind == project_abi::ProjectProfileEditOperationKind::WorldOptionalCommand ||
            operation->Kind == project_abi::ProjectProfileEditOperationKind::WorldExecutionDependency;
        if (worldOperation == worldKey.empty()) {
            tye::abi::SetModuleError(error, "project.edit_operation_invalid",
                "World operations require a World key; project module operations do not.");
            return 0;
        }
        if(Schema(*profile,5.0) && worldOperation && operation->Kind!=project_abi::ProjectProfileEditOperationKind::WorldStartActive &&
            operation->Kind!=project_abi::ProjectProfileEditOperationKind::PluginWorld){
            tye::abi::SetModuleError(error,"project.world_author_required","Edit module selection, validation and execution dependencies in the World author file; the Profile owns only the World route.");return 0;
        }
        Json::Object* world = nullptr;
        if (worldOperation) {
            auto* worldsValue = mutableField("worlds");
            auto* worlds = worldsValue == nullptr ? nullptr
                : worldsValue->AsArray();
            if (worlds == nullptr) {
                tye::abi::SetModuleError(error, "project.edit_world_invalid",
                    "The profile has no World list.");
                return 0;
            }
            for (auto& entry : *worlds) {
                auto* object = entry.AsObject();
                const auto* key = object == nullptr ? nullptr : Find(*object, "key");
                const auto* text = key == nullptr ? nullptr : key->AsString();
                if (text != nullptr && *text == worldKey) {
                    world = object;
                    break;
                }
            }
            if (world == nullptr) {
                tye::abi::SetModuleError(error, "project.edit_world_unknown",
                    "The edited World key is not declared in this profile.");
                return 0;
            }
        }
        const auto editMembership = [&](Json::Array& installed) {
            auto existing = std::find_if(installed.begin(), installed.end(),
                [&](const Json& item) {
                    const auto* text = item.AsString();
                    return text != nullptr && *text == value;
                });
            if (operation->Enabled != 0 && existing == installed.end())
                installed.emplace_back(value);
            if (operation->Enabled == 0 && existing != installed.end())
                installed.erase(existing);
        };
        const auto findDeclaredModule = [&](Json::Object*& selected) -> bool {
            selected = nullptr;
            auto* modulesValue = mutableField("modules");
            auto* modules = modulesValue == nullptr ? nullptr
                : modulesValue->AsArray();
            if (modules == nullptr || value.empty()) {
                tye::abi::SetModuleError(error, "project.edit_module_invalid",
                    "A module edit requires a declared module id.");
                return false;
            }
            for (auto& moduleEntry : *modules) {
                auto* module = moduleEntry.AsObject();
                std::string manifest;
                if (module == nullptr || !RequiredString(*module, "manifest", manifest))
                    continue;
                std::filesystem::path manifestPath;
                if (!ResolveArtifact(candidate.ProjectRoot, candidate.SharedModuleRoot, manifest,
                                     manifestPath, error,
                                     "project.edit_module_manifest_invalid")) return false;
                Json::Object descriptor;
                std::string failure, code;
                if (!LoadObject(manifestPath, descriptor, failure, code)) {
                    tye::abi::SetModuleError(error,
                        code.empty() ? "project.edit_module_manifest_invalid" : code,
                        failure);
                    return false;
                }
                std::string moduleId;
                if (RequiredString(descriptor, "id", moduleId) && moduleId == value) {
                    if (selected != nullptr) {
                        tye::abi::SetModuleError(error, "project.edit_module_ambiguous",
                            "Multiple manifests declare the same module id.");
                        return false;
                    }
                    selected = module;
                }
            }
            if (selected == nullptr) {
                tye::abi::SetModuleError(error, "project.edit_module_unknown",
                    "The module id has no package in this project profile.");
                return false;
            }
            return true;
        };
        switch (operation->Kind) {
            case project_abi::ProjectProfileEditOperationKind::WorldExecutionDependency: {
                const std::array endpoints{operation->FirstModule,operation->FirstPort,operation->SecondModule,operation->SecondPort};
                for(auto item:endpoints)if(!item.Data || !item.Size || item.Size>256 || std::memchr(item.Data,0,item.Size)) {
                    tye::abi::SetModuleError(error,"project.edit_order_invalid","Order requires bounded named endpoints.");return 0;
                }
                const auto firstModule=Copy(operation->FirstModule),firstPort=Copy(operation->FirstPort),
                    secondModule=Copy(operation->SecondModule),secondPort=Copy(operation->SecondPort);
                const auto* install=Find(*world,"install");const auto* installed=install?install->AsArray():nullptr;
                const auto has=[&](const auto& id){return installed && std::any_of(installed->begin(),installed->end(),[&](const auto& v){return v.AsString() && *v.AsString()==id;});};
                if(operation->Enabled!=1 || !value.empty() || !has(firstModule) || !has(secondModule) ||
                    (firstModule==secondModule && firstPort==secondPort)) {
                    tye::abi::SetModuleError(error,"project.edit_order_invalid","Only additive order between distinct installed World endpoints is allowed.");return 0;
                }
                auto found=world->find("commandPortDependencies");
                if(found==world->end())found=world->emplace("commandPortDependencies",Json(Json::Array{})).first;
                auto* dependencies=found->second.AsArray();if(!dependencies)return 0;
                bool exists=false;
                std::map<std::pair<std::string,std::string>,std::vector<std::pair<std::string,std::string>>> graph;
                for(const auto& entry:*dependencies) {
                    const auto* edge=entry.AsObject();std::string a,b,c,d;
                    if(!edge || !RequiredString(*edge,"firstModule",a) || !RequiredString(*edge,"firstPort",b) ||
                        !RequiredString(*edge,"secondModule",c) || !RequiredString(*edge,"secondPort",d))return 0;
                    exists|=a==firstModule && b==firstPort && c==secondModule && d==secondPort;
                    graph[{a,b}].push_back({c,d});
                }
                graph[{firstModule,firstPort}].push_back({secondModule,secondPort});
                std::set<std::pair<std::string,std::string>> seen;
                std::vector<std::pair<std::string,std::string>> stack{{secondModule,secondPort}};
                while(!stack.empty()){auto item=stack.back();stack.pop_back();
                    if(item==std::pair{firstModule,firstPort}){tye::abi::SetModuleError(error,"project.edit_order_cycle","Order creates a dependency cycle.");return 0;}
                    if(seen.insert(item).second)for(auto next:graph[item])stack.push_back(std::move(next));}
                // Startup installs World modules incrementally. Activate only
                // after both endpoint owners have reached that installation step.
                const auto rank=[&](const auto& id){return std::find_if(installed->begin(),installed->end(),
                    [&](const auto& item){return item.AsString() && *item.AsString()==id;})-installed->begin();};
                const auto& activation=rank(firstModule)>rank(secondModule)?firstModule:secondModule;
                if(!exists)dependencies->emplace_back(Json::Object{{"firstModule",Json(firstModule)},{"firstPort",Json(firstPort)},
                    {"secondModule",Json(secondModule)},{"secondPort",Json(secondPort)},{"activationModule",Json(activation)}});
                break;
            }
            case project_abi::ProjectProfileEditOperationKind::WorldModule: {
                auto found = world->find("install");
                auto* installed = found == world->end() ? nullptr : found->second.AsArray();
                if (installed == nullptr) {
                    tye::abi::SetModuleError(error, "project.edit_module_invalid",
                                             "World module edits require an install list and module id.");
                    return 0;
                }
                Json::Object* declared = nullptr;
                if (!findDeclaredModule(declared)) return 0;
                editMembership(*installed);
                break;
            }
            case project_abi::ProjectProfileEditOperationKind::WorldStartActive:
                if (!value.empty()) {
                    tye::abi::SetModuleError(error, "project.edit_operation_invalid",
                                             "World activation does not accept a value string.");
                    return 0;
                }
                world->insert_or_assign("startActive", Json(operation->Enabled != 0));
                break;
            case project_abi::ProjectProfileEditOperationKind::WorldValidation:
                if (value != "release" && value != "debug" && value != "safe") {
                    tye::abi::SetModuleError(error, "project.edit_validation_invalid",
                                             "World validation must be release, debug or safe.");
                    return 0;
                }
                world->insert_or_assign("validation", Json(value));
                break;
            case project_abi::ProjectProfileEditOperationKind::WorldOptionalCommand: {
                if ((!Schema(*profile, 4.0) && !Schema(*profile,5.0)) || value.empty()) {
                    tye::abi::SetModuleError(error, "project.edit_command_invalid",
                        "Optional Command edits require schema 4 and a stable key.");
                    return 0;
                }
                auto found = world->find("optionalCommands");
                if (found == world->end())
                    found = world->emplace("optionalCommands", Json(Json::Array{})).first;
                auto* selected = found->second.AsArray();
                if (selected == nullptr) {
                    tye::abi::SetModuleError(error, "project.edit_command_invalid",
                        "World optionalCommands must be an array.");
                    return 0;
                }
                editMembership(*selected);
                break;
            }
            case project_abi::ProjectProfileEditOperationKind::StaticModule: {
                auto* staticValue = mutableField("staticInstall");
                auto* installed = staticValue == nullptr ? nullptr
                    : staticValue->AsArray();
                Json::Object* declared = nullptr;
                if (installed == nullptr || !findDeclaredModule(declared)) return 0;
                editMembership(*installed);
                break;
            }
            case project_abi::ProjectProfileEditOperationKind::ModuleWatch: {
                Json::Object* declared = nullptr;
                if (!findDeclaredModule(declared)) return 0;
                declared->insert_or_assign("watch", Json(operation->Enabled != 0));
                break;
            }
            case project_abi::ProjectProfileEditOperationKind::UpgradePluginProfile:
                if (!Schema(*profile, 3.0) || !value.empty() ||
                    operation->Enabled != 0) {
                    tye::abi::SetModuleError(error, "project.edit_upgrade_invalid",
                        "Only schema 3 profiles can be upgraded to plugin schema 4.");
                    return 0;
                }
                profile->insert_or_assign("schemaVersion",
                    Json(Json::Number{4.0, "4"}));
                profile->insert_or_assign("enabledPlugins", Json(Json::Array{}));
                break;
            case project_abi::ProjectProfileEditOperationKind::PluginEnable:
            case project_abi::ProjectProfileEditOperationKind::PluginWorld: {
                auto* selectedValue = mutableField("enabledPlugins");
                auto* selected = selectedValue == nullptr ? nullptr
                    : selectedValue->AsArray();
                if ((!Schema(*profile, 4.0) && !Schema(*profile,5.0)) || selected == nullptr || value.empty()) {
                    tye::abi::SetModuleError(error, "project.edit_plugin_invalid",
                        "Plugin edits require schema 4 and a plugin id.");
                    return 0;
                }
                auto found = std::find_if(selected->begin(), selected->end(),
                    [&](const Json& entry) {
                        const auto* object = entry.AsObject();
                        const auto* id = object == nullptr ? nullptr
                            : Find(*object, "id");
                        const auto* text = id == nullptr ? nullptr : id->AsString();
                        return text != nullptr && *text == value;
                    });
                if (operation->Kind ==
                    project_abi::ProjectProfileEditOperationKind::PluginEnable) {
                    if (operation->Enabled != 0 && found == selected->end()) {
                        Json::Object entry;
                        entry.emplace("id", Json(value));
                        entry.emplace("worlds", Json(Json::Array{}));
                        selected->emplace_back(std::move(entry));
                    } else if (operation->Enabled == 0 && found != selected->end()) {
                        selected->erase(found);
                    } else if (operation->Enabled == 0) {
                        tye::abi::SetModuleError(error, "project.edit_plugin_unknown",
                            "The plugin is not enabled in this profile.");
                        return 0;
                    }
                    break;
                }
                if (found == selected->end() && operation->Enabled != 0) {
                    Json::Object entry;
                    entry.emplace("id", Json(value));
                    entry.emplace("worlds", Json(Json::Array{Json(worldKey)}));
                    selected->emplace_back(std::move(entry));
                    break;
                }
                if (found == selected->end()) {
                    tye::abi::SetModuleError(error, "project.edit_plugin_unknown",
                        "The plugin is not enabled in this profile.");
                    return 0;
                }
                auto* entry = found->AsObject();
                if (entry == nullptr) return 0;
                auto worlds = entry->find("worlds");
                auto* keys = worlds == entry->end() ? nullptr
                    : worlds->second.AsArray();
                if (keys == nullptr) {
                    tye::abi::SetModuleError(error, "project.edit_plugin_invalid",
                        "The enabled plugin has no World selection list.");
                    return 0;
                }
                const auto selectedKey = std::find_if(keys->begin(), keys->end(),
                    [&](const Json& item) {
                        const auto* text = item.AsString();
                        return text != nullptr && *text == worldKey;
                    });
                if (operation->Enabled != 0 && selectedKey == keys->end())
                    keys->emplace_back(worldKey);
                if (operation->Enabled == 0 && selectedKey != keys->end())
                    keys->erase(selectedKey);
                break;
            }
            default:
                tye::abi::SetModuleError(error, "project.edit_operation_invalid",
                                         "The profile edit operation kind is unknown.");
                return 0;
        }
        std::string updated;
        AppendJson(updated, root);
        const auto rootText = candidate.ProjectRoot.string();
        const auto profileText = candidate.ProfilePath.lexically_relative(
            candidate.ProjectRoot).generic_string();
        const project_abi::ProjectOpenRequest request{
            sizeof(project_abi::ProjectOpenRequest), View(rootText), View(profileText),
            View(candidate.SharedModuleRoot)};
        std::vector<std::filesystem::path> inputs;
        std::filesystem::path cacheRoot;
        std::vector<FileObservation> validatedInputs;
        bool requiresDiscovery=false;
        if (EmitPlan(&request, sink, error, &inputs, &cacheRoot,
                &updated, nullptr, nullptr, nullptr, &validatedInputs, nullptr, false, true, &requiresDiscovery) == 0) return 0;
        std::vector<FileObservation> updatedInputs;
        if (!ObserveProfileEditInputs(candidate.ProjectRoot, updated,
                std::move(inputs), updatedInputs, error, &validatedInputs, candidate.SharedModuleRoot)) return 0;
        if (Observe(observedPaths, true) != candidate.Inputs) {
            tye::abi::SetModuleError(error, "project.edit_input_changed",
                "A project plan input changed while validating the edit.");
            return 0;
        }
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.ProfileEdits.find(handle.Value);
        if (found == manager.ProfileEdits.end() ||
            found->second.Revision != candidate.Revision) {
            tye::abi::SetModuleError(error, "project.edit_candidate_stale",
                                     "The profile edit candidate changed during validation.");
            return 0;
        }
        if (found->second.Revision == UINT64_MAX) {
            tye::abi::SetModuleError(error, "project.edit_revision_exhausted",
                "The profile edit revision space is exhausted.");
            return 0;
        }
        found->second.Replacement = std::move(updated);
        found->second.Inputs = std::move(updatedInputs);
        found->second.RequiresDiscovery=requiresDiscovery;
        ++found->second.Revision;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.edit_operation_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.edit_operation_failed",
                                 "Could not apply the profile edit operation.");
        return 0;
    }
}

std::uint32_t ReadProfileSelections(
    void* context, project_abi::ProjectProfileEditHandle handle,
    project_abi::ProjectProfileSelectionSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || sink == nullptr ||
            sink->StructSize < sizeof(*sink) || sink->Reserved != 0 ||
            sink->Context == nullptr || sink->AddSelection == nullptr) {
            tye::abi::SetModuleError(error, "project.edit_selection_invalid",
                "Reading selections requires a live candidate and complete sink.");
            return 0;
        }
        ProjectProfileEdit candidate;
        {
            auto& manager = State(context);
            std::lock_guard lock(manager.Mutex);
            const auto found = manager.ProfileEdits.find(handle.Value);
            if (found == manager.ProfileEdits.end()) {
                tye::abi::SetModuleError(error, "project.edit_candidate_stale",
                    "The profile edit candidate is stale or cancelled.");
                return 0;
            }
            candidate = found->second;
        }
        Json parsed(nullptr);
        std::string failure;
        if (!Parser(candidate.Replacement).Parse(parsed, failure)) {
            tye::abi::SetModuleError(error, "project.edit_profile_invalid", failure);
            return 0;
        }
        const auto* profile = parsed.AsObject();
        if (profile == nullptr) return 0;
        const auto emit = [&](project_abi::ProjectProfileSelectionKind kind,
                              std::string_view world,
                              std::string_view value) {
            const project_abi::ProjectProfileSelectionView selection{
                sizeof(project_abi::ProjectProfileSelectionView), kind, 0, 0,
                View(world), View(value)};
            return sink->AddSelection(sink->Context, &selection, error) != 0;
        };
        const auto* modulesValue = Find(*profile, "modules");
        const auto* modules = modulesValue == nullptr ? nullptr
            : modulesValue->AsArray();
        if (modules == nullptr) return 0;
        for (const auto& entry : *modules) {
            const auto* module = entry.AsObject();
            const auto* watchValue = module == nullptr ? nullptr
                : Find(*module, "watch");
            const auto* watch = watchValue == nullptr ? nullptr
                : watchValue->AsBool();
            if (watch == nullptr || !*watch) continue;
            std::string manifest;
            if (!RequiredString(*module, "manifest", manifest)) return 0;
            std::filesystem::path path;
            if (!ResolveArtifact(candidate.ProjectRoot, candidate.SharedModuleRoot, manifest, path, error,
                                 "project.edit_module_manifest_invalid")) return 0;
            Json::Object descriptor;
            std::string code, id;
            if (!LoadObject(path, descriptor, failure, code) ||
                !RequiredString(descriptor, "id", id) ||
                !emit(project_abi::ProjectProfileSelectionKind::ModuleWatch,
                      {}, id)) return 0;
        }
        const auto emitArray = [&](const Json::Array* array,
                                   project_abi::ProjectProfileSelectionKind kind,
                                   std::string_view world) {
            if (array == nullptr) return false;
            for (const auto& item : *array) {
                const auto* text = item.AsString();
                if (text == nullptr || !emit(kind, world, *text)) return false;
            }
            return true;
        };
        const auto* staticValue = Find(*profile, "staticInstall");
        if (!emitArray(staticValue == nullptr ? nullptr : staticValue->AsArray(),
                       project_abi::ProjectProfileSelectionKind::StaticModule,
                       {})) return 0;
        const auto* worldsValue = Find(*profile, "worlds");
        const auto* worlds = worldsValue == nullptr ? nullptr
            : worldsValue->AsArray();
        if (worlds == nullptr) return 0;
        for (const auto& entry : *worlds) {
            const auto* world = entry.AsObject();
            std::optional<tye::project::WorldDocument> author;
            if(Schema(*profile,5.0)){
                std::string content;std::filesystem::path path;
                if(!world || !RequiredString(*world,"content",content) || !ResolveExisting(candidate.ProjectRoot,content,path,error,"project.world_content_path_invalid"))return 0;
                auto parsedWorld=tye::project::ReadWorldDocument(path);if(!parsedWorld){tye::abi::SetModuleError(error,parsedWorld.GetError().Code(),parsedWorld.GetError().Message());return 0;}
                author=std::move(parsedWorld).Value();
            }
            std::string key;
            if (world == nullptr || !RequiredString(*world, "key", key)) return 0;
            if(author)world=&author->Object;
            const auto* installValue = Find(*world, "install");
            if (!emitArray(installValue == nullptr ? nullptr
                                                : installValue->AsArray(),
                           project_abi::ProjectProfileSelectionKind::WorldModule,
                           key)) return 0;
            if (Schema(*profile, 4.0) || Schema(*profile,5.0)) {
                const auto* commandValue = Find(*world, "optionalCommands");
                if (commandValue != nullptr &&
                    !emitArray(commandValue->AsArray(),
                        project_abi::ProjectProfileSelectionKind::WorldOptionalCommand,
                        key)) return 0;
            }
        }
        if (Schema(*profile, 4.0) || Schema(*profile,5.0)) {
            const auto* pluginsValue = Find(*profile, "enabledPlugins");
            const auto* plugins = pluginsValue == nullptr ? nullptr
                : pluginsValue->AsArray();
            if (plugins == nullptr) return 0;
            for (const auto& entry : *plugins) {
                const auto* plugin = entry.AsObject();
                std::string id;
                if (plugin == nullptr || !RequiredString(*plugin, "id", id) ||
                    !emit(project_abi::ProjectProfileSelectionKind::PluginEnabled,
                          {}, id)) return 0;
                const auto* selectedValue = Find(*plugin, "worlds");
                const auto* selected = selectedValue == nullptr ? nullptr
                    : selectedValue->AsArray();
                if (selected == nullptr) return 0;
                for (const auto& world : *selected) {
                    const auto* key = world.AsString();
                    if (key == nullptr || !emit(
                            project_abi::ProjectProfileSelectionKind::PluginWorld,
                            *key, id)) return 0;
                }
            }
        }
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.edit_selection_failed",
            exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.edit_selection_failed",
            "Could not read explicit project selections.");
        return 0;
    }
}

enum class JsonWriteResult { Committed, Stale, RetryableFailure };

struct TemporaryJsonFile final {
    int Descriptor;
    const std::string& Path;
    ~TemporaryJsonFile() {
        if (Descriptor >= 0) ::close(Descriptor);
        ::unlink(Path.c_str());
    }
};

JsonWriteResult WriteJsonAtomically(
    const std::filesystem::path& path, std::string_view content,
    std::string_view original, const std::vector<FileObservation>& inputs,
    std::string_view failureStage, std::string& failure) {
    auto pattern = path.string() + ".tye-edit-XXXXXX";
    const int fd = ::mkstemp(pattern.data());
    if (fd < 0) {
        failure = "Could not create a temporary project file.";
        return JsonWriteResult::RetryableFailure;
    }
    TemporaryJsonFile temporary{fd, pattern};
    bool written = true;
    for (std::size_t offset = 0; offset < content.size();) {
        const auto count = ::write(fd, content.data() + offset,
                                   content.size() - offset);
        if (count > 0) {
            offset += static_cast<std::size_t>(count);
        } else if (count < 0 && errno == EINTR) {
            continue;
        } else {
            written = false;
            break;
        }
    }
    if (written && !InjectFailure(std::string(failureStage) + "_write")) {
        while (::fsync(fd) != 0) {
            if (errno != EINTR) { written = false; break; }
        }
    } else {
        written = false;
    }
    if (::close(fd) != 0) written = false;
    temporary.Descriptor = -1;
    if (!written || InjectFailure(std::string(failureStage) + "_replace")) {
        failure = "Could not finish the temporary project file.";
        return JsonWriteResult::RetryableFailure;
    }
    std::error_code statusError;
    const auto permissions = std::filesystem::status(path, statusError).permissions();
    if (!statusError) {
        std::error_code permissionError;
        std::filesystem::permissions(pattern, permissions, permissionError);
        if (permissionError) {
            failure = "Could not preserve project file permissions.";
            return JsonWriteResult::RetryableFailure;
        }
    }
    std::vector<std::filesystem::path> paths;
    paths.reserve(inputs.size());
    for (const auto& input : inputs) paths.push_back(input.Path);
    const auto current = tye::ReadJsonInput(path);
    if (!current || current.Value() != original ||
        Observe(paths, true) != inputs) {
        failure = "A project input changed before file publication.";
        return JsonWriteResult::Stale;
    }
    std::error_code renameError;
    std::filesystem::rename(pattern, path, renameError);
    if (renameError) {
        failure = "Could not publish the project file: " + renameError.message();
        return JsonWriteResult::RetryableFailure;
    }
    return JsonWriteResult::Committed;
}

#include "base/MarkerDeclarationAuthoring.inc"

std::uint32_t ReadProjectSettings(
    void* context, project_abi::ProjectSessionHandle handle,
    project_abi::ProjectSettingsView* output,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || output == nullptr ||
            output->StructSize < sizeof(*output)) {
            tye::abi::SetModuleError(error, "project.settings_request_invalid",
                "A project session and settings output are required.");
            return 0;
        }
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto session = manager.Sessions.find(handle.Value);
        if (session == manager.Sessions.end()) {
            tye::abi::SetModuleError(error, "project.session_stale",
                "The project session is stale or already closed.");
            return 0;
        }
        const auto root = std::filesystem::path(session->second.ProjectRoot);
        std::filesystem::path path;
        if (!ResolveExisting(root, tye::project::layout::Manifest, path, error,
                             "project.manifest_path_invalid")) return 0;
        auto content = tye::ReadJsonInput(path);
        Json::Object project;
        std::string failure;
        bool retainHistory = false;
        if (!content || !ParseProjectSettings(content.Value(), project,
                                              retainHistory, failure)) {
            tye::abi::SetModuleError(error, "project.settings_invalid",
                content ? failure : content.GetError().Message());
            return 0;
        }
        std::string name;
        if(!RequiredString(project,"name",name) || !ValidProjectDisplayName(name)){
            tye::abi::SetModuleError(error,"project.settings_name_invalid","Project name must contain 1–256 UTF-8 bytes without control characters.");return 0;
        }
        *output = project_abi::ProjectSettingsView{};
        output->RetainHistory = retainHistory ? 1u : 0u;
        output->Revision = SettingsRevision(content.Value());
        std::memcpy(output->Name,name.data(),name.size());
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.settings_read_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.settings_read_failed",
            "Could not read project settings.");
        return 0;
    }
}

std::uint32_t WriteProjectSettings(
    void* context, project_abi::ProjectSessionHandle handle,
    std::uint64_t expectedRevision, std::uint8_t retainHistory,const std::string_view* name,
    project_abi::ProjectSettingsWriteStatus* status,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() ||
            expectedRevision == 0 || retainHistory > 1 || status == nullptr || (name && !ValidProjectDisplayName(*name))) {
            tye::abi::SetModuleError(error, "project.settings_request_invalid",
                "A valid session, revision, boolean setting and status are required.");
            return 0;
        }
        *status = project_abi::ProjectSettingsWriteStatus::RetryableFailure;
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto session = manager.Sessions.find(handle.Value);
        if (session == manager.Sessions.end()) {
            tye::abi::SetModuleError(error, "project.session_stale",
                "The project session is stale or already closed.");
            return 0;
        }
        const auto root = std::filesystem::path(session->second.ProjectRoot);
        std::filesystem::path path;
        if (!ResolveExisting(root, tye::project::layout::Manifest, path, error,
                             "project.manifest_path_invalid")) return 0;
        auto content = tye::ReadJsonInput(path);
        Json::Object project;
        std::string failure;
        bool currentSetting = false;
        if (!content || !ParseProjectSettings(content.Value(), project,
                                              currentSetting, failure)) {
            tye::abi::SetModuleError(error, "project.settings_invalid",
                content ? failure : content.GetError().Message());
            return 0;
        }
        if (SettingsRevision(content.Value()) != expectedRevision) {
            *status = project_abi::ProjectSettingsWriteStatus::Stale;
            return 1;
        }
        std::string currentName;RequiredString(project,"name",currentName);
        if (currentSetting == (retainHistory != 0) && (!name || *name==currentName)) {
            *status = project_abi::ProjectSettingsWriteStatus::Committed;
            return 1;
        }
        project.insert_or_assign("retainHistory", Json(retainHistory != 0));
        if(name)project.insert_or_assign("name",Json(std::string(*name)));
        std::string replacement;
        AppendJson(replacement, Json(std::move(project)));
        const auto inputs = Observe({path}, true);
        if (inputs.size() != 1 || inputs.front().Content != content.Value()) {
            *status = project_abi::ProjectSettingsWriteStatus::Stale;
            return 1;
        }
        const auto write = WriteJsonAtomically(
            path, replacement, content.Value(), inputs, "settings", failure);
        if (write == JsonWriteResult::Stale) {
            *status = project_abi::ProjectSettingsWriteStatus::Stale;
        } else if (write == JsonWriteResult::RetryableFailure) {
            tye::abi::SetModuleError(error, "project.settings_write_retryable", failure);
        } else {
            *status = project_abi::ProjectSettingsWriteStatus::Committed;
        }
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.settings_write_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.settings_write_failed",
            "Could not write project settings.");
        return 0;
    }
}

std::uint32_t SetRetainHistory(void* context,project_abi::ProjectSessionHandle session,std::uint64_t revision,std::uint8_t enabled,
    project_abi::ProjectSettingsWriteStatus* status,tye::abi::ModuleError* error)noexcept{
    return WriteProjectSettings(context,session,revision,enabled,nullptr,status,error);
}
std::uint32_t WriteSettingsValues(void* context,project_abi::ProjectSessionHandle session,const project_abi::ProjectSettingsView* values,
    project_abi::ProjectSettingsWriteStatus* status,tye::abi::ModuleError* error)noexcept{
    if(!values || values->StructSize<sizeof(*values) || values->Reserved0 || values->Reserved1 || !std::memchr(values->Name,0,sizeof(values->Name))){
        tye::abi::SetModuleError(error,"project.settings_request_invalid","Settings write requires a complete bounded value record.");return 0;
    }
    const std::string_view name(values->Name);
    return WriteProjectSettings(context,session,values->Revision,values->RetainHistory,&name,status,error);
}

std::uint32_t CommitProfileEdit(
    void* context, project_abi::ProjectProfileEditHandle handle,
    project_abi::ProjectProfileEditStatus* status,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || !handle.IsValid() || status == nullptr) {
            tye::abi::SetModuleError(error, "project.edit_commit_invalid",
                                     "A profile edit commit requires a candidate and status output.");
            return 0;
        }
        *status = project_abi::ProjectProfileEditStatus::RetryableFailure;
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto found = manager.ProfileEdits.find(handle.Value);
        if (found == manager.ProfileEdits.end()) {
            *status = project_abi::ProjectProfileEditStatus::Stale;
            tye::abi::SetModuleError(error, "project.edit_candidate_stale",
                                     "The profile edit candidate is stale or cancelled.");
            return 1;
        }
        auto& edit = found->second;
        auto current = tye::ReadJsonInput(edit.ProfilePath);
        if (!current || current.Value() != edit.Original) {
            manager.ProfileEdits.erase(found);
            *status = project_abi::ProjectProfileEditStatus::Stale;
            tye::abi::SetModuleError(error, "project.edit_input_changed",
                                     "The profile changed after the edit was prepared.");
            return 1;
        }
        std::vector<std::filesystem::path> paths;
        paths.reserve(edit.Inputs.size());
        for (const auto& input : edit.Inputs) paths.push_back(input.Path);
        if (Observe(paths, true) != edit.Inputs) {
            manager.ProfileEdits.erase(found);
            *status = project_abi::ProjectProfileEditStatus::Stale;
            tye::abi::SetModuleError(error, "project.edit_input_changed",
                                     "A project plan input changed after preparation.");
            return 1;
        }
        std::string failure;
        const auto write = WriteJsonAtomically(
            edit.ProfilePath, edit.Replacement, edit.Original, edit.Inputs,
            "edit", failure);
        if (write == JsonWriteResult::Stale) {
            manager.ProfileEdits.erase(found);
            *status = project_abi::ProjectProfileEditStatus::Stale;
            tye::abi::SetModuleError(error, "project.edit_input_changed", failure);
            return 1;
        }
        if (write == JsonWriteResult::RetryableFailure) {
            tye::abi::SetModuleError(error, "project.edit_commit_retryable", failure);
            return 1;
        }
        manager.ProfileEdits.erase(found);
        *status = project_abi::ProjectProfileEditStatus::Committed;
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.edit_commit_retryable", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.edit_commit_retryable",
                                 "Could not commit the profile edit.");
        return 0;
    }
}

void CancelProfileEdit(
    void* context, project_abi::ProjectProfileEditHandle handle) noexcept {
    if (context == nullptr || !handle.IsValid()) return;
    try {
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        manager.ProfileEdits.erase(handle.Value);
    } catch (...) {
    }
}


template<class... Args>
std::uint32_t AcceptSourcePlanInput(Args...) noexcept { return 1; }

project_abi::ProjectPlanSink AuthoringSink(void* context){
    project_abi::ProjectPlanSink sink{};
    sink.Context = context;
    sink.SetIdentity = &AcceptSourcePlanInput<void*, project_abi::StringView, project_abi::StringView, tye::abi::ModuleError*>;
    sink.SetCacheRoot = &AcceptSourcePlanInput<void*, project_abi::StringView, tye::abi::ModuleError*>;
    sink.AddInputDependency = sink.SetCacheRoot;
    sink.SetResourceRoots = sink.SetIdentity;
    sink.SetResourceUpdatePolicy = &AcceptSourcePlanInput<void*, const project_abi::ProjectResourceUpdateView*, tye::abi::ModuleError*>;
    sink.AddDataCatalog = &AcceptSourcePlanInput<void*, project_abi::StringView, project_abi::StringView, project_abi::StringView, tye::abi::ModuleError*>;
    sink.AddImporter = &AcceptSourcePlanInput<void*, project_abi::StringView, project_abi::StringView, project_abi::StringView, project_abi::StringView, const project_abi::StringView*, std::uint32_t, tye::abi::ModuleError*>;
    sink.AddModule = &AcceptSourcePlanInput<void*, project_abi::StringView, std::uint32_t, tye::abi::ModuleError*>;
    sink.AddStaticInstall = sink.SetCacheRoot;
    sink.AddWorld = &AcceptSourcePlanInput<void*, project_abi::StringView, project_abi::StringView, project_abi::ProjectValidationMode, tye::abi::ModuleError*>;
    sink.AddWorldInstall = sink.SetIdentity;
    sink.AddResourceRepresentation = &AcceptSourcePlanInput<void*, const project_abi::ProjectResourceRepresentationView*, tye::abi::ModuleError*>;
    sink.AddWorldCommandPortDependency = &AcceptSourcePlanInput<void*, project_abi::StringView, project_abi::StringView, project_abi::StringView, project_abi::StringView, project_abi::StringView, project_abi::StringView, tye::abi::ModuleError*>;
    sink.SetWorldStartActive = &AcceptSourcePlanInput<void*, project_abi::StringView, std::uint8_t, tye::abi::ModuleError*>;
    sink.AddWorldOptionalCommand = sink.SetIdentity;
    return sink;
}

std::uint32_t CollectProjectSources(void* context, const project_abi::ProjectOpenRequest* request,
    project_abi::ProjectSourcePlanSink* output, tye::abi::ModuleError* error) noexcept {
    try {
        if (!context || !request || !output || output->StructSize < sizeof(*output) ||
            output->Reserved || !output->Context || !output->Publish) {
            tye::abi::SetModuleError(error, "project.source_plan_invalid", "A complete source plan request and sink are required.");
            return 0;
        }
        auto sink=AuthoringSink(context);
        std::vector<std::filesystem::path> inputs;
        std::vector<FileObservation> observations;
        std::filesystem::path cache, profilePath, root;
        std::string profileContent;
        if (!EmitPlan(request, &sink, error, &inputs, &cache, nullptr, &profilePath,
                      &profileContent, &root, &observations, nullptr, true)) return 0;
        Json::Object project;
        std::string failure, code;
        if (!LoadObject(root / ".tye/project.json", project, failure, code))
            throw std::runtime_error(failure);
        Json profile(nullptr);
        if (!Parser(profileContent).Parse(profile, failure) || !profile.AsObject())
            throw std::runtime_error("The selected profile is invalid.");
        auto plan = tye::project::sources::Collect(root, project, *profile.AsObject(),
                                                   CopySharedModuleRoot(*request));
        Json::Array sourceInputs;
        for (const auto& input : inputs) sourceInputs.emplace_back(input.string());
        plan.AsObject()->emplace("inputs", Json(std::move(sourceInputs)));
        if (Observe(inputs, true) != observations)
            throw std::runtime_error("Project inputs changed during source discovery; retry.");
        std::string text;
        AppendJson(text, plan);
        return output->Publish(output->Context, View(text), error);
    } catch (const std::exception& failure) {
        tye::abi::SetModuleError(error, "project.source_plan_failed", failure.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.source_plan_failed", "Project source discovery failed.");
        return 0;
    }
}

tye::Result<std::shared_ptr<tye::project::detail::AuthorFiles>> AuthorFileSession(void* context,project_abi::ProjectSessionHandle handle) {
    using Store=std::shared_ptr<tye::project::detail::AuthorFiles>;
    if(!context || !handle.IsValid())return tye::Result<Store>::Failure("project.author_session_invalid","A live project session is required.");
    auto& manager=State(context);std::lock_guard lock(manager.Mutex);
    const auto found=manager.Sessions.find(handle.Value);
    if(found==manager.Sessions.end())return tye::Result<Store>::Failure("project.session_missing","The project session is not open.");
    auto& session=found->second;
    if(!session.AuthorFiles)session.AuthorFiles=std::make_shared<tye::project::detail::AuthorFiles>(session.ProjectRoot,handle.Value);
    return tye::Result<Store>::Success(session.AuthorFiles);
}
template<class Action>std::uint32_t AuthorFileCall(void* context,project_abi::ProjectSessionHandle handle,tye::abi::ModuleError* error,Action&& action,bool exclusive=false) noexcept {
    try {
        auto session=AuthorFileSession(context,handle);
        if(!session){tye::abi::SetModuleError(error,session.GetError().Code(),session.GetError().Message());return 0;}
        auto operation=session.Value()->AcquireOperation(exclusive);
        if(!operation){tye::abi::SetModuleError(error,operation.GetError().Code(),operation.GetError().Message());return 0;}
        auto result=action(*session.Value());
        if(!result){tye::abi::SetModuleError(error,result.GetError().Code(),result.GetError().Message());return 0;}
        return 1;
    }catch(const std::bad_alloc&){tye::abi::SetModuleError(error,"project.author_allocation_failed","Author file preparation could not retain its bounded input.");return 0;}
    catch(const std::exception& failure){tye::abi::SetModuleError(error,"project.author_operation_failed",failure.what());return 0;}
}
project_abi::ProjectAuthorFileApi AuthorFileProvider{
    sizeof(project_abi::ProjectAuthorFileApi),0,&Manager,
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::StringView path,project_abi::AuthorFileSink* sink,project_abi::AuthorFileObservation* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!sink || !output || !path.Data || !path.Size || path.Size>4096){tye::abi::SetModuleError(error,"project.author_read_invalid","A bounded project path, sink and observation output are required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto result=files.Read({path.Data,path.Size},*sink,error);if(result)*output=result.Value();return result;});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::AuthorFileObservation observation,const std::uint8_t* bytes,std::uint64_t size,project_abi::AuthorFileDraft* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!output){tye::abi::SetModuleError(error,"project.author_write_invalid","An author draft output is required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto result=files.Prepare(observation,bytes,size);if(result)*output=result.Value();return result;});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::AuthorFileDraft draft,project_abi::AuthorFileCommit* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!output || output->StructSize<sizeof(*output)){tye::abi::SetModuleError(error,"project.author_commit_invalid","A complete author commit output is required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto result=files.Commit(draft);if(result)*output=result.Value();return result;});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::AuthorFileDraft draft,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        return AuthorFileCall(context,handle,error,[&](auto& files){return files.Cancel(draft);});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::AuthorFileObservation observation,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        return AuthorFileCall(context,handle,error,[&](auto& files){return files.Release(observation);});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,const project_abi::AuthorFileChange* changes,std::uint32_t count,project_abi::AuthorFileCommit* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!output || output->StructSize<sizeof(*output) || !count || count>4 || !changes){tye::abi::SetModuleError(error,"project.author_batch_invalid","A bounded batch and complete commit output are required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto result=files.ApplyBatch({changes,count});if(result)*output=result.Value();return result;},true);
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::AuthorFileObservation observation,project_abi::AuthorFileObservationInfo* output,tye::abi::ModuleError* error)noexcept->std::uint32_t{
        if(!output || output->StructSize<sizeof(*output)){tye::abi::SetModuleError(error,"project.author_describe_invalid","A complete original observation description output is required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto result=files.Describe(observation);if(result)*output=result.Value();return result;});
    }
};

tye::Result<std::filesystem::path> AuthorAssetRoot(void* context,project_abi::ProjectSessionHandle handle){
    if(!context || !handle.IsValid())return tye::Result<std::filesystem::path>::Failure("project.session_missing","A project session is required.");
    auto& manager=State(context);std::lock_guard lock(manager.Mutex);
    const auto found=manager.Sessions.find(handle.Value);
    if(found==manager.Sessions.end())return tye::Result<std::filesystem::path>::Failure("project.session_missing","The project session is closed.");
    Json parsed(nullptr);std::string failure,logical;
    if(!Parser(found->second.ProfileContent).Parse(parsed,failure) || !parsed.AsObject())return tye::Result<std::filesystem::path>::Failure("project.profile_invalid","The committed profile is invalid.");
    const auto* value=Find(*parsed.AsObject(),"resources");const auto* resources=value?value->AsObject():nullptr;
    if(!resources || !RequiredString(*resources,"assetRoot",logical))return tye::Result<std::filesystem::path>::Failure("project.asset_root_invalid","The committed profile has no asset root.");
    return tye::project::ResolveExistingPathWithinRoot(found->second.ProjectRoot,logical);
}
project_abi::ProjectAssetApi AssetProvider{
    sizeof(project_abi::ProjectAssetApi),0,&Manager,
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::ProjectAssetId* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!output){tye::abi::SetModuleError(error,"project.asset_output_invalid","An asset identity output is required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files){auto root=AuthorAssetRoot(context,handle);if(!root)return tye::Result<project_abi::ProjectAssetId>::Failure(root.GetError());auto result=files.GenerateAssetId(root.Value());if(result)*output=result.Value();return result;});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,const project_abi::ProjectAssetId* ids,std::uint32_t count,project_abi::ProjectAssetLocation* output,std::uint32_t capacity,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(count>4096 || count>capacity || (count && (!ids || !output))){tye::abi::SetModuleError(error,"project.asset_output_invalid","A bounded asset batch and complete output capacity are required.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files)->tye::Result<void>{auto root=AuthorAssetRoot(context,handle);if(!root)return tye::Result<void>::Failure(root.GetError());auto result=files.ResolveAssets(root.Value(),{ids,count});if(!result)return tye::Result<void>::Failure(result.GetError());std::copy(result.Value().begin(),result.Value().end(),output);return tye::Result<void>::Success();});
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::ProjectPlanCandidateHandle candidate,project_abi::StringView key,project_abi::ProjectWorldFileRoute* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        try{
            if(!context || !handle.IsValid() || !output || !key.Data || !key.Size || key.Size>=sizeof(output->Key))return 0;
            auto& manager=State(context);std::lock_guard lock(manager.Mutex);const auto found=manager.Sessions.find(handle.Value);
            if(found==manager.Sessions.end()){tye::abi::SetModuleError(error,"project.session_missing","The project session is closed.");return 0;}
            const std::string* content=&found->second.ProfileContent;
            if(candidate.IsValid()) {
                if(!found->second.Candidate || found->second.Candidate->Handle.Value!=candidate.Value){tye::abi::SetModuleError(error,"project.refresh_candidate_stale","World route candidate is stale.");return 0;}
                content=&found->second.Candidate->ProfileContent;
            }
            Json parsed(nullptr);std::string failure;
            if(!Parser(*content).Parse(parsed,failure) || !parsed.AsObject())return 0;
            const auto* value=Find(*parsed.AsObject(),"worlds");const auto* worlds=value?value->AsArray():nullptr;
            if(worlds)for(const auto& entry:*worlds){const auto* world=entry.AsObject();std::string name,path;
                if(!world || !RequiredString(*world,"key",name) || name!=std::string_view(key.Data,key.Size))continue;
                if(!RequiredString(*world,"content",path) || path.size()>=sizeof(output->Path))break;
                project_abi::ProjectWorldFileRoute route;std::memcpy(route.Key,name.data(),name.size());std::memcpy(route.Path,path.data(),path.size());*output=route;return 1;}
            tye::abi::SetModuleError(error,"project.world_content_unbound","This World has no author file route.");return 0;
        }catch(...){tye::abi::SetModuleError(error,"project.world_route_failed","Could not retain the copied World file route.");return 0;}
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::StringView path,project_abi::ProjectAssetPath* output,tye::abi::ModuleError* error) noexcept->std::uint32_t{
        if(!output || !path.Data || !path.Size || path.Size>4096 || std::memchr(path.Data,0,path.Size)){
            tye::abi::SetModuleError(error,"project.asset_path_invalid","A bounded project-relative asset path and copied output are required.");return 0;
        }
        return AuthorFileCall(context,handle,error,[&](auto& files)->tye::Result<void>{
            auto root=AuthorAssetRoot(context,handle);if(!root)return tye::Result<void>::Failure(root.GetError());
            auto result=files.LocateAssetPath(root.Value(),{path.Data,path.Size});if(!result)return tye::Result<void>::Failure(result.GetError());
            *output=result.Value();return tye::Result<void>::Success();
        });
    },
    [](void* context,project_abi::ProjectSessionHandle handle,project_abi::StringView path,project_abi::ProjectAssetLocation* output,tye::abi::ModuleError* error)noexcept->std::uint32_t{
        if(!output || !path.Data || !path.Size || path.Size>4096 || std::memchr(path.Data,0,path.Size)){tye::abi::SetModuleError(error,"project.asset_path_invalid","Identity registration requires an existing bounded project asset path.");return 0;}
        return AuthorFileCall(context,handle,error,[&](auto& files)->tye::Result<void>{auto root=AuthorAssetRoot(context,handle);if(!root)return tye::Result<void>::Failure(root.GetError());
            auto result=files.EnsureAssetIdentity(root.Value(),{path.Data,path.Size});if(!result)return tye::Result<void>::Failure(result.GetError());*output=result.Value();return tye::Result<void>::Success();},true);
    }
};

project_abi::ProjectSourcePlanApi SourceProvider{
    sizeof(project_abi::ProjectSourcePlanApi), 0, &Manager, &CollectProjectSources};
project_abi::ProjectAssetIndexApi AssetIndexProvider{
    sizeof(project_abi::ProjectAssetIndexApi),0,&Manager,
    [](void* context,project_abi::ProjectSessionHandle session,std::uint64_t expected,std::uint32_t first,
        project_abi::ProjectAssetLocation* rows,std::uint32_t capacity,project_abi::ProjectAssetIndexPage* page,tye::abi::ModuleError* error)noexcept->std::uint32_t{
        if(!page || page->StructSize<sizeof(*page) || capacity>project_abi::MaxAssetIndexPage || (capacity && !rows)){
            tye::abi::SetModuleError(error,"project.asset_index_output_invalid","Asset index needs a bounded complete copied output page.");return 0;
        }
        return AuthorFileCall(context,session,error,[&](auto& files)->tye::Result<void>{
            auto root=AuthorAssetRoot(context,session);if(!root)return tye::Result<void>::Failure(root.GetError());
            auto result=files.ReadAssetIndex(root.Value(),expected,first,capacity);if(!result)return tye::Result<void>::Failure(result.GetError());
            if(!result.Value().Rows.empty())std::copy(result.Value().Rows.begin(),result.Value().Rows.end(),rows);*page=result.Value().Page;return tye::Result<void>::Success();
        });
    }
};

project_abi::ProjectBuildApi BuildProvider{
    sizeof(project_abi::ProjectBuildApi), 0, &Manager,
    &PrepareBuild, &MarkBuildRunning, &QueryBuild, &CancelBuild,
    &ReportBuildResult, &ReleaseBuild,
};

project_abi::ProjectSettingsApi SettingsProvider{
    sizeof(project_abi::ProjectSettingsApi), 0, &Manager,
    &ReadProjectSettings, &SetRetainHistory,&WriteSettingsValues,
};

project_abi::ProjectWorkspaceApi WorkspaceProvider{
    sizeof(project_abi::ProjectWorkspaceApi), 0, &Manager, &ListDirectory, &CreateMarkerDeclaration,
    &ResolveWorldFile,
};

std::uint32_t ProfileRequiresDiscovery(void* context,project_abi::ProjectProfileEditHandle handle,
    std::uint32_t* output,tye::abi::ModuleError* error) noexcept {
    if(!context || !output)return 0;
    auto& state=State(context);std::lock_guard lock(state.Mutex);
    const auto found=state.ProfileEdits.find(handle.Value);
    if(found==state.ProfileEdits.end()) {
        tye::abi::SetModuleError(error,"project.edit_candidate_stale","The profile draft is no longer available.");return 0;
    }
    *output=found->second.RequiresDiscovery?1u:0u;return 1;
}
project_abi::ProjectProfileEditApi ProfileEditProvider{
    sizeof(project_abi::ProjectProfileEditApi), 0, &Manager,
    &PrepareProfileEdit, &CommitProfileEdit, &CancelProfileEdit,
    &BeginProfileEdit, &ApplyProfileEdit, &ReadProfileSelections, &ProfileRequiresDiscovery,
};

tye::package::detail::PackageManager Packages;
auto PackageProvider = Packages.Interface();
auto PackageLifecycleProvider = Packages.Lifecycle();

project_abi::ProjectManagerApi Provider{
    sizeof(project_abi::ProjectManagerApi),
    0,
    &Manager,
    &OpenProject,
    &PrepareRefresh,
    &CommitRefresh,
    &CancelRefresh,
    &CloseProject,
};

constexpr std::array<tye::abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<tye::abi::StringView, 0> HostServices{};
constexpr std::array<tye::abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array<tye::abi::ControlDescriptor, 0> Controls{};
constexpr std::array<tye::abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<tye::abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectAssetIndexApi::TyeCapabilityId,{"Project asset index",19},
        project_abi::ProjectAssetIndexApi::TyeCapabilityVersion,sizeof(project_abi::ProjectAssetIndexApi),
        project_abi::ProjectAssetIndexApi::TyeCapabilityContractHash,&AssetIndexProvider},
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectAssetApi::TyeCapabilityId,{"Project asset identities",24},
        project_abi::ProjectAssetApi::TyeCapabilityVersion,sizeof(project_abi::ProjectAssetApi),
        project_abi::ProjectAssetApi::TyeCapabilityContractHash,&AssetProvider},
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectAuthorFileApi::TyeCapabilityId,{"Project author files",20},
        project_abi::ProjectAuthorFileApi::TyeCapabilityVersion,sizeof(project_abi::ProjectAuthorFileApi),
        project_abi::ProjectAuthorFileApi::TyeCapabilityContractHash,&AuthorFileProvider},
    tye::abi::CapabilityDescriptor{
        tye::package::abi::PackageLifecycleApi::TyeCapabilityId,
        {"Package lifecycle",17},tye::package::abi::PackageLifecycleApi::TyeCapabilityVersion,
        sizeof(tye::package::abi::PackageLifecycleApi),tye::package::abi::PackageLifecycleApi::TyeCapabilityContractHash,&PackageLifecycleProvider},
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectSourcePlanApi::TyeCapabilityId,
        {"Project source plan", sizeof("Project source plan") - 1},
        project_abi::ProjectSourcePlanApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectSourcePlanApi),
        project_abi::ProjectSourcePlanApi::TyeCapabilityContractHash, &SourceProvider,
    },
    tye::abi::CapabilityDescriptor{
        tye::package::abi::PackageManagerApi::TyeCapabilityId,
        {"Project packages", sizeof("Project packages") - 1},
        tye::package::abi::PackageManagerApi::TyeCapabilityVersion,
        sizeof(tye::package::abi::PackageManagerApi),
        tye::package::abi::PackageManagerApi::TyeCapabilityContractHash,
        &PackageProvider,
    },
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectManagerApi::TyeCapabilityId,
        {"Project manager", sizeof("Project manager") - 1},
        project_abi::ProjectManagerApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectManagerApi),
        project_abi::ProjectManagerApi::TyeCapabilityContractHash,
        &Provider,
    },
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectBuildApi::TyeCapabilityId,
        {"Project build", sizeof("Project build") - 1},
        project_abi::ProjectBuildApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectBuildApi),
        project_abi::ProjectBuildApi::TyeCapabilityContractHash,
        &BuildProvider,
    },
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectSettingsApi::TyeCapabilityId,
        {"Project settings", sizeof("Project settings") - 1},
        project_abi::ProjectSettingsApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectSettingsApi),
        project_abi::ProjectSettingsApi::TyeCapabilityContractHash,
        &SettingsProvider,
    },
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectWorkspaceApi::TyeCapabilityId,
        {"Project workspace", sizeof("Project workspace") - 1},
        project_abi::ProjectWorkspaceApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectWorkspaceApi),
        project_abi::ProjectWorkspaceApi::TyeCapabilityContractHash,
        &WorkspaceProvider,
    },
    tye::abi::CapabilityDescriptor{
        project_abi::ProjectProfileEditApi::TyeCapabilityId,
        {"Project profile edit", sizeof("Project profile edit") - 1},
        project_abi::ProjectProfileEditApi::TyeCapabilityVersion,
        sizeof(project_abi::ProjectProfileEditApi),
        project_abi::ProjectProfileEditApi::TyeCapabilityContractHash,
        &ProfileEditProvider,
    },
};

const auto Descriptor = tye::abi::MakeRuntimeModuleDescriptor(
    tye::abi::RuntimeModuleKind::Ordinary,
    {"tye.project.default", sizeof("tye.project.default") - 1},
    {"Default ProjectManager", sizeof("Default ProjectManager") - 1},
    {"2.0.0", sizeof("2.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

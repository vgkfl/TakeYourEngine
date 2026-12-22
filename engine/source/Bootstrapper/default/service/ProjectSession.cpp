#include "ProjectSession.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <system_error>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <ModuleManager/include/coreOnly/tye/module/ModuleLoadRequest.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>

namespace tye::service {
namespace {

namespace project_abi = project::abi;

std::string Copy(project_abi::StringView value) {
    return value.Data == nullptr ? std::string{} : std::string(value.Data, value.Size);
}

std::string ReadText(const char* value, std::size_t capacity) {
    if (value == nullptr) return {};
    const auto* end = std::find(value, value + capacity, '\0');
    return std::string(value, end);
}

void SetError(abi::ModuleError* output, std::string_view code, std::string_view message) {
    if (output == nullptr) return;
    *output = {};
    const auto codeSize = std::min(code.size(), sizeof(output->Code) - 1);
    const auto messageSize = std::min(message.size(), sizeof(output->Message) - 1);
    std::memcpy(output->Code, code.data(), codeSize);
    std::memcpy(output->Message, message.data(), messageSize);
}

struct SinkState final {
    std::filesystem::path SharedModuleRoot;
    std::shared_ptr<const void> SharedReleaseLease;
    ProjectOpenResult Result;
    ResourceManagerConfig Resources;
    std::filesystem::path ApprovedRoot;
    std::unordered_set<std::string> Catalogs;
    std::unordered_set<std::string> Importers;
    std::unordered_set<std::uint64_t> RepresentationTypes;
    std::unordered_set<std::string> ModuleManifests;
    std::unordered_set<std::string> StaticInstalls;
    std::unordered_map<std::string, std::size_t> Worlds;
    bool IdentitySet = false;
    bool CacheRootSet = false;
    bool RootsSet = false;
    bool UpdatePolicySet = false;
    Error Failure;

    std::uint32_t Reject(
        abi::ModuleError* output,
        std::string_view code, std::string_view message) {
        if (Failure.Code().empty()) Failure = Error{code, message};
        SetError(output, code, message);
        return 0;
    }
};

SinkState& State(void* context) {
    return *static_cast<SinkState*>(context);
}

Result<std::filesystem::path> ValidateExistingOutput(
    const SinkState& state,
    const std::filesystem::path& path) {
    return project::ValidateExistingPathWithinRoot(
        state.ApprovedRoot, path);
}

Result<std::filesystem::path> ValidateCreatableOutput(
    const SinkState& state,
    const std::filesystem::path& path) {
    return project::ValidateCreatablePathWithinRoot(
        state.ApprovedRoot, path);
}

Result<std::filesystem::path> ValidateArtifactOutput(
    const SinkState& state, const std::filesystem::path& path, bool allowShared = true) {
    auto local = ValidateExistingOutput(state, path);
    if (local || !allowShared || state.SharedModuleRoot.empty()) return local;
    return project::ValidateExistingPathWithinRoot(state.SharedModuleRoot, path);
}

std::uint32_t SetIdentity(
    void* context,
    project_abi::StringView id,
    project_abi::StringView name,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto copiedId = Copy(id);
        const auto copiedName = Copy(name);
        if (state.IdentitySet || copiedId.empty() || copiedName.empty()) {
            return state.Reject(error, "project.plan_identity_invalid", "Project identity must be set exactly once with non-empty values.");
        }
        state.Result.Project.ProjectId = copiedId;
        state.Result.Project.ProjectName = copiedName;
        state.IdentitySet = true;
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy the project identity.");
    }
}

std::uint32_t SetCacheRoot(
    void* context,
    project_abi::StringView root,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto path = std::filesystem::path(Copy(root));
        auto validated = ValidateCreatableOutput(state, path);
        if (state.CacheRootSet || !validated) {
            return state.Reject(
                error,
                "project.plan_cache_root_invalid",
                !validated
                    ? validated.GetError().Message()
                    : "ProjectManager must emit CacheRoot exactly once.");
        }
        state.Result.Project.CacheRoot = std::move(validated).Value();
        state.CacheRootSet = true;
        return 1;
    } catch (...) {
        return State(context).Reject(
            error,
            "project.plan_allocation_failed",
            "Host could not copy the project CacheRoot.");
    }
}

std::uint32_t AddInputDependency(
    void* context,
    project_abi::StringView rawPath,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto path = std::filesystem::path(Copy(rawPath));
        auto validated = ValidateArtifactOutput(state, path);
        if (!validated) {
            return state.Reject(
                error,
                "project.plan_input_dependency_invalid",
                validated.GetError().Message());
        }
        path = std::move(validated).Value();
        auto& dependencies = state.Result.Project.InputDependencies;
        if (std::find(dependencies.begin(), dependencies.end(), path) !=
            dependencies.end()) {
            return state.Reject(
                error,
                "project.plan_input_dependency_duplicate",
                "ProjectManager emitted a duplicate input dependency.");
        }
        dependencies.push_back(std::move(path));
        return 1;
    } catch (...) {
        return State(context).Reject(
            error,
            "project.plan_allocation_failed",
            "Host could not copy a project input dependency.");
    }
}

std::uint32_t SetRoots(
    void* context,
    project_abi::StringView assets,
    project_abi::StringView engine,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto assetPath = std::filesystem::path(Copy(assets));
        const auto enginePath = std::filesystem::path(Copy(engine));
        auto validatedAsset = ValidateExistingOutput(state, assetPath);
        auto validatedEngine = ValidateCreatableOutput(state, enginePath);
        if (state.RootsSet || !validatedAsset || !validatedEngine) {
            const auto message = !validatedAsset
                ? validatedAsset.GetError().Message()
                : !validatedEngine
                    ? validatedEngine.GetError().Message()
                    : "ProjectManager must emit resource roots exactly once.";
            return state.Reject(
                error, "project.plan_resource_roots_invalid", message);
        }
        state.Resources.AssetRoot = std::move(validatedAsset).Value();
        state.Resources.CacheRoot = std::move(validatedEngine).Value();
        state.RootsSet = true;
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy the resource roots.");
    }
}

std::uint32_t SetResourceUpdatePolicy(
    void* context,
    const project_abi::ProjectResourceUpdateView* view,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        if (state.UpdatePolicySet || view == nullptr ||
            view->StructSize < sizeof(*view) || view->PollMilliseconds == 0 ||
            view->MaxPendingBytes == 0 ||
            view->MaxPendingBytesPerSource == 0 ||
            view->MaxPendingBytesPerSource > view->MaxPendingBytes ||
            view->MaxConcurrentPrepares == 0 || view->Watch > 1 ||
            view->DirtyPolicy !=
                project_abi::ProjectResourceDirtyPolicy::Reject) {
            return state.Reject(
                error,
                "project.plan_resource_update_invalid",
                "ProjectManager emitted an invalid resource update policy.");
        }
        state.Resources.Updates = ResourceUpdateConfig{
            view->Watch != 0,
            view->PollMilliseconds,
            static_cast<std::size_t>(view->MaxPendingBytes),
            static_cast<std::size_t>(view->MaxPendingBytesPerSource),
            view->MaxConcurrentPrepares,
            ResourceDirtyPolicy::Reject,
        };
        state.UpdatePolicySet = true;
        return 1;
    } catch (...) {
        return State(context).Reject(
            error,
            "project.plan_allocation_failed",
            "Host could not copy the resource update policy.");
    }
}

std::uint32_t AddCatalog(
    void* context,
    project_abi::StringView id,
    project_abi::StringView build,
    project_abi::StringView library,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto catalogId = Copy(id);
        auto buildId = Copy(build);
        auto path = std::filesystem::path(Copy(library));
        auto validated = ValidateArtifactOutput(state, path);
        if (catalogId.empty() || buildId.empty() || !validated ||
            !state.Catalogs.insert(catalogId).second) {
            return state.Reject(
                error, "project.plan_catalog_invalid",
                !validated
                    ? validated.GetError().Message()
                    : "A Data Catalog requires unique non-empty identity.");
        }
        state.Resources.DataCatalogs.push_back(
            ResourceDataCatalogManifest{
                std::move(catalogId), std::move(buildId),
                std::move(validated).Value()});
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy a Data Catalog entry.");
    }
}

std::uint32_t AddImporter(
    void* context,
    project_abi::StringView id,
    project_abi::StringView build,
    project_abi::StringView version,
    project_abi::StringView library,
    const project_abi::StringView* extensions,
    std::uint32_t extensionCount,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto moduleId = Copy(id);
        auto buildId = Copy(build);
        auto copiedVersion = Copy(version);
        auto path = std::filesystem::path(Copy(library));
        auto validated = ValidateArtifactOutput(state, path);
        if (moduleId.empty() || buildId.empty() || copiedVersion.empty() ||
            !validated || extensions == nullptr || extensionCount == 0 ||
            !state.Importers.insert(moduleId).second) {
            return state.Reject(
                error, "project.plan_importer_invalid",
                !validated
                    ? validated.GetError().Message()
                    : "An Importer requires unique identity, version and extensions.");
        }
        std::vector<std::string> copiedExtensions;
        std::unordered_set<std::string> unique;
        copiedExtensions.reserve(extensionCount);
        for (std::uint32_t index = 0; index < extensionCount; ++index) {
            auto extension = Copy(extensions[index]);
            if (extension.empty() || extension.front() != '.' ||
                !unique.insert(extension).second) {
                return state.Reject(error, "project.plan_importer_extension_invalid", "Importer extensions must be unique and begin with '.'.");
            }
            copiedExtensions.push_back(std::move(extension));
        }
        state.Resources.Importers.push_back(ResourceImporterManifest{
            std::move(moduleId), std::move(buildId), std::move(copiedVersion),
            std::move(validated).Value(), std::move(copiedExtensions)});
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy an Importer entry.");
    }
}

std::uint32_t AddRepresentation(
    void* context,
    const project_abi::ProjectResourceRepresentationView* view,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        if (!view || view->StructSize != sizeof(*view) || view->Reserved ||
            !view->StableType || !view->Representation || !view->Recipe ||
            (!view->CatalogId.Data && view->CatalogId.Size) ||
            (!view->ProviderModuleId.Data && view->ProviderModuleId.Size)) {
            return state.Reject(error, "project.plan_representation_invalid",
                                "ProjectManager emitted an invalid representation selection.");
        }
        ResourceRepresentationSelection selection{
            view->StableType, view->Representation, view->Recipe,
            Copy(view->CatalogId), Copy(view->ProviderModuleId), view->CodecId};
        if (selection.CatalogId.empty() ||
            selection.ProviderModuleId.empty() != (selection.CodecId == 0) ||
            !state.RepresentationTypes.insert(selection.StableType).second) {
            return state.Reject(error, "project.plan_representation_invalid",
                                "Representation identities must be unique with a catalog and explicit provider/codec pair.");
        }
        state.Resources.Representations.push_back(std::move(selection));
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed",
                                     "Host could not copy a representation selection.");
    }
}

std::uint32_t AddModule(
    void* context,
    project_abi::StringView manifest,
    std::uint32_t watch,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto path = std::filesystem::path(Copy(manifest));
        auto validated = ValidateArtifactOutput(state, path, watch == 0);
        const auto key = validated ? validated.Value().string() : std::string{};
        if (!validated || key.empty() || watch > 1 ||
            !state.ModuleManifests.insert(key).second) {
            return state.Reject(
                error, "project.plan_module_invalid",
                !validated
                    ? validated.GetError().Message()
                    : "A runtime module requires a unique manifest and boolean watch value.");
        }
        const auto pathInRelease = validated.Value().lexically_relative(state.SharedModuleRoot);
        const bool shared = state.SharedReleaseLease && !pathInRelease.empty() &&
            *pathInRelease.begin() != "..";
        if (shared && watch != 0) return state.Reject(error, "project.shared_module_watch_invalid",
            "A shared module version is fixed until the project reopens.");
        state.Result.Assembly.Modules.push_back(
            RuntimeModulePlan{std::move(validated).Value(), watch != 0,
                shared ? state.SharedReleaseLease : nullptr});
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy a runtime module entry.");
    }
}

std::uint32_t AddStaticInstall(
    void* context,
    project_abi::StringView module,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto id = Copy(module);
        if (id.empty() || !state.StaticInstalls.insert(id).second) {
            return state.Reject(error, "project.plan_static_install_invalid", "A Static installation must be a unique non-empty module id.");
        }
        state.Result.Assembly.StaticInstall.push_back(std::move(id));
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy a Static installation.");
    }
}

std::uint32_t AddWorld(
    void* context,
    project_abi::StringView key,
    project_abi::StringView name,
    project_abi::ProjectValidationMode validation,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        auto copiedKey = Copy(key);
        auto copiedName = Copy(name);
        if (copiedKey.empty() || copiedName.empty() ||
            static_cast<std::uint8_t>(validation) >
                static_cast<std::uint8_t>(project_abi::ProjectValidationMode::Safe) ||
            state.Worlds.contains(copiedKey)) {
            return state.Reject(error, "project.plan_world_invalid", "A World requires unique key, name and valid validation mode.");
        }
        const auto index = state.Result.Assembly.Worlds.size();
        state.Worlds.emplace(copiedKey, index);
        state.Result.Assembly.Worlds.push_back(RuntimeWorldPlan{
            std::move(copiedKey), std::move(copiedName),
            static_cast<ValidationMode>(validation), {}, {}, false, {}});
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy a World entry.");
    }
}

std::uint32_t SetWorldStartActive(
    void* context,
    project_abi::StringView world,
    std::uint8_t active,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto found = state.Worlds.find(Copy(world));
        if (found == state.Worlds.end() || active > 1) {
            return state.Reject(error, "project.plan_world_activation_invalid",
                                "World startup activation requires a declared key and boolean value.");
        }
        state.Result.Assembly.Worlds[found->second].StartActive = active != 0;
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed",
                                     "Host could not record World startup activation.");
    }
}

std::uint32_t AddWorldInstall(
    void* context,
    project_abi::StringView world,
    project_abi::StringView module,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto key = Copy(world);
        auto moduleId = Copy(module);
        const auto found = state.Worlds.find(key);
        if (found == state.Worlds.end() || moduleId.empty()) {
            return state.Reject(error, "project.plan_world_install_invalid", "A World installation must reference a declared World and non-empty module id.");
        }
        auto& installed = state.Result.Assembly.Worlds[found->second].Install;
        if (std::find(installed.begin(), installed.end(), moduleId) != installed.end()) {
            return state.Reject(error, "project.plan_world_install_duplicate", "A World repeats a module installation.");
        }
        installed.push_back(std::move(moduleId));
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed", "Host could not copy a World installation.");
    }
}

std::uint32_t AddWorldOptionalCommand(
    void* context,
    project_abi::StringView world,
    project_abi::StringView command,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto found = state.Worlds.find(Copy(world));
        auto key = Copy(command);
        if (found == state.Worlds.end() || key.empty()) {
            return state.Reject(error, "project.plan_optional_command_invalid",
                "An optional Command selection requires a declared World and stable key.");
        }
        auto& selected = state.Result.Assembly.Worlds[found->second].SelectedOptionalCommands;
        if (std::find(selected.begin(), selected.end(), key) != selected.end()) {
            return state.Reject(error, "project.plan_optional_command_duplicate",
                "A World repeats an optional Command selection.");
        }
        selected.push_back(std::move(key));
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed",
            "Host could not copy a World optional Command selection.");
    }
}

std::uint32_t AddWorldCommandPortDependency(
    void* context,
    project_abi::StringView world,
    project_abi::StringView firstModule,
    project_abi::StringView firstPort,
    project_abi::StringView secondModule,
    project_abi::StringView secondPort,
    project_abi::StringView activationModule,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = State(context);
        const auto found = state.Worlds.find(Copy(world));
        RuntimeCommandPortDependencyPlan relation{
            Copy(firstModule), Copy(firstPort), Copy(secondModule),
            Copy(secondPort), Copy(activationModule)};
        if (found == state.Worlds.end() || relation.FirstModule.empty() ||
            relation.FirstPort.empty() || relation.SecondModule.empty() ||
            relation.SecondPort.empty() ||
            (relation.ActivationModule != relation.FirstModule &&
             relation.ActivationModule != relation.SecondModule) ||
            (relation.FirstModule == relation.SecondModule &&
             relation.FirstPort == relation.SecondPort)) {
            return state.Reject(error, "project.plan_command_port_dependency_invalid",
                                "A World Command Port dependency requires distinct endpoints and an activation endpoint.");
        }
        auto& dependencies = state.Result.Assembly.Worlds[found->second].CommandPortDependencies;
        if (std::find(dependencies.begin(), dependencies.end(), relation) != dependencies.end()) {
            return state.Reject(error, "project.plan_command_port_dependency_duplicate",
                                "A World repeats a Command Port dependency.");
        }
        dependencies.push_back(std::move(relation));
        return 1;
    } catch (...) {
        return State(context).Reject(error, "project.plan_allocation_failed",
                                     "Host could not copy a World Command Port dependency.");
    }
}

Error PlanFailure(const Error& sinkError, const abi::ModuleError& moduleError,
                  std::string_view fallbackCode = {}, std::string_view fallbackMessage = {}) noexcept {
    const auto external = Error::FromBuffers(moduleError.Code, moduleError.Message, fallbackCode, fallbackMessage);
    if (sinkError.Code().empty()) return external;
    if (!sinkError.Message().empty()) return sinkError;
    return Error(sinkError.Code(), external.Message());
}

Result<void> LoadSharedAssetFolders(SinkState& state) {
    if (state.SharedModuleRoot.empty()) return Result<void>::Success();
    json::Json::Object manifest;
    std::string message, code;
    const auto projectManifest = state.ApprovedRoot / ".tye/project.json";
    if (!json::LoadObject(projectManifest, manifest, message, code))
        return Result<void>::Failure("project.shared_assets_invalid", message);
    const auto* configured = json::Find(manifest, "sharedAssets");
    if (!configured) return Result<void>::Success();
    const auto* entries = configured->AsArray();
    if (!entries || entries->size() > 256)
        return Result<void>::Failure("project.shared_assets_invalid", "sharedAssets requires a bounded list of Hub folder names.");
    for (const auto& entry : *entries) {
        const auto* name = entry.AsString();
        if (!name || name->empty() || name->front() == '.' ||
            !project::ValidateLogicalPath(*name) || std::filesystem::path(*name).has_parent_path())
            return Result<void>::Failure("project.shared_asset_folder_invalid", "A shared asset reference must name one Hub folder.");
        const auto requested = state.SharedModuleRoot / "Assets" / *name;
        const auto approved = project::ValidateExistingPathWithinRoot(state.SharedModuleRoot, requested);
        std::error_code error;
        if (!approved || approved.Value() != requested ||
            !std::filesystem::is_directory(approved.Value(), error) ||
            std::filesystem::symlink_status(requested / "asset.json", error).type() != std::filesystem::file_type::regular)
            return Result<void>::Failure("project.shared_asset_folder_unavailable", "Reconnect the published asset folder in Hub.");
        json::Json::Object folderManifest;
        if (!json::LoadObject(requested / "asset.json", folderManifest, message, code) ||
            !json::Schema(folderManifest, 1) || !json::Only(folderManifest, {"schemaVersion", "sources"}))
            return Result<void>::Failure("project.shared_asset_folder_invalid", "The Hub asset folder manifest is invalid.");
        const auto* files = json::Find(folderManifest, "sources");
        const auto* sources = files ? files->AsArray() : nullptr;
        if (!sources || sources->empty() || sources->size() > 32768)
            return Result<void>::Failure("project.shared_asset_folder_invalid", "The Hub folder must list its prepared assets.");
        for (const auto& value : *sources) {
            const auto* source = value.AsString();
            if (!source || !project::ValidateLogicalPath(*source))
                return Result<void>::Failure("project.shared_asset_path_invalid", "The Hub folder references an invalid source path.");
            for (const auto& relative : {*source, *source + ".tyeasset"}) {
                const auto file = project::ResolveExistingPathWithinRoot(requested, relative);
                if (!file || file.Value() != requested / relative ||
                    !std::filesystem::is_regular_file(file.Value(), error) || error)
                    return Result<void>::Failure("project.shared_asset_folder_unprepared", "The Hub folder needs both the source and its prepared package.");
            }
        }
        if (!state.Resources.SharedAssetFolders.emplace(*name, approved.Value()).second)
            return Result<void>::Failure("project.shared_asset_folder_duplicate", "A Hub folder is referenced twice.");
    }
    return Result<void>::Success();
}

Result<ProjectOpenResult> CompletePlan(
    SinkState state,
    const std::filesystem::path& projectRoot,
    const abi::ModuleError& moduleError,
    std::string_view fallbackCode,
    std::string_view fallbackMessage) {
    if (!state.Failure.Code().empty() || !state.IdentitySet ||
        !state.CacheRootSet || !state.RootsSet || !state.UpdatePolicySet) {
        return Result<ProjectOpenResult>::Failure(PlanFailure(state.Failure, moduleError, fallbackCode, fallbackMessage));
    }
    for (const auto& selection : state.Resources.Representations) {
        if (!state.Catalogs.contains(selection.CatalogId)) {
            return Result<ProjectOpenResult>::Failure(
                "project.plan_representation_catalog_unknown",
                "A representation must reference a catalog in this project plan.");
        }
    }
    state.Result.Project.ProjectRoot = projectRoot.lexically_normal();
    state.Result.Assembly.Storage = RuntimeStoragePlan{
        state.Result.Project.CacheRoot,
        state.Result.Project.CacheRoot / "Resources",
        state.Result.Project.CacheRoot / "ModuleShadow",
        state.Result.Project.CacheRoot / "RuntimeState",
    };
    auto sharedAssets = LoadSharedAssetFolders(state);
    if (!sharedAssets) return Result<ProjectOpenResult>::Failure(sharedAssets.GetError());
    state.Resources.CacheRoot =
        state.Result.Assembly.Storage.ResourceCacheRoot;
    state.Result.Assembly.Resources = std::move(state.Resources);
    return Result<ProjectOpenResult>::Success(std::move(state.Result));
}

project_abi::ProjectPlanSink MakeSink(SinkState& state) noexcept {
    return project_abi::ProjectPlanSink{
        sizeof(project_abi::ProjectPlanSink),
        0,
        &state,
        &SetIdentity,
        &SetCacheRoot,
        &AddInputDependency,
        &SetRoots,
        &SetResourceUpdatePolicy,
        &AddCatalog,
        &AddImporter,
        &AddModule,
        &AddStaticInstall,
        &AddWorld,
        &AddWorldInstall,
        &AddRepresentation,
        &AddWorldCommandPortDependency,
        &SetWorldStartActive,
        &AddWorldOptionalCommand,
    };
}

bool ApiReady(const project_abi::ProjectManagerApi& api) noexcept {
    return api.StructSize >= sizeof(project_abi::ProjectManagerApi) &&
           api.Context != nullptr && api.OpenProject != nullptr &&
           api.PrepareRefresh != nullptr && api.CommitRefresh != nullptr &&
           api.CancelRefresh != nullptr &&
           api.CloseProject != nullptr;
}

bool BuildApiReady(const project_abi::ProjectBuildApi& api) noexcept {
    return api.StructSize >= sizeof(api) && api.Context != nullptr &&
           api.PrepareBuild != nullptr && api.MarkBuildRunning != nullptr &&
           api.QueryBuild != nullptr && api.CancelBuild != nullptr &&
           api.ReportBuildResult != nullptr && api.ReleaseBuild != nullptr;
}

bool SettingsApiReady(const project_abi::ProjectSettingsApi& api) noexcept {
    return api.StructSize >= sizeof(api) && api.Context != nullptr &&
           api.Read != nullptr && api.SetRetainHistory != nullptr && api.Write != nullptr;
}

bool WorkspaceApiReady(const project_abi::ProjectWorkspaceApi& api) noexcept {
    return api.StructSize >= sizeof(api) && api.Context != nullptr &&
           api.ListDirectory != nullptr && api.CreateMarkerDeclaration != nullptr &&
           api.ResolveWorldFile != nullptr;
}

bool ProfileEditApiReady(const project_abi::ProjectProfileEditApi& api) noexcept {
    return api.StructSize >= sizeof(api) && api.Context != nullptr &&
           api.Prepare != nullptr && api.Commit != nullptr &&
           api.Cancel != nullptr && api.Begin != nullptr &&
           api.Apply != nullptr && api.ReadSelections != nullptr && api.RequiresDiscovery != nullptr;
}

struct ProfileSelectionSinkState final {
    std::vector<ProjectProfileEditCandidate::Selection> Selections;
    Error Failure;
};

std::uint32_t AddProfileSelection(
    void* context, const project_abi::ProjectProfileSelectionView* entry,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<ProfileSelectionSinkState*>(context);
        if (entry == nullptr || entry->StructSize < sizeof(*entry) ||
            entry->Reserved0 != 0 || entry->Reserved1 != 0 ||
            entry->Kind > project_abi::ProjectProfileSelectionKind::WorldOptionalCommand ||
            (entry->WorldKey.Data == nullptr && entry->WorldKey.Size != 0) ||
            entry->Value.Data == nullptr || entry->Value.Size == 0 ||
            state.Selections.size() == 8192) {
            state.Failure = {"project.edit_selection_invalid",
                "ProjectManager returned an invalid explicit selection."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        const auto world = Copy(entry->WorldKey);
        const bool worldSelection =
            entry->Kind == project_abi::ProjectProfileSelectionKind::WorldModule ||
            entry->Kind == project_abi::ProjectProfileSelectionKind::PluginWorld ||
            entry->Kind == project_abi::ProjectProfileSelectionKind::WorldOptionalCommand;
        if (worldSelection == world.empty()) {
            state.Failure = {"project.edit_selection_invalid",
                "ProjectManager returned a selection with the wrong World scope."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        state.Selections.push_back({entry->Kind, world, Copy(entry->Value)});
        return 1;
    } catch (...) {
        SetError(error, "project.edit_selection_invalid",
            "ProjectManager selection metadata could not be copied.");
        return 0;
    }
}

Result<std::vector<ProjectProfileEditCandidate::Selection>> ReadSelections(
    const project_abi::ProjectProfileEditApi& api,
    project_abi::ProjectProfileEditHandle handle) {
    ProfileSelectionSinkState state;
    project_abi::ProjectProfileSelectionSink sink{
        sizeof(project_abi::ProjectProfileSelectionSink), 0,
        &state, &AddProfileSelection};
    abi::ModuleError moduleError{};
    if (api.ReadSelections(api.Context, handle, &sink, &moduleError) == 0 ||
        !state.Failure.Code().empty()) {
        return Result<std::vector<ProjectProfileEditCandidate::Selection>>::Failure(PlanFailure(
            state.Failure, moduleError, "project.edit_selection_failed", "Could not read explicit profile selections."));
    }
    return Result<std::vector<ProjectProfileEditCandidate::Selection>>::Success(
        std::move(state.Selections));
}

bool PluginInstallApiReady(const package::abi::PackageManagerApi& api) noexcept {
    return api.StructSize >= sizeof(api) && api.Context != nullptr &&
           api.Reserved == 0 && api.InstallLocal != nullptr && api.ListInstalled != nullptr;
}


struct PluginSinkState final {
    std::vector<ProjectPluginDescription> Plugins;
    Error Failure;
};

std::uint32_t AddInstalledPlugin(
    void* context, const project_abi::ProjectPluginInfoView* info,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<PluginSinkState*>(context);
        if (info == nullptr || info->StructSize < sizeof(*info) ||
            info->Reserved != 0 || info->Id.Data == nullptr ||
            info->Version.Data == nullptr || info->Manifest.Data == nullptr ||
            state.Plugins.size() == 8192) {
            state.Failure = {"project.plugin_info_invalid",
                "ProjectManager returned an invalid plugin entry."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        const auto id = Copy(info->Id);
        const auto version = Copy(info->Version);
        const auto manifest = Copy(info->Manifest);
        if (id.empty() || version.empty() ||
            !project::ValidateLogicalPath(manifest)) {
            state.Failure = {"project.plugin_info_invalid",
                "ProjectManager returned a plugin with invalid identity or manifest path."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        state.Plugins.push_back({id, version, manifest});
        return 1;
    } catch (...) {
        SetError(error, "project.plugin_info_invalid",
            "ProjectManager plugin metadata could not be copied.");
        return 0;
    }
}

struct DirectorySinkState final {
    std::string Directory;
    std::vector<ProjectDirectoryEntry> Entries;
    Error Failure;
};

std::uint32_t AddDirectoryEntry(
    void* context, const project_abi::ProjectDirectoryEntryView* entry,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<DirectorySinkState*>(context);
        if (!entry || entry->StructSize < sizeof(*entry) ||
            !entry->Path.Data || !entry->Name.Data ||
            entry->Kind > project_abi::ProjectEntryKind::Other) {
            state.Failure = {"project.directory_entry_invalid",
                "ProjectManager returned an invalid directory entry."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        const auto path = Copy(entry->Path);
        const auto name = Copy(entry->Name);
        const auto validPath = project::ValidateLogicalPath(path);
        const auto validName = project::ValidateLogicalPath(name);
        if (!validPath || !validName ||
            std::filesystem::path(name).filename().generic_string() != name ||
            std::filesystem::path(path).parent_path().generic_string() !=
                state.Directory ||
            std::filesystem::path(path).filename().generic_string() != name ||
            state.Entries.size() == 8192) {
            state.Failure = {"project.directory_entry_invalid",
                "ProjectManager returned an entry outside the requested directory."};
            SetError(error, state.Failure.Code(), state.Failure.Message());
            return 0;
        }
        state.Entries.push_back({path, name, entry->Kind});
        return 1;
    } catch (...) {
        SetError(error, "project.directory_allocation_failed",
            "Host could not copy the directory entry.");
        return 0;
    }
}

struct BuildSinkState final {
    std::filesystem::path Root;
    ProjectBuildPlan Plan;
    Error Failure;

    std::uint32_t Reject(
        abi::ModuleError* output,
        std::string_view code, std::string_view message) {
        if (Failure.Code().empty()) Failure = Error{code, message};
        SetError(output, code, message);
        return 0;
    }
};

std::uint32_t SetBuildDirectory(
    void* context, project_abi::StringView raw,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<BuildSinkState*>(context);
        auto path = project::ValidateCreatablePathWithinRoot(
            state.Root, Copy(raw));
        if (!path || !state.Plan.CandidateDirectory.empty()) {
            return state.Reject(error, "project.build_plan_invalid",
                "Candidate directory must be a unique creatable path within the project.");
        }
        state.Plan.CandidateDirectory = std::move(path).Value();
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SetBuildArtifact(
    void* context, project_abi::StringView raw,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<BuildSinkState*>(context);
        auto path = project::ValidateCreatablePathWithinRoot(
            state.Root, Copy(raw));
        if (!path || state.Plan.CandidateDirectory.empty() ||
            path.Value().parent_path() != state.Plan.CandidateDirectory ||
            !state.Plan.OutputArtifact.empty()) {
            return state.Reject(error, "project.build_plan_invalid",
                "Output artifact must be a unique file in the candidate directory.");
        }
        state.Plan.OutputArtifact = std::move(path).Value();
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t AddBuildSource(
    void* context, project_abi::StringView raw,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<BuildSinkState*>(context);
        auto path = project::ValidateExistingPathWithinRoot(
            state.Root, Copy(raw));
        if (!path || !std::filesystem::is_regular_file(path.Value()) ||
            state.Plan.Sources.size() >= 256 ||
            std::find(state.Plan.Sources.begin(), state.Plan.Sources.end(),
                path.Value()) != state.Plan.Sources.end()) {
            return state.Reject(error, "project.build_plan_invalid",
                "Build sources must be distinct regular files within the project.");
        }
        state.Plan.Sources.push_back(std::move(path).Value());
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t AddBuildIncludeRoot(
    void* context, project_abi::StringView raw,
    abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<BuildSinkState*>(context);
        auto path = project::ValidateExistingPathWithinRoot(
            state.Root, Copy(raw));
        if (!path || !std::filesystem::is_directory(path.Value()) ||
            state.Plan.IncludeRoots.size() >= 256 ||
            std::find(state.Plan.IncludeRoots.begin(),
                state.Plan.IncludeRoots.end(), path.Value()) !=
                state.Plan.IncludeRoots.end()) {
            return state.Reject(error, "project.build_plan_invalid",
                "Build include roots must be distinct directories within the project.");
        }
        state.Plan.IncludeRoots.push_back(std::move(path).Value());
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SetBuildCmake(void* context,
    const project_abi::ProjectCmakeBuild* input, abi::ModuleError* error) noexcept {
    try {
        auto& state = *static_cast<BuildSinkState*>(context);
        if (!input || input->StructSize < sizeof(*input) ||
            !state.Plan.CmakeDirectory.empty()) return 0;
        auto directory = project::ValidateExistingPathWithinRoot(state.Root, Copy(input->Directory));
        const std::filesystem::path artifactPath = Copy(input->Artifact);
        const bool artifactExists = std::filesystem::exists(artifactPath);
        auto artifact = artifactExists
            ? project::ValidateExistingPathWithinRoot(state.Root, artifactPath)
            : project::ValidateCreatablePathWithinRoot(state.Root, artifactPath);
        const auto target = Copy(input->Target);
        if (!directory || !artifact || std::filesystem::is_symlink(artifactPath) ||
            (artifactExists && !std::filesystem::is_regular_file(artifactPath)) ||
            target.empty() || target.size() > 128 ||
            !std::all_of(target.begin(), target.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '_' || c == '.' || c == '-';
            }) || target.front() == '-' || !std::filesystem::is_directory(directory.Value()) ||
            artifact.Value().parent_path() != directory.Value() / "bin")
            return state.Reject(error, "project.build_plan_invalid", "Invalid project CMake target.");
        state.Plan.CmakeDirectory = std::move(directory).Value();
        state.Plan.CmakeArtifact = std::move(artifact).Value();
        state.Plan.CmakeTarget = target;
        return 1;
    } catch (...) { return 0; }
}

struct BuildStatusSinkState final {
    ProjectBuildSnapshot Snapshot;
};

std::uint32_t SetBuildActiveArtifact(
    void* context, project_abi::StringView raw,
    abi::ModuleError*) noexcept {
    try {
        static_cast<BuildStatusSinkState*>(context)->Snapshot.ActiveArtifact = Copy(raw);
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SetBuildDiagnosticCode(
    void* context, project_abi::StringView raw,
    abi::ModuleError*) noexcept {
    try {
        static_cast<BuildStatusSinkState*>(context)->Snapshot.DiagnosticCode = Copy(raw);
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SetBuildDiagnostic(
    void* context, project_abi::StringView raw,
    abi::ModuleError*) noexcept {
    try {
        static_cast<BuildStatusSinkState*>(context)->Snapshot.DiagnosticMessage = Copy(raw);
        return 1;
    } catch (...) {
        return 0;
    }
}

}  // namespace

Result<std::vector<ProjectModuleDescription>> DescribeProjectModules(
    const ProjectOpenResult& plan) {
    try {
        std::vector<ProjectModuleDescription> modules;
        modules.reserve(plan.Assembly.Modules.size());
        std::unordered_set<std::string> ids;
        for (const auto& configured : plan.Assembly.Modules) {
            auto parsed = LoadModuleManifest(configured.Manifest);
            if (!parsed) {
                return Result<std::vector<ProjectModuleDescription>>::Failure(parsed.GetError());
            }
            const auto& manifest = parsed.Value();
            if (!ids.insert(manifest.Id).second) {
                return Result<std::vector<ProjectModuleDescription>>::Failure(
                    "project.module_id_duplicate",
                    "The project contains multiple manifests for the same module id.");
            }
            ProjectModuleDescription entry;
            entry.Id = manifest.Id;
            entry.Name = manifest.Name;
            entry.Version = manifest.Version;
            entry.Kind = manifest.Kind;
            entry.Manifest = configured.Manifest;
            entry.Watch = configured.Watch;
            entry.StaticInstalled = std::find(
                plan.Assembly.StaticInstall.begin(),
                plan.Assembly.StaticInstall.end(), manifest.Id) !=
                plan.Assembly.StaticInstall.end();
            entry.Dependencies.reserve(manifest.Dependencies.size());
            for (const auto& dependency : manifest.Dependencies)
                entry.Dependencies.push_back(dependency.Id);
            for (const auto& world : plan.Assembly.Worlds) {
                if (std::find(world.Install.begin(), world.Install.end(),
                              manifest.Id) != world.Install.end())
                    entry.InstalledWorlds.push_back(world.Key);
            }
            modules.push_back(std::move(entry));
        }
        for (const auto& entry : modules) {
            for (const auto& dependency : entry.Dependencies) {
                if (!ids.contains(dependency)) {
                    return Result<std::vector<ProjectModuleDescription>>::Failure(
                        "project.module_dependency_missing",
                        "A project module depends on an unlisted module: " +
                            entry.Id + " -> " + dependency);
                }
            }
        }
        return Result<std::vector<ProjectModuleDescription>>::Success(
            std::move(modules));
    } catch (const std::exception& exception) {
        return Result<std::vector<ProjectModuleDescription>>::Failure(
            "project.module_catalog_failed", exception.what());
    }
}

ProjectSession::~ProjectSession() {
    ForceClose();
}

ProjectSession::ProjectSession(ProjectSession&& other) noexcept {
    MoveFrom(std::move(other));
}

ProjectSession& ProjectSession::operator=(ProjectSession&& other) noexcept {
    if (this == &other) return *this;
    ForceClose();
    MoveFrom(std::move(other));
    return *this;
}

void ProjectSession::MoveFrom(ProjectSession&& other) noexcept {
    _modules = std::exchange(other._modules, nullptr);
    _sharedModuleRoot = std::move(other._sharedModuleRoot);
    _sharedReleaseLease = std::move(other._sharedReleaseLease);
    _module = std::exchange(other._module, {});
    _api = std::exchange(other._api, {});
    _buildApi = std::exchange(other._buildApi, {});
    _settingsApi = std::exchange(other._settingsApi, {});
    _workspaceApi = std::exchange(other._workspaceApi, {});
    _editApi = std::exchange(other._editApi, {});
    _packageApi = std::exchange(other._packageApi, {});
    _packageLifecycle = std::exchange(other._packageLifecycle, {});
    _session = std::exchange(other._session, {});
    _pendingEdit = std::exchange(other._pendingEdit, {});
    _pendingEditPlan = std::move(other._pendingEditPlan);
    _launchProfile = std::move(other._launchProfile);
    _preparedBuildCleanup = std::exchange(other._preparedBuildCleanup,
                                          std::nullopt);
    _current = std::move(other._current);
    _pendingPlan = std::move(other._pendingPlan);
    _pendingCandidate = std::exchange(other._pendingCandidate, {});
    _pendingObservedGeneration =
        std::exchange(other._pendingObservedGeneration, 0);
    _pendingCandidateFingerprint =
        std::exchange(other._pendingCandidateFingerprint, 0);
    _manifest = std::move(other._manifest);
    _library = std::move(other._library);
    _bootstrapConfiguration = std::move(other._bootstrapConfiguration);
    _manifestStamp = std::move(other._manifestStamp);
    _libraryStamp = std::move(other._libraryStamp);
    _bootstrapConfigurationStamp =
        std::move(other._bootstrapConfigurationStamp);
    _pollInterval = other._pollInterval;
    _nextPoll = other._nextPoll;
}

ProjectSession::FileStamp ProjectSession::CaptureStamp(
    const std::filesystem::path& path) noexcept {
    FileStamp result;
    std::error_code existsError;
    result.Exists = std::filesystem::exists(path, existsError) && !existsError;
    if (!result.Exists) return result;
    std::error_code sizeError;
    result.Size = std::filesystem::file_size(path, sizeError);
    if (sizeError) result.Size = 0;
    std::error_code modifiedError;
    result.Modified = std::filesystem::last_write_time(path, modifiedError);
    if (modifiedError) result.Modified = {};
    return result;
}

Result<void> ProjectSession::Open(
    ProjectSessionOpenRequest request,
    ModuleManager& modules) {
    if (_modules != nullptr) {
        return Result<void>::Failure(
            "project.session_already_owned",
            "Close the existing project session and module before opening another.");
    }
    if (request.Manifest.empty() || request.ProjectRoot.empty() ||
        request.PollInterval.count() <= 0) {
        return Result<void>::Failure(
            "project.session_request_invalid",
            "A project session requires a manifest, root and positive poll interval.");
    }
    if (!request.ProjectRoot.is_absolute()) {
        return Result<void>::Failure(
            "project.session_root_invalid",
            "A project session requires a host-resolved absolute project root.");
    }
    auto canonicalRoot = project::CanonicalizeApprovedRoot(request.ProjectRoot);
    if (!canonicalRoot) {
        return Result<void>::Failure(
            "project.session_root_invalid",
            canonicalRoot.GetError().Message());
    }
    request.ProjectRoot = std::move(canonicalRoot).Value();
    auto manifest = LoadModuleManifest(request.Manifest);
    if (!manifest) {
        return Result<void>::Failure(manifest.GetError());
    }
    if (!manifest.Value().Dependencies.empty()) {
        return Result<void>::Failure(
            "project.bootstrap_dependencies_unsupported",
            "The bootstrap ProjectManager module cannot require runtime module dependencies.");
    }
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        manifest.Value().Id,
        {},
        {},
        abi::RuntimeModuleInterfaceId,
        abi::RuntimeModuleInterfaceVersion,
        static_cast<std::uint32_t>(sizeof(abi::RuntimeModuleDescriptor)),
        false,
        request.Manifest,
        !request.SharedModuleRoot.empty() &&
            project::ValidateExistingPathWithinRoot(request.SharedModuleRoot, request.Manifest)
            ? request.SharedReleaseLease : nullptr,
    });
    if (!loaded) {
        return Result<void>::Failure(loaded.GetError());
    }
    _modules = &modules;
    _module = loaded.Value();
    const auto fail = [&](std::string_view code, std::string_view message) {
        // Preserve the original Open diagnostic. Close retains this owner's
        // state if the session or physical module retirement is still blocked.
        static_cast<void>(Close());
        return Result<void>::Failure(std::move(code), std::move(message));
    };
    auto provider = modules.AcquireCapability<project_abi::ProjectManagerApi>();
    if (!provider || provider.Value().Owner().Module != loaded.Value() ||
        !ApiReady(*provider.Value().Get())) {
        if (provider) provider.Value() = {};
        return fail(
            "project.manager_capability_missing",
            "The configured ProjectManager does not provide capability v8.");
    }
    _api = std::move(provider).Value();
    auto buildProvider = modules.AcquireCapability<project_abi::ProjectBuildApi>();
    if (buildProvider &&
        (buildProvider.Value().Owner().Module != loaded.Value() ||
         !BuildApiReady(*buildProvider.Value().Get()))) {
        if (buildProvider) buildProvider.Value() = {};
        return fail(
            "project.build_capability_invalid",
            "The configured ProjectManager returned an invalid build capability.");
    }
    if (buildProvider) _buildApi = std::move(buildProvider).Value();
    auto workspaceProvider = modules.AcquireCapability<project_abi::ProjectWorkspaceApi>();
    if (workspaceProvider &&
        (workspaceProvider.Value().Owner().Module != loaded.Value() ||
         !WorkspaceApiReady(*workspaceProvider.Value().Get()))) {
        workspaceProvider.Value() = {};
        return fail(
            "project.workspace_capability_invalid",
            "The configured ProjectManager returned an invalid workspace capability.");
    }
    if (workspaceProvider) _workspaceApi = std::move(workspaceProvider).Value();
    SinkState state;
    state.ApprovedRoot = request.ProjectRoot;
    state.SharedModuleRoot = request.SharedModuleRoot;
    state.SharedReleaseLease = request.SharedReleaseLease;
    auto sink = MakeSink(state);
    const auto root = request.ProjectRoot.string();
    const auto profile = request.LaunchProfile.string();
    const auto shared = request.SharedModuleRoot.string();
    const project_abi::ProjectOpenRequest openRequest{
        sizeof(project_abi::ProjectOpenRequest),
        {root.data(), root.size()},
        {profile.data(), profile.size()},
        {shared.data(), shared.size()},
    };
    abi::ModuleError moduleError{};
    if (_api->OpenProject(
            _api->Context,
            &openRequest,
            &_session,
            &sink,
            &moduleError) == 0 ||
        !_session.IsValid()) {
        const auto failure = PlanFailure(state.Failure, moduleError, "project.session_open_failed",
            "ProjectManager could not open a complete project plan.");
        return fail(failure.Code(), failure.Message());
    }
    _sharedModuleRoot = std::move(request.SharedModuleRoot);
    _sharedReleaseLease = std::move(request.SharedReleaseLease);
    auto completed = CompletePlan(
        std::move(state),
        request.ProjectRoot,
        moduleError,
        "project.session_open_failed",
        "ProjectManager could not open a complete project plan.");
    if (!completed) {
        return fail(
            completed.GetError().Code(), completed.GetError().Message());
    }

    auto editProvider = modules.AcquireCapability<project_abi::ProjectProfileEditApi>();
    if (editProvider &&
        (editProvider.Value().Owner().Module != loaded.Value() ||
         !ProfileEditApiReady(*editProvider.Value().Get()))) {
        editProvider.Value() = {};
        return fail(
            "project.edit_capability_invalid",
            "The configured ProjectManager returned an invalid profile edit capability.");
    }
    if (editProvider) _editApi = std::move(editProvider).Value();

    auto packageProvider = modules.AcquireCapability<package::abi::PackageManagerApi>();
    if (packageProvider &&
        (packageProvider.Value().Owner() != _api.Owner() ||
         !PluginInstallApiReady(*packageProvider.Value().Get()))) {
        packageProvider.Value() = {};
        return fail("project.package_capability_invalid",
            "Package management must be provided by the configured ProjectManager module.");
    }
    if (!packageProvider && packageProvider.GetError().Code() != "module.capability_unavailable") {
        const auto failure = packageProvider.GetError();
        return fail(failure.Code(), failure.Message());
    }
    if (packageProvider) _packageApi = std::move(packageProvider).Value();
    auto lifecycle=modules.AcquireCapability<package::abi::PackageLifecycleApi>();
    if(lifecycle) {
        const auto* api=lifecycle.Value().Get();
        if(lifecycle.Value().Owner()!=_api.Owner() || api->StructSize<sizeof(*api) || api->Reserved || !api->Context || !api->UpdateLocal || !api->Uninstall) {
            lifecycle.Value()={};
            return fail("project.package_capability_invalid","Package lifecycle must come from the configured ProjectManager generation.");
        }
        _packageLifecycle=std::move(lifecycle).Value();
    }else if(lifecycle.GetError().Code()!="module.capability_unavailable")return fail(lifecycle.GetError().Code(),lifecycle.GetError().Message());

    auto settingsProvider = modules.AcquireCapability<project_abi::ProjectSettingsApi>();
    if (settingsProvider &&
        (settingsProvider.Value().Owner().Module != loaded.Value() ||
         !SettingsApiReady(*settingsProvider.Value().Get()))) {
        settingsProvider.Value() = {};
        return fail(
            "project.settings_capability_invalid",
            "The configured ProjectManager returned an invalid settings capability.");
    }
    if (settingsProvider) _settingsApi = std::move(settingsProvider).Value();
    _current = std::move(completed).Value();
    _manifest = request.Manifest.lexically_normal();
    _launchProfile = request.LaunchProfile.lexically_normal();
    _library = modules.GetSourceLibrary(_module);
    _bootstrapConfiguration =
        request.BootstrapConfiguration.lexically_normal();
    _manifestStamp = CaptureStamp(_manifest);
    _libraryStamp = CaptureStamp(_library);
    _bootstrapConfigurationStamp = CaptureStamp(_bootstrapConfiguration);
    _pollInterval = request.PollInterval;
    _nextPoll = std::chrono::steady_clock::now() + _pollInterval;
    return Result<void>::Success();
}

Result<ProjectSessionRefresh> ProjectSession::Refresh() {
    if (!IsOpen()) {
        return Result<ProjectSessionRefresh>::Failure(
            "project.session_closed",
            "The project session is closed.");
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < _nextPoll) {
        return Result<ProjectSessionRefresh>::Success({});
    }
    _nextPoll = now + _pollInterval;

    const auto manifestStamp = CaptureStamp(_manifest);
    const auto libraryStamp = CaptureStamp(_library);
    const auto bootstrapStamp = CaptureStamp(_bootstrapConfiguration);
    if (manifestStamp != _manifestStamp || libraryStamp != _libraryStamp ||
        bootstrapStamp != _bootstrapConfigurationStamp) {
        if (_pendingCandidate.IsValid()) Cancel(_pendingCandidate);
        ProjectSessionRefresh result;
        result.Kind = ProjectSessionRefreshKind::ManagerRestartRequired;
        return Result<ProjectSessionRefresh>::Success(std::move(result));
    }

    SinkState state;
    state.ApprovedRoot = _current.Project.ProjectRoot;
    state.SharedModuleRoot = _sharedModuleRoot;
    state.SharedReleaseLease = _sharedReleaseLease;
    auto sink = MakeSink(state);
    project_abi::ProjectRefreshResult refresh;
    abi::ModuleError moduleError{};
    if (_api->PrepareRefresh(
            _api->Context,
            _session,
            &refresh,
            &sink,
            &moduleError) == 0) {
        _pendingPlan.reset();
        _pendingCandidate = {};
        _pendingObservedGeneration = 0;
        _pendingCandidateFingerprint = 0;
        return Result<ProjectSessionRefresh>::Failure(PlanFailure(state.Failure, moduleError,
            "project.refresh_failed", "ProjectManager could not refresh the project session."));
    }

    if (refresh.StructSize < sizeof(refresh) || refresh.Reserved0 != 0 ||
        refresh.Reserved1 != 0) {
        return Result<ProjectSessionRefresh>::Failure(
            "project.refresh_result_invalid",
            "ProjectManager returned an invalid refresh result record.");
    }
    ProjectSessionRefresh result;
    result.ObservedGeneration = refresh.ObservedGeneration;
    if (refresh.Kind == project_abi::ProjectRefreshKind::Unchanged) {
        return Result<ProjectSessionRefresh>::Success(std::move(result));
    }
    if (refresh.Kind != project_abi::ProjectRefreshKind::CandidateReady ||
        !refresh.Candidate.IsValid() || refresh.ObservedGeneration == 0 ||
        refresh.CandidateFingerprint == 0 || refresh.Reserved0 != 0 ||
        refresh.Reserved1 != 0) {
        return Result<ProjectSessionRefresh>::Failure(
            "project.refresh_result_invalid",
            "ProjectManager returned an invalid refresh result.");
    }
    auto completed = CompletePlan(
        std::move(state),
        _current.Project.ProjectRoot,
        moduleError,
        "project.refresh_plan_incomplete",
        "ProjectManager emitted an incomplete refresh plan.");
    if (!completed) {
        _api->CancelRefresh(_api->Context, _session, refresh.Candidate);
        return Result<ProjectSessionRefresh>::Failure(completed.GetError());
    }
    _pendingCandidate = refresh.Candidate;
    _pendingObservedGeneration = refresh.ObservedGeneration;
    _pendingCandidateFingerprint = refresh.CandidateFingerprint;
    _pendingPlan = std::move(completed).Value();
    result.Kind = ProjectSessionRefreshKind::CandidateReady;
    result.Candidate = refresh.Candidate;
    result.CandidateFingerprint = refresh.CandidateFingerprint;
    result.Plan = *_pendingPlan;
    return Result<ProjectSessionRefresh>::Success(std::move(result));
}

Result<void> ProjectSession::Commit(
    project_abi::ProjectPlanCandidateHandle candidate) {
    if (!IsOpen() || !candidate.IsValid() ||
        candidate.Value != _pendingCandidate.Value ||
        !_pendingPlan.has_value()) {
        return Result<void>::Failure(
            "project.refresh_candidate_invalid",
            "The project refresh candidate is not pending in this session.");
    }
    abi::ModuleError moduleError{};
    project_abi::ProjectCommitResult committed;
    if (_api->CommitRefresh(
            _api->Context, _session, candidate, &committed, &moduleError) == 0) {
        const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
        const auto message =
            ReadText(moduleError.Message, sizeof(moduleError.Message));
        return Result<void>::Failure(
            code.empty() ? "project.refresh_commit_failed" : code,
            message.empty()
                ? "ProjectManager could not commit the refresh candidate."
                : message);
    }
    if (committed.StructSize < sizeof(committed) ||
        committed.Reserved0 != 0 || committed.Reserved1 != 0 ||
        committed.Status > project_abi::ProjectCommitStatus::RetryableFailure) {
        _pendingPlan.reset();
        _pendingCandidate = {};
        _pendingObservedGeneration = 0;
        _pendingCandidateFingerprint = 0;
        return Result<void>::Failure(
            "project.refresh_commit_result_invalid",
            "ProjectManager returned an invalid structured commit result.");
    }
    if (committed.Status == project_abi::ProjectCommitStatus::Stale) {
        _pendingPlan.reset();
        _pendingCandidate = {};
        _pendingObservedGeneration = 0;
        _pendingCandidateFingerprint = 0;
        const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
        const auto message =
            ReadText(moduleError.Message, sizeof(moduleError.Message));
        return Result<void>::Failure(
            code.empty() ? "project.refresh_candidate_stale" : code,
            message.empty()
                ? "The project refresh candidate became stale during commit."
                : message);
    }
    if (committed.Status == project_abi::ProjectCommitStatus::RetryableFailure) {
        const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
        const auto message =
            ReadText(moduleError.Message, sizeof(moduleError.Message));
        return Result<void>::Failure(
            code.empty() ? "project.refresh_commit_retryable" : code,
            message.empty()
                ? "ProjectManager could not commit the candidate; it remains retryable."
                : message);
    }
    if (committed.Status != project_abi::ProjectCommitStatus::Committed ||
        committed.Candidate.Value != candidate.Value ||
        committed.CommittedGeneration != _pendingObservedGeneration ||
        committed.CandidateFingerprint != _pendingCandidateFingerprint) {
        _pendingPlan.reset();
        _pendingCandidate = {};
        _pendingObservedGeneration = 0;
        _pendingCandidateFingerprint = 0;
        return Result<void>::Failure(
            "project.refresh_commit_identity_mismatch",
            "ProjectManager committed a different candidate identity than the Host prepared.");
    }
    _current = std::move(*_pendingPlan);
    _pendingPlan.reset();
    _pendingCandidate = {};
    _pendingObservedGeneration = 0;
    _pendingCandidateFingerprint = 0;
    return Result<void>::Success();
}

void ProjectSession::Cancel(
    project_abi::ProjectPlanCandidateHandle candidate) noexcept {
    if (!IsOpen() || !candidate.IsValid()) return;
    _api->CancelRefresh(_api->Context, _session, candidate);
    if (candidate.Value == _pendingCandidate.Value) {
        _pendingPlan.reset();
        _pendingCandidate = {};
        _pendingObservedGeneration = 0;
        _pendingCandidateFingerprint = 0;
    }
}

Result<ProjectBuildPlan> ProjectSession::PrepareBuild(
    std::string_view description) {
    if (!IsOpen()) {
        return Result<ProjectBuildPlan>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    if (!_buildApi) {
        return Result<ProjectBuildPlan>::Failure(
            "project.build_capability_missing",
            "The selected ProjectManager does not support manual project builds.");
    }
    auto recovered = RecoverPreparedBuild();
    if (!recovered) return Result<ProjectBuildPlan>::Failure(
        "project.build_cleanup_failed", recovered.GetError().Message());
    BuildSinkState state;
    state.Root = _current.Project.ProjectRoot;
    project_abi::ProjectBuildPlanSink sink{
        sizeof(project_abi::ProjectBuildPlanSink), &state,
        &SetBuildDirectory, &SetBuildArtifact,
        &AddBuildSource, &AddBuildIncludeRoot, &SetBuildCmake};
    const project_abi::ProjectBuildRequest request{
        sizeof(project_abi::ProjectBuildRequest),
        {description.data(), description.size()}};
    abi::ModuleError moduleError{};
    project_abi::ProjectBuildHandle handle;
    if (_buildApi->PrepareBuild(_buildApi->Context, _session,
            &request, &handle, &sink, &moduleError) == 0) {
        return Result<ProjectBuildPlan>::Failure(PlanFailure(state.Failure, moduleError,
            "project.build_prepare_failed", "Could not prepare the project build."));
    }
    state.Plan.Handle = handle;
    const auto rejectPrepared = [&](std::string_view code,
                                    std::string_view message) {
        if (handle.IsValid()) {
            _preparedBuildCleanup = handle;
            auto cleanup = RecoverPreparedBuild();
            if (!cleanup) return Result<ProjectBuildPlan>::Failure(
                "project.build_cleanup_failed", cleanup.GetError().Message());
        }
        return Result<ProjectBuildPlan>::Failure(
            std::string(code), std::string(message));
    };
    try {
        const auto candidate = project::ValidateExistingPathWithinRoot(
            state.Root, state.Plan.CandidateDirectory);
        std::error_code directoryError;
        if (!handle.IsValid() || state.Plan.OutputArtifact.empty() ||
            (state.Plan.Sources.empty() && state.Plan.CmakeDirectory.empty()) || !candidate ||
            !std::filesystem::is_directory(candidate.Value(), directoryError) ||
            directoryError ||
            candidate.Value() != state.Plan.CandidateDirectory) {
            return rejectPrepared("project.build_plan_invalid",
                "ProjectManager returned an incomplete or replaced build candidate.");
        }
    } catch (const std::exception& error) {
        return rejectPrepared("project.build_plan_invalid", error.what());
    } catch (...) {
        return rejectPrepared("project.build_plan_invalid",
            "The prepared build could not be validated.");
    }
    return Result<ProjectBuildPlan>::Success(std::move(state.Plan));
}

Result<void> ProjectSession::RecoverPreparedBuild() {
    if (!_preparedBuildCleanup) return Result<void>::Success();
    const auto handle = *_preparedBuildCleanup;
    auto cancelled = CancelBuild(handle);
    if (!cancelled) return cancelled;
    auto released = ReleaseBuild(handle);
    if (!released) return released;
    _preparedBuildCleanup.reset();
    return Result<void>::Success();
}

Result<void> ProjectSession::MarkBuildRunning(
    project_abi::ProjectBuildHandle handle) {
    if (!IsOpen() || !_buildApi) {
        return Result<void>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    abi::ModuleError error{};
    if (_buildApi->MarkBuildRunning(
            _buildApi->Context, handle, &error) != 0) {
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        ReadText(error.Code, sizeof(error.Code)),
        ReadText(error.Message, sizeof(error.Message)));
}

Result<ProjectBuildSnapshot> ProjectSession::QueryBuild(
    project_abi::ProjectBuildHandle handle) {
    return QueryBuildImpl(handle, true);
}

Result<ProjectBuildSnapshot> ProjectSession::QueryBuildWithoutArtifact(
    project_abi::ProjectBuildHandle handle) {
    return QueryBuildImpl(handle, false);
}

Result<ProjectBuildSnapshot> ProjectSession::QueryBuildImpl(
    project_abi::ProjectBuildHandle handle, bool includeArtifact) {
    if (!IsOpen() || !_buildApi) {
        return Result<ProjectBuildSnapshot>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    BuildStatusSinkState state;
    project_abi::ProjectBuildStatusSink sink{
        sizeof(project_abi::ProjectBuildStatusSink), &state,
        &SetBuildActiveArtifact, &SetBuildDiagnosticCode,
        &SetBuildDiagnostic};
    project_abi::ProjectBuildStatus status;
    abi::ModuleError error{};
    if (_buildApi->QueryBuild(_buildApi->Context, handle,
            &status, &sink, &error) == 0) {
        return Result<ProjectBuildSnapshot>::Failure(
            ReadText(error.Code, sizeof(error.Code)),
            ReadText(error.Message, sizeof(error.Message)));
    }
    if (status.StructSize < sizeof(status) || status.Reserved0 != 0 ||
        status.Reserved1 != 0 || status.HasExitCode > 1 ||
        status.Phase > project_abi::ProjectBuildPhase::Cancelled ||
        status.DiagnosticBytes != state.Snapshot.DiagnosticMessage.size()) {
        return Result<ProjectBuildSnapshot>::Failure(
            "project.build_status_invalid",
            "ProjectManager returned an invalid build status.");
    }
    if (!includeArtifact) state.Snapshot.ActiveArtifact.clear();
    if (!state.Snapshot.ActiveArtifact.empty()) {
        std::error_code existsError;
        const bool exists = std::filesystem::exists(
            state.Snapshot.ActiveArtifact, existsError);
        if (existsError) {
            return Result<ProjectBuildSnapshot>::Failure(
                "project.build_artifact_invalid",
                "The active artifact could not be inspected.");
        }
        auto validated = exists
            ? project::ValidateExistingPathWithinRoot(
                _current.Project.ProjectRoot,
                state.Snapshot.ActiveArtifact)
            : project::ValidateCreatablePathWithinRoot(
                _current.Project.ProjectRoot,
                state.Snapshot.ActiveArtifact);
        if (!validated) {
            return Result<ProjectBuildSnapshot>::Failure(
                "project.build_artifact_invalid",
                "The active artifact escaped the project workspace.");
        }
        state.Snapshot.ActiveArtifact = std::move(validated).Value();
    }
    state.Snapshot.Phase = status.Phase;
    state.Snapshot.ActiveArtifactGeneration =
        status.ActiveArtifactGeneration;
    if (status.HasExitCode != 0) state.Snapshot.ExitCode = status.ExitCode;
    return Result<ProjectBuildSnapshot>::Success(
        std::move(state.Snapshot));
}

Result<void> ProjectSession::CancelBuild(
    project_abi::ProjectBuildHandle handle) {
    if (!IsOpen() || !_buildApi) {
        return Result<void>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    abi::ModuleError error{};
    if (_buildApi->CancelBuild(_buildApi->Context, handle, &error) != 0) {
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        ReadText(error.Code, sizeof(error.Code)),
        ReadText(error.Message, sizeof(error.Message)));
}

Result<void> ProjectSession::ReportBuildResult(
    project_abi::ProjectBuildHandle handle,
    project_abi::ProjectBuildCompletion completion,
    std::optional<std::int32_t> exitCode,
    std::string_view diagnosticCode,
    std::string_view diagnosticMessage) {
    if (!IsOpen() || !_buildApi) {
        return Result<void>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    const project_abi::ProjectBuildCompletionReport report{
        sizeof(project_abi::ProjectBuildCompletionReport),
        completion, 0, 0,
        exitCode.value_or(0), exitCode.has_value() ? 1u : 0u,
        {diagnosticCode.data(), diagnosticCode.size()},
        {diagnosticMessage.data(), diagnosticMessage.size()}};
    abi::ModuleError error{};
    if (_buildApi->ReportBuildResult(_buildApi->Context,
            handle, &report, &error) != 0) {
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        ReadText(error.Code, sizeof(error.Code)),
        ReadText(error.Message, sizeof(error.Message)));
}

Result<void> ProjectSession::ReleaseBuild(
    project_abi::ProjectBuildHandle handle) {
    if (!IsOpen() || !_buildApi) {
        return Result<void>::Failure(
            "project.session_closed", "The project session is closed.");
    }
    abi::ModuleError error{};
    if (_buildApi->ReleaseBuild(_buildApi->Context, handle, &error) != 0) {
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        ReadText(error.Code, sizeof(error.Code)),
        ReadText(error.Message, sizeof(error.Message)));
}

Result<project_abi::ProjectSettingsView> ProjectSession::ReadSettings() {
    if (!IsOpen() || !_settingsApi) {
        return Result<project_abi::ProjectSettingsView>::Failure(
            "project.settings_unavailable",
            "The open ProjectManager does not provide project settings.");
    }
    project_abi::ProjectSettingsView settings;
    abi::ModuleError error{};
    if (_settingsApi->Read(_settingsApi->Context, _session,
                           &settings, &error) == 0) {
        return Result<project_abi::ProjectSettingsView>::Failure(
            ReadText(error.Code, sizeof(error.Code)),
            ReadText(error.Message, sizeof(error.Message)));
    }
    if (settings.StructSize < sizeof(settings) || settings.RetainHistory > 1 ||
        settings.Reserved0 != 0 || settings.Reserved1 != 0 ||
        settings.Revision == 0 || !std::memchr(settings.Name,0,sizeof(settings.Name)) || !*settings.Name) {
        return Result<project_abi::ProjectSettingsView>::Failure(
            "project.settings_result_invalid",
            "ProjectManager returned an invalid settings snapshot.");
    }
    return Result<project_abi::ProjectSettingsView>::Success(settings);
}

Result<project_abi::ProjectSettingsWriteStatus> ProjectSession::SetRetainHistory(
    std::uint64_t expectedRevision, bool retainHistory) {
    if (!IsOpen() || !_settingsApi) {
        return Result<project_abi::ProjectSettingsWriteStatus>::Failure(
            "project.settings_unavailable",
            "The open ProjectManager does not provide project settings.");
    }
    project_abi::ProjectSettingsWriteStatus status =
        project_abi::ProjectSettingsWriteStatus::RetryableFailure;
    abi::ModuleError error{};
    if (_settingsApi->SetRetainHistory(_settingsApi->Context, _session,
            expectedRevision, retainHistory ? 1u : 0u,
            &status, &error) == 0 ||
        status == project_abi::ProjectSettingsWriteStatus::RetryableFailure) {
        return Result<project_abi::ProjectSettingsWriteStatus>::Failure(
            ReadText(error.Code, sizeof(error.Code)),
            ReadText(error.Message, sizeof(error.Message)));
    }
    if (status != project_abi::ProjectSettingsWriteStatus::Committed &&
        status != project_abi::ProjectSettingsWriteStatus::Stale) {
        return Result<project_abi::ProjectSettingsWriteStatus>::Failure(
            "project.settings_result_invalid",
            "ProjectManager returned an invalid settings write status.");
    }
    return Result<project_abi::ProjectSettingsWriteStatus>::Success(status);
}

Result<std::vector<ProjectDirectoryEntry>> ProjectSession::ListDirectory(
    std::string_view relativeDirectory) {
    if (!IsOpen() || !_workspaceApi) {
        return Result<std::vector<ProjectDirectoryEntry>>::Failure(
            "project.workspace_unavailable",
            "The open ProjectManager does not provide directory browsing.");
    }
    if (!relativeDirectory.empty()) {
        const auto valid = project::ValidateLogicalPath(relativeDirectory);
        if (!valid) return Result<std::vector<ProjectDirectoryEntry>>::Failure(valid.GetError());
    }
    const auto* resources = _current.Assembly.Resources ? &*_current.Assembly.Resources : nullptr;
    const bool hasShared = resources && !resources->SharedAssetFolders.empty();
    if (hasShared && (relativeDirectory == "Shared" || relativeDirectory.starts_with("Shared/"))) {
        using Listing = Result<std::vector<ProjectDirectoryEntry>>;
        std::vector<ProjectDirectoryEntry> entries;
        if (relativeDirectory == "Shared") {
            for (const auto& [name, path] : resources->SharedAssetFolders) {
                (void)path;
                entries.push_back({"Shared/" + name, name, project_abi::ProjectEntryKind::Directory});
            }
            return Listing::Success(std::move(entries));
        }
        const auto requested = std::filesystem::path(relativeDirectory.substr(7));
        if (requested.empty())
            return Listing::Failure("project.shared_asset_path_invalid", "A shared folder name is required.");
        const auto mount = resources->SharedAssetFolders.find(requested.begin()->string());
        if (mount == resources->SharedAssetFolders.end())
            return Listing::Failure("project.shared_asset_folder_unavailable", "This Hub folder is not connected to the project.");
        const auto subdirectory = requested.lexically_relative(*requested.begin());
        const auto path = subdirectory == "." ? mount->second : mount->second / subdirectory;
        auto approved = project::ValidateExistingPathWithinRoot(mount->second, path);
        if (path == mount->second) approved = project::CanonicalizeApprovedRoot(mount->second);
        if (!approved || approved.Value() != path)
            return Listing::Failure("project.shared_asset_path_invalid", "The requested Hub directory is unavailable.");
        std::error_code io;
        for (std::filesystem::directory_iterator it(path, io), end; !io && it != end; it.increment(io)) {
            const auto status = it->symlink_status(io);
            if (io) break;
            auto name = it->path().filename().string();
            if (name.starts_with('.') || name == "asset.json" || name.ends_with(".tyeasset") ||
                name.ends_with(".tyemeta")) continue;
            const auto kind = status.type() == std::filesystem::file_type::directory
                ? project_abi::ProjectEntryKind::Directory : project_abi::ProjectEntryKind::File;
            if (kind == project_abi::ProjectEntryKind::File && !std::filesystem::is_regular_file(status)) continue;
            if (entries.size() == 8192)
                return Listing::Failure("project.directory_capacity_exceeded", "The shared directory exceeds the listing capacity.");
            entries.push_back({std::string(relativeDirectory) + "/" + name, std::move(name), kind});
        }
        if (io) return Listing::Failure("project.shared_asset_directory_unavailable", "The Hub asset directory could not be listed.");
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.Name < b.Name; });
        return Listing::Success(std::move(entries));
    }
    DirectorySinkState state;
    state.Directory = relativeDirectory;
    project_abi::ProjectDirectorySink sink{
        sizeof(project_abi::ProjectDirectorySink), &state, &AddDirectoryEntry};
    abi::ModuleError error{};
    const project_abi::StringView directory{
        relativeDirectory.data(), relativeDirectory.size()};
    if (_workspaceApi->ListDirectory(_workspaceApi->Context, _session,
            directory, &sink, &error) == 0 || !state.Failure.Code().empty()) {
        return Result<std::vector<ProjectDirectoryEntry>>::Failure(PlanFailure(state.Failure, error,
            "project.directory_failed", "ProjectManager could not list the directory."));
    }
    if (hasShared && relativeDirectory.empty()) {
        auto found = std::find_if(state.Entries.begin(), state.Entries.end(),
                                 [](const auto& entry) { return entry.Name == "Shared"; });
        if (found == state.Entries.end())
            state.Entries.push_back({"Shared", "Shared", project_abi::ProjectEntryKind::Directory});
    }
    return Result<std::vector<ProjectDirectoryEntry>>::Success(
        std::move(state.Entries));
}

Result<project_abi::ProjectWorldFile> ProjectSession::ResolveWorldFile(std::string_view relativePath) {
    if (!IsOpen() || !_workspaceApi)
        return Result<project_abi::ProjectWorldFile>::Failure("project.workspace_unavailable",
            "World file resolution requires an open project workspace.");
    project_abi::ProjectWorldFile file;
    abi::ModuleError error{};
    if (!_workspaceApi->ResolveWorldFile(_workspaceApi->Context, _session,
            {relativePath.data(), relativePath.size()}, &file, &error))
        return Result<project_abi::ProjectWorldFile>::Failure(
            ReadText(error.Code, sizeof(error.Code)), ReadText(error.Message, sizeof(error.Message)));
    if (!std::memchr(file.Key, 0, sizeof(file.Key)) || !file.Key[0] ||
        !std::memchr(file.Name, 0, sizeof(file.Name)) || !file.Name[0])
        return Result<project_abi::ProjectWorldFile>::Failure("project.world_identity_invalid",
            "ProjectManager returned an invalid World identity.");
    return Result<project_abi::ProjectWorldFile>::Success(file);
}

Result<void> ProjectSession::CreateMarkerDeclaration(std::string_view manifest,
    std::string_view name, project_abi::ProjectMarkerKind kind) {
    if (!IsOpen() || !_workspaceApi || !_workspaceApi->CreateMarkerDeclaration)
        return Result<void>::Failure("project.workspace_unavailable",
                                      "The open project has no source authoring capability.");
    project_abi::ProjectMarkerDeclaration request{};
    request.Manifest = {manifest.data(), manifest.size()};
    request.Name = {name.data(), name.size()};
    request.Kind = kind;
    abi::ModuleError error{};
    if (!_workspaceApi->CreateMarkerDeclaration(_workspaceApi->Context, _session, &request, &error))
        return Result<void>::Failure(ReadText(error.Code, sizeof(error.Code)),
                                      ReadText(error.Message, sizeof(error.Message)));
    return Result<void>::Success();
}

Result<ProjectProfileEditCandidate> ProjectSession::BeginProfileEdit() {
    if (!IsOpen() || !_editApi) {
        return Result<ProjectProfileEditCandidate>::Failure(
            "project.edit_unavailable",
            "The open project has no profile editing capability.");
    }
    if (_pendingEdit.IsValid()) {
        return Result<ProjectProfileEditCandidate>::Failure(
            "project.edit_active",
            "A profile edit is already pending in this project session.");
    }
    SinkState state;
    state.ApprovedRoot = _current.Project.ProjectRoot;
    state.SharedModuleRoot = _sharedModuleRoot;
    state.SharedReleaseLease = _sharedReleaseLease;
    auto sink = MakeSink(state);
    const auto root = _current.Project.ProjectRoot.string();
    const auto profile = _launchProfile.generic_string();
    const auto shared = _sharedModuleRoot.string();
    const project_abi::ProjectOpenRequest request{
        sizeof(project_abi::ProjectOpenRequest),
        {root.data(), root.size()}, {profile.data(), profile.size()},
        {shared.data(), shared.size()}};
    project_abi::ProjectProfileEditHandle handle;
    abi::ModuleError moduleError{};
    if (_editApi->Begin(_editApi->Context, &request, &handle,
                        &sink, &moduleError) == 0 || !handle.IsValid()) {
        return Result<ProjectProfileEditCandidate>::Failure(PlanFailure(state.Failure, moduleError));
    }
    _pendingEdit = handle;
    auto completed = CompletePlan(std::move(state), _current.Project.ProjectRoot,
        moduleError, "project.edit_plan_incomplete",
        "ProjectManager emitted an incomplete profile edit plan.");
    if (!completed) {
        CancelProfileEdit(handle);
        return Result<ProjectProfileEditCandidate>::Failure(completed.GetError());
    }
    auto catalog = DescribeProjectModules(completed.Value());
    if (!catalog) {
        CancelProfileEdit(handle);
        return Result<ProjectProfileEditCandidate>::Failure(catalog.GetError());
    }
    auto selections = ReadSelections(*_editApi.Get(), handle);
    if (!selections) {
        CancelProfileEdit(handle);
        return Result<ProjectProfileEditCandidate>::Failure(selections.GetError());
    }
    _pendingEditPlan = std::move(completed).Value();
    std::uint32_t requiresDiscovery=0;
    if(!_editApi->RequiresDiscovery(_editApi->Context,handle,&requiresDiscovery,&moduleError) || requiresDiscovery>1) {
        CancelProfileEdit(handle);
        return Result<ProjectProfileEditCandidate>::Failure("project.edit_preparation_invalid","Cannot read profile draft preparation state.");
    }
    return Result<ProjectProfileEditCandidate>::Success(
        {handle, *_pendingEditPlan, std::move(selections).Value(),requiresDiscovery!=0});
}

Result<void> ProjectSession::InstallLocalPlugin(
    const std::filesystem::path& packageRoot) {
    if (!IsOpen() || !_packageApi) {
        return Result<void>::Failure(
            "project.plugin_install_unavailable",
            "The open ProjectManager has no package installation service.");
    }
    if (!packageRoot.is_absolute()) {
        return Result<void>::Failure(
            "project.plugin_install_invalid",
            "A local plugin package requires an absolute directory path.");
    }
    const auto root = _current.Project.ProjectRoot.string();
    const auto package = packageRoot.string();
    abi::ModuleError moduleError{};
    if (_packageApi->InstallLocal(_packageApi->Context,
            {root.data(), root.size()}, {package.data(), package.size()},
            &moduleError) == 0) {
        const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
        const auto message = ReadText(moduleError.Message, sizeof(moduleError.Message));
        return Result<void>::Failure(
            code.empty() ? "project.plugin_install_failed" : code,
            message.empty() ? "PackageManager could not install the plugin package."
                            : message);
    }
    return Result<void>::Success();
}

Result<std::vector<ProjectPluginDescription>>
ProjectSession::ListInstalledPlugins() {
    if (!IsOpen() || !_packageApi) {
        return Result<std::vector<ProjectPluginDescription>>::Failure(
            "project.plugin_list_unavailable",
            "The open ProjectManager has no installed package catalog service.");
    }
    PluginSinkState state;
    project_abi::ProjectPluginSink sink{
        sizeof(project_abi::ProjectPluginSink), 0, &state, &AddInstalledPlugin};
    const auto root = _current.Project.ProjectRoot.string();
    abi::ModuleError moduleError{};
    if (_packageApi->ListInstalled(_packageApi->Context,
            {root.data(), root.size()}, &sink, &moduleError) == 0 ||
        !state.Failure.Code().empty()) {
        return Result<std::vector<ProjectPluginDescription>>::Failure(PlanFailure(state.Failure, moduleError,
            "project.plugin_list_failed", "PackageManager could not list installed plugins."));
    }
    return Result<std::vector<ProjectPluginDescription>>::Success(
        std::move(state.Plugins));
}

Result<void> ProjectSession::UpdateLocalPackage(const std::filesystem::path& source,std::string_view expectedVersion) {
    if(!IsOpen() || !_packageLifecycle)return Result<void>::Failure("project.package_lifecycle_unavailable","Open a project with package lifecycle support.");
    const auto root=_current.Project.ProjectRoot.string(),package=source.string();abi::ModuleError error{};
    if(!_packageLifecycle->UpdateLocal(_packageLifecycle->Context,{root.data(),root.size()},{package.data(),package.size()},{expectedVersion.data(),expectedVersion.size()},&error))
        return Result<void>::Failure(ReadText(error.Code,sizeof(error.Code)),ReadText(error.Message,sizeof(error.Message)));
    return Result<void>::Success();
}
Result<void> ProjectSession::UninstallPackage(std::string_view id,std::string_view expectedVersion) {
    if(!IsOpen() || !_packageLifecycle)return Result<void>::Failure("project.package_lifecycle_unavailable","Open a project with package lifecycle support.");
    const auto root=_current.Project.ProjectRoot.string();abi::ModuleError error{};
    if(!_packageLifecycle->Uninstall(_packageLifecycle->Context,{root.data(),root.size()},{id.data(),id.size()},{expectedVersion.data(),expectedVersion.size()},&error))
        return Result<void>::Failure(ReadText(error.Code,sizeof(error.Code)),ReadText(error.Message,sizeof(error.Message)));
    return Result<void>::Success();
}

Result<ProjectProfileEditCandidate> ProjectSession::ApplyProfileEdit(
    project_abi::ProjectProfileEditHandle candidate,
    const project_abi::ProjectProfileEditOperation& operation) {
    if (!IsOpen() || !_editApi || !candidate.IsValid() ||
        candidate.Value != _pendingEdit.Value || !_pendingEditPlan) {
        return Result<ProjectProfileEditCandidate>::Failure(
            "project.edit_candidate_invalid",
            "The profile edit candidate is not pending in this session.");
    }
    SinkState state;
    state.ApprovedRoot = _current.Project.ProjectRoot;
    state.SharedModuleRoot = _sharedModuleRoot;
    state.SharedReleaseLease = _sharedReleaseLease;
    auto sink = MakeSink(state);
    abi::ModuleError moduleError{};
    if (_editApi->Apply(_editApi->Context, candidate, &operation,
                        &sink, &moduleError) == 0) {
        return Result<ProjectProfileEditCandidate>::Failure(PlanFailure(state.Failure, moduleError));
    }
    auto completed = CompletePlan(std::move(state), _current.Project.ProjectRoot,
        moduleError, "project.edit_plan_incomplete",
        "ProjectManager emitted an incomplete profile edit plan.");
    if (!completed) {
        CancelProfileEdit(candidate);
        return Result<ProjectProfileEditCandidate>::Failure(completed.GetError());
    }
    auto catalog = DescribeProjectModules(completed.Value());
    if (!catalog) {
        CancelProfileEdit(candidate);
        return Result<ProjectProfileEditCandidate>::Failure(catalog.GetError());
    }
    auto selections = ReadSelections(*_editApi.Get(), candidate);
    if (!selections) {
        CancelProfileEdit(candidate);
        return Result<ProjectProfileEditCandidate>::Failure(selections.GetError());
    }
    _pendingEditPlan = std::move(completed).Value();
    std::uint32_t requiresDiscovery=0;
    if(!_editApi->RequiresDiscovery(_editApi->Context,candidate,&requiresDiscovery,&moduleError) || requiresDiscovery>1) {
        CancelProfileEdit(candidate);
        return Result<ProjectProfileEditCandidate>::Failure("project.edit_preparation_invalid","Cannot read profile draft preparation state.");
    }
    return Result<ProjectProfileEditCandidate>::Success(
        {candidate, *_pendingEditPlan, std::move(selections).Value(),requiresDiscovery!=0});
}

Result<void> ProjectSession::CommitProfileEdit(
    project_abi::ProjectProfileEditHandle candidate) {
    if (!IsOpen() || !_editApi || !candidate.IsValid() ||
        candidate.Value != _pendingEdit.Value || !_pendingEditPlan) {
        return Result<void>::Failure(
            "project.edit_candidate_invalid",
            "The profile edit candidate is not pending in this session.");
    }
    project_abi::ProjectProfileEditStatus status{};
    abi::ModuleError moduleError{};
    if (_editApi->Commit(_editApi->Context, candidate, &status,
                         &moduleError) == 0) {
        return Result<void>::Failure(
            "project.edit_commit_failed",
            "ProjectManager could not return a profile edit commit result.");
    }
    if (status == project_abi::ProjectProfileEditStatus::Stale ||
        status == project_abi::ProjectProfileEditStatus::Committed) {
        _pendingEdit = {};
        _pendingEditPlan.reset();
    }
    if (status != project_abi::ProjectProfileEditStatus::Committed) {
        const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
        const auto message = ReadText(moduleError.Message, sizeof(moduleError.Message));
        return Result<void>::Failure(
            code.empty() ? "project.edit_commit_failed" : code,
            message.empty() ? "ProjectManager did not commit the profile edit."
                            : message);
    }
    return Result<void>::Success();
}

void ProjectSession::CancelProfileEdit(
    project_abi::ProjectProfileEditHandle candidate) noexcept {
    if (!_editApi || !candidate.IsValid()) return;
    _editApi->Cancel(_editApi->Context, candidate);
    if (candidate.Value == _pendingEdit.Value) {
        _pendingEdit = {};
        _pendingEditPlan.reset();
    }
}

Result<void> ProjectSession::Close() {
    if (_modules == nullptr) return Result<void>::Success();
    auto recovered = RecoverPreparedBuild();
    if (!recovered) return recovered;
    if (_session.IsValid() && _api) {
        if (_pendingEdit.IsValid()) CancelProfileEdit(_pendingEdit);
        if (_pendingCandidate.IsValid()) Cancel(_pendingCandidate);
        abi::ModuleError moduleError{};
        if (_api->CloseProject(
                _api->Context, _session, &moduleError) == 0) {
            const auto code = ReadText(moduleError.Code, sizeof(moduleError.Code));
            const auto message =
                ReadText(moduleError.Message, sizeof(moduleError.Message));
            return Result<void>::Failure(
                code.empty() ? "project.session_close_failed" : code,
                message.empty()
                    ? "ProjectManager could not close the project session."
                    : message);
        }
        _session = {};
    }
    _workspaceApi = {};
    _editApi = {};
    _packageApi = {};
    _packageLifecycle = {};
    _settingsApi = {};
    _buildApi = {};
    _api = {};
    if (_module.IsValid()) {
        auto unloaded = _modules->ShutdownModuleAtEpochBoundary(_module);
        if (!unloaded) return unloaded;
    }
    _module = {};
    _modules = nullptr;
    _pendingPlan.reset();
    _pendingCandidate = {};
    _pendingObservedGeneration = 0;
    _pendingCandidateFingerprint = 0;
    return Result<void>::Success();
}

void ProjectSession::ForceClose() noexcept {
    static_cast<void>(Close());
}

}  // namespace tye::service

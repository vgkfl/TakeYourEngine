#ifndef TYE_BOOTSTRAPPER_PROJECT_WORKSPACE_PANEL_BRIDGE_HPP
#define TYE_BOOTSTRAPPER_PROJECT_WORKSPACE_PANEL_BRIDGE_HPP

#include "ProjectSession.hpp"
#include "ProjectExecutionSnapshot.hpp"

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::service {

// ProjectSession remains the only writer. This adapter holds a draft only
// while the project-owned panel is editing it, never a second active plan.
class ProjectWorkspacePanelBridge final {
public:
    void Update(ProjectSession& session, ModuleManager& modules,
                std::mutex& sessionMutex, RuntimeControl* runtime = nullptr) noexcept {
        try {
            auto provider = modules.AcquireCapability<project::abi::ProjectWorkspacePanelApi>();
            if (!provider) return;
            const auto& lease = provider.Value();
            const auto* api = lease.Get();
            if (!api || api->StructSize < sizeof(*api) || !api->Context ||
                api->Reserved || !api->Take || !api->Publish || !api->BindProject) return;
            std::lock_guard lock(sessionMutex);
            if (!session.IsOpen()) return;
            const auto& active = session.Current();
            auto definition = modules.AcquireDefinition(lease.Owner().Module);
            if (!definition || definition.Value().Owner() != lease.Owner()) return;
            const auto& moduleId = definition.Value().Descriptor().Id;
            if (std::find(active.Assembly.StaticInstall.begin(),
                    active.Assembly.StaticInstall.end(), moduleId) ==
                active.Assembly.StaticInstall.end()) return;
            const project::abi::WorkspaceProjectBinding binding{
                sizeof(binding), 0, Text(active.Project.ProjectId), Text(moduleId)};
            if (!api->BindProject(api->Context, &binding)) return;
            if (_providerOwner != lease.Owner()) {
                // A replacement Static instance needs its first snapshot even
                // when the refresh interval for the previous one has not elapsed.
                _providerOwner = lease.Owner();
                _dirty = true;
            }
            _providerModuleId = moduleId;

            project::abi::WorkspaceAction action{};
            for (std::size_t count = 0; count < 64 &&
                 api->Take(api->Context, &action); ++count) {
                HandleAction(action, session, runtime);
                action = {};
            }
            if (!_draft && std::chrono::steady_clock::now() >= _refreshAt)
                Refresh(session);
            if (std::chrono::steady_clock::now() >= _executionRefreshAt) {
                _executionRefreshAt=std::chrono::steady_clock::now()+std::chrono::milliseconds(750);
                _dirty=true;
            }
            if (_dirty && Publish(*api, session, runtime)) _dirty = false;
        } catch (const std::exception& error) {
            Fail("project.panel_bridge_exception",error.what());
        } catch (...) {
            Fail("project.panel_bridge_exception","Project panel update failed.");
        }
    }

    void Close(ProjectSession& session, std::mutex& sessionMutex) noexcept {
        std::lock_guard lock(sessionMutex);
        if (_draft) session.CancelProfileEdit(_draft->Handle);
        _draft.reset();
        _view.reset();
        _dirty = true;
    }

private:
    friend struct ProjectWorkspacePanelBridgeTestAccess;
    ModuleGenerationOwner _providerOwner{};
    static project::abi::WorkspaceText Text(std::string_view value) noexcept {
        return {value.data(), value.size()};
    }

    static bool ReadActionText(const char* data, std::size_t capacity,
                               std::string_view& output) noexcept {
        const auto* end = static_cast<const char*>(std::memchr(data, 0, capacity));
        if (!end) return false;
        output = {data, static_cast<std::size_t>(end - data)};
        return true;
    }

    void Fail(std::string_view code, std::string_view message) noexcept {
        _dirty = true;
        _status.clear();
        _failure = Error(code, message);
    }

    void Refresh(ProjectSession& session) {
        _dirty = true;
        _refreshAt = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(750);
        auto settings = session.ReadSettings();
        if (!settings) {
            Fail(settings.GetError().Code(), settings.GetError().Message());
            return;
        }
        _settings = settings.Value();
        auto plugins = session.ListInstalledPlugins();
        if (!plugins) {
            Fail(plugins.GetError().Code(), plugins.GetError().Message());
            return;
        }
        _plugins = std::move(plugins).Value();
        auto view = session.BeginProfileEdit();
        if (!view) {
            Fail(view.GetError().Code(), view.GetError().Message());
            return;
        }
        session.CancelProfileEdit(view.Value().Handle);
        _view = std::move(view).Value();
        UpdateCatalog(_view->Plan);
    }

    void UpdateCatalog(const ProjectOpenResult& plan) {
        auto described = DescribeProjectModules(plan);
        if (!described) {
            Fail(described.GetError().Code(), described.GetError().Message());
            return;
        }
        _catalog = std::move(described).Value();
    }

    void HandleAction(const project::abi::WorkspaceAction& action,
                      ProjectSession& session, RuntimeControl* runtime) {
        _dirty = true;
        using Kind = project::abi::WorkspaceActionKind;
        std::string_view value, world;
        if (action.StructSize < sizeof(action) || action.Reserved ||
            action.Enabled > 1 ||
            !ReadActionText(action.Value, sizeof(action.Value), value) ||
            !ReadActionText(action.World, sizeof(action.World), world) ||
            action.Kind == Kind::Invalid) {
            Fail("project.panel_action_invalid", "The project panel sent an invalid action.");
            return;
        }
        _failure = {};
        if (action.Kind == Kind::CreateMarkerDeclaration) {
            if (action.Enabled) {
                Fail("project.marker_request_invalid", "Marker authoring is a source creation action.");
                return;
            }
            auto created = session.CreateMarkerDeclaration(world, value,
                project::abi::ProjectMarkerKind::Marker);
            if (!created) Fail(created.GetError().Code(), created.GetError().Message());
            else _status = "Marker declaration saved. Generate schemas, rebuild the ECS/project, and restart to use it.";
            return;
        }
        if (action.Kind == Kind::SetRetainHistory) {
            auto result = session.SetRetainHistory(action.ExpectedRevision,
                                                   action.Enabled != 0);
            if (!result) Fail(result.GetError().Code(), result.GetError().Message());
            else if (result.Value() == project::abi::ProjectSettingsWriteStatus::Stale)
                Fail("project.settings_stale", "Settings changed on disk. Review and retry.");
            else _status = "Project setting saved.";
            auto settings = session.ReadSettings();
            if (settings) _settings = settings.Value();
            _refreshAt = {};
            return;
        }
        if (action.Kind == Kind::SetStaticModule &&
            value == _providerModuleId && !action.Enabled) {
            Fail("project.panel_owner_required",
                "The project's Static entry owns this management panel.");
            return;
        }
        if (action.Kind == Kind::InstallLocalPlugin) {
            if (_draft) {
                Fail("project.plugin_draft_active",
                    "Save or discard the pending plan before installing a package.");
                return;
            }
            if (value.empty()) {
                Fail("project.plugin_path_missing", "Choose a local package directory.");
                return;
            }
            auto result = session.InstallLocalPlugin(std::filesystem::path(value));
            if (!result) Fail(result.GetError().Code(), result.GetError().Message());
            else _status = "Package installed. Enable it in a profile to use it.";
            _refreshAt = {};
            return;
        }
        if (action.Kind == Kind::CancelCandidate) {
            if (_draft) session.CancelProfileEdit(_draft->Handle);
            _draft.reset();
            _status = "Pending plan discarded.";
            _refreshAt = {};
            return;
        }
        if (action.Kind == Kind::CommitCandidate) {
            if (!_draft) {
                Fail("project.panel_no_candidate", "There is no pending plan to save.");
                return;
            }
            const bool effectivePlanChanged =
                _draft->Plan.Assembly != session.Current().Assembly;
            auto committed = session.CommitProfileEdit(_draft->Handle);
            if (!committed)
                Fail(committed.GetError().Code(), committed.GetError().Message());
            else _status = _draft->RequiresDiscovery ? "Profile saved. Build the project before applying this configuration." : effectivePlanChanged
                ? "Profile saved. Restart the project to apply the effective plan."
                : "Profile saved. The effective runtime plan is unchanged.";
            if (committed || !session.HasPendingProfileEdit(_draft->Handle)) {
                _draft.reset();
                _refreshAt = {};
            }
            return;
        }

        project::abi::ProjectProfileEditOperation operation{};
        operation.Enabled = action.Enabled;
        operation.WorldKey = {world.data(), world.size()};
        operation.Value = {value.data(), value.size()};
        ProjectExecutionSnapshot execution;
        switch (action.Kind) {
        case Kind::AddWorldExecutionDependency: {
            auto snapshot=runtime?runtime->ReadDiagnosticSnapshot():nullptr;
            if(!snapshot){Fail("project.execution_unavailable","Current World execution is unavailable.");return;}
            execution.Capture(*snapshot,session.Current(),*runtime);
            if(!execution.Complete || action.ExpectedRevision!=execution.Revision) {
                Fail("project.execution_stale","The World graph changed. Refresh the selection and retry.");return;
            }
            std::string_view firstModule,secondModule;
            if(!ReadActionText(action.FirstModule,sizeof(action.FirstModule),firstModule) ||
               !ReadActionText(action.SecondModule,sizeof(action.SecondModule),secondModule)) {
                Fail("project.execution_selection_invalid","Invalid command port owner.");return;
            }
            const auto findPort=[&](std::string_view module,TypeId port) {
                return std::find_if(execution.Ports.begin(),execution.Ports.end(),[&](const auto& p){
                    return p.WorldIdentity==action.WorldIdentity && p.Port==port &&
                        std::string_view(p.ModuleId.Data,p.ModuleId.Size)==module;
                });
            };
            const auto first=findPort(firstModule,action.FirstPort),second=findPort(secondModule,action.SecondPort);
            if(first==execution.Ports.end() || second==execution.Ports.end() || first==second) {
                Fail("project.execution_selection_invalid","Choose two current World command ports.");return;
            }
            const auto& a=*first;const auto& b=*second;
            if(!action.WorldIdentity || a.WorldIdentity!=action.WorldIdentity || b.WorldIdentity!=action.WorldIdentity ||
                !a.StableName.Size || !b.StableName.Size || !value.empty() || action.Enabled!=1 ||
                action.WorldIdentity!=ProjectExecutionSnapshot::Identity(runtime->FindWorldByKey(world))) {
                Fail("project.execution_selection_invalid","Choose two named ports belonging to the selected World.");return;
            }
            auto candidate=(_draft?_draft->Plan:session.Current()).Assembly;
            auto target=std::find_if(candidate.Worlds.begin(),candidate.Worlds.end(),[&](const auto& w){return w.Key==world;});
            if(target==candidate.Worlds.end()){Fail("project.execution_world_missing","The selected World is not configured.");return;}
            const auto copy=[](auto text){return std::string(text.Data,text.Size);};
            const auto firstOwner=copy(a.ModuleId),secondOwner=copy(b.ModuleId);
            const auto firstRank=std::find(target->Install.begin(),target->Install.end(),firstOwner);
            const auto secondRank=std::find(target->Install.begin(),target->Install.end(),secondOwner);
            if(firstRank==target->Install.end() || secondRank==target->Install.end()) {
                Fail("project.execution_owner_missing","Both port owners must remain installed in this World.");return;
            }
            target->CommandPortDependencies.push_back({firstOwner,copy(a.StableName),secondOwner,copy(b.StableName),
                firstRank>secondRank?firstOwner:secondOwner});
            auto valid=ProjectExecutionSnapshot::Validate(*snapshot,runtime->FindWorldByKey(world),*target);
            if(!valid){Fail(valid.GetError().Code(),valid.GetError().Message());return;}
            operation.Kind=project::abi::ProjectProfileEditOperationKind::WorldExecutionDependency;
            operation.FirstModule={a.ModuleId.Data,a.ModuleId.Size};operation.FirstPort={a.StableName.Data,a.StableName.Size};
            operation.SecondModule={b.ModuleId.Data,b.ModuleId.Size};operation.SecondPort={b.StableName.Data,b.StableName.Size};
            break;
        }
        case Kind::SetStaticModule:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::StaticModule;
            break;
        case Kind::SetWorldModule:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::WorldModule;
            break;
        case Kind::SetModuleWatch:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::ModuleWatch;
            break;
        case Kind::SetPluginEnabled:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::PluginEnable;
            break;
        case Kind::SetPluginWorld:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::PluginWorld;
            break;
        case Kind::UpgradePluginProfile:
            operation.Kind = project::abi::ProjectProfileEditOperationKind::UpgradePluginProfile;
            break;
        default:
            Fail("project.panel_action_invalid", "The action type is not supported.");
            return;
        }
        const bool hadDraft = _draft.has_value();
        if (!_draft) {
            auto begun = session.BeginProfileEdit();
            if (!begun) {
                Fail(begun.GetError().Code(), begun.GetError().Message());
                return;
            }
            _draft = std::move(begun).Value();
        }
        auto applied = session.ApplyProfileEdit(_draft->Handle, operation);
        if (!applied) {
            Fail(applied.GetError().Code(), applied.GetError().Message());
            if (!hadDraft || !session.HasPendingProfileEdit(_draft->Handle)) {
                session.CancelProfileEdit(_draft->Handle);
                _draft.reset();
                _refreshAt = {};
            }
            return;
        }
        _draft = std::move(applied).Value();
        UpdateCatalog(_draft->Plan);
        _status = _draft->RequiresDiscovery ? "Configuration checked. Save and build to prepare the runtime plan." : "Plan validated. Review and save to update the profile file.";
    }

    bool Publish(const project::abi::ProjectWorkspacePanelApi& api,
                 ProjectSession& session, RuntimeControl* runtime) {
        using namespace project::abi;
        const auto* view = _draft ? &*_draft : _view ? &*_view : nullptr;
        const auto& plan = view ? view->Plan : session.Current();
        const auto& catalog = _catalog;
        std::vector<std::string> dependencies(catalog.size());
        std::vector<std::vector<WorkspaceText>> moduleWorlds(catalog.size());
        std::vector<WorkspaceModule> moduleRows(catalog.size());
        for (std::size_t i = 0; i < catalog.size(); ++i) {
            const auto& source = catalog[i];
            for (const auto& dependency : source.Dependencies) {
                if (!dependencies[i].empty()) dependencies[i] += ", ";
                dependencies[i] += dependency;
            }
            for (const auto& world : source.InstalledWorlds)
                moduleWorlds[i].push_back(Text(world));
            moduleRows[i] = {Text(source.Id), Text(source.Name),
                Text(source.Version), Text(dependencies[i]),
                moduleWorlds[i].data(), moduleWorlds[i].size(),
                static_cast<std::uint8_t>(source.StaticInstalled),
                static_cast<std::uint8_t>(source.Watch),
                static_cast<std::uint8_t>(source.Kind)};
        }
        std::vector<std::string> manifestPaths(_plugins.size());
        std::vector<std::vector<WorkspaceText>> pluginWorlds(_plugins.size());
        std::vector<WorkspacePlugin> pluginRows(_plugins.size());
        for (std::size_t i = 0; i < _plugins.size(); ++i) {
            const auto& source = _plugins[i];
            const auto selected = [&](ProjectProfileSelectionKind kind,
                                      std::string_view world = {}) {
                return view && std::any_of(view->Selections.begin(),
                    view->Selections.end(),
                    [&](const auto& item) {
                        return item.Kind == kind && item.Value == source.Id &&
                            item.WorldKey == world;
                    });
            };
            for (const auto& world : plan.Assembly.Worlds)
                if (selected(ProjectProfileSelectionKind::PluginWorld, world.Key))
                    pluginWorlds[i].push_back(Text(world.Key));
            manifestPaths[i] = source.Manifest.generic_string();
            pluginRows[i] = {Text(source.Id), Text(source.Version),
                Text(manifestPaths[i]),
                static_cast<std::uint8_t>(selected(
                    ProjectProfileSelectionKind::PluginEnabled)),
                pluginWorlds[i].data(), pluginWorlds[i].size()};
        }
        std::vector<WorkspaceWorld> worldRows;
        worldRows.reserve(plan.Assembly.Worlds.size());
        for (const auto& world : plan.Assembly.Worlds)
            worldRows.push_back({Text(world.Key), Text(world.Name),runtime?
                ProjectExecutionSnapshot::Identity(runtime->FindWorldByKey(world.Key)):0});
        ProjectExecutionSnapshot execution;
        if(runtime)if(auto captured=runtime->ReadDiagnosticSnapshot())execution.Capture(*captured,session.Current(),*runtime);
        const auto restart = plan.Assembly != session.Current().Assembly;
        WorkspaceSnapshot snapshot{};
        snapshot.ProjectId = Text(session.Current().Project.ProjectId);
        snapshot.ProjectModuleId = Text(_providerModuleId);
        snapshot.Status = Text(_status);
        snapshot.ErrorCode = Text(_failure.Code());
        snapshot.ErrorMessage = Text(_failure.Message());
        snapshot.SettingsRevision = _settings.Revision;
        snapshot.RetainHistory = _settings.RetainHistory;
        snapshot.CandidatePending = _draft.has_value();
        snapshot.RequiresRestart = restart;
        snapshot.Modules = moduleRows.data();
        snapshot.ModuleCount = moduleRows.size();
        snapshot.Plugins = pluginRows.data();
        snapshot.PluginCount = pluginRows.size();
        snapshot.Worlds = worldRows.data();
        snapshot.WorldCount = worldRows.size();
        snapshot.ExecutionRevision=execution.Revision;
        snapshot.ExecutionComplete=execution.Complete;
        snapshot.ExecutionCommands=execution.Commands.data();snapshot.ExecutionCommandCount=execution.Commands.size();
        snapshot.ExecutionEdges=execution.Edges.data();snapshot.ExecutionEdgeCount=execution.Edges.size();
        snapshot.ExecutionPorts=execution.Ports.data();snapshot.ExecutionPortCount=execution.Ports.size();
        snapshot.ExecutionControls=execution.Controls.data();snapshot.ExecutionControlCount=execution.Controls.size();
        return api.Publish(api.Context, &snapshot) != 0;
    }

    std::optional<ProjectProfileEditCandidate> _view;
    std::optional<ProjectProfileEditCandidate> _draft;
    std::vector<ProjectPluginDescription> _plugins;
    std::vector<ProjectModuleDescription> _catalog;
    project::abi::ProjectSettingsView _settings;
    std::chrono::steady_clock::time_point _refreshAt{};
    std::chrono::steady_clock::time_point _executionRefreshAt{};
    std::string _status;
    std::string _providerModuleId;
    Error _failure;
    bool _dirty = true;
};

}  // namespace tye::service

#endif

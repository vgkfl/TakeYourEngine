#pragma once

#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tye::project::author {

// Copied projection of the Host's workspace state, shared by project editors.
// Owns neither the runtime graph nor module/World instances.
struct WorkspaceModuleModel final {
    std::string Id;
    std::string Name;
    std::string Version;
    std::string Dependencies;
    std::vector<std::string> Worlds;
    bool StaticInstalled = false;
    bool Watch = false;
    std::uint8_t Kind = 2;
};

struct WorkspacePluginModel final {
    std::string Id;
    std::string Version;
    std::string Manifest;
    std::vector<std::string> Worlds;
    bool Enabled = false;
};

struct WorkspacePanelModel final {
    struct ExecutionCommand {
        std::uint64_t WorldIdentity=0;
        std::string Name,ModuleId,HostName;
        std::uint64_t Host=0;
        std::uint32_t Slot=0,Generation=0,Expansion=0,Affinity=0;
        TypeId ControlType=0;
        std::uint64_t CodeGeneration=0;
    };
    struct ExecutionControl {
        std::uint64_t WorldIdentity=0;
        TypeId Type=0;
        std::string Name,ModuleId;
        std::uint64_t CodeGeneration=0,Host=0;
    };
    struct ExecutionPort {
        std::uint64_t WorldIdentity=0;
        std::string ModuleId,StableName,Name;
        std::uint64_t Port=0;
    };
    std::string ProjectId;
    std::string ProjectModuleId;
    std::string Status;
    std::string ErrorCode;
    std::string ErrorMessage;
    std::vector<WorkspaceModuleModel> Modules;
    std::vector<WorkspacePluginModel> Plugins;
    std::vector<std::pair<std::string, std::string>> Worlds;
    std::uint64_t SettingsRevision = 0;
    bool RetainHistory = false;
    bool CandidatePending = false;
    bool RequiresRestart = false;
    std::vector<std::uint64_t> WorldIdentities;
    std::uint64_t ExecutionRevision=0;
    bool ExecutionComplete=false;
    std::vector<ExecutionCommand> ExecutionCommands;
    std::vector<project::abi::WorkspaceExecutionEdge> ExecutionEdges;
    std::vector<ExecutionPort> ExecutionPorts;
    std::vector<ExecutionControl> ExecutionControls;
};

class ProjectWorkspaceState final {
public:
    bool BindProject(const project::abi::WorkspaceProjectBinding* binding) noexcept {
        if (!binding || binding->StructSize < sizeof(*binding) || binding->Reserved)
            return false;
        const auto valid = [](project::abi::WorkspaceText text) {
            return text.Data && text.Size && text.Size <= 256 &&
                !std::memchr(text.Data, 0, text.Size);
        };
        if (!valid(binding->ProjectId) || !valid(binding->ProviderModuleId)) return false;
        try {
            const std::string_view projectView(binding->ProjectId.Data, binding->ProjectId.Size);
            const std::string_view moduleView(binding->ProviderModuleId.Data, binding->ProviderModuleId.Size);
            std::lock_guard lock(_mutex);
            if (_retired) return false;
            if (!_projectId.empty()) return _projectId == projectView && _providerModuleId == moduleView;
            std::string project(projectView), module(moduleView);
            _projectId.swap(project);
            _providerModuleId.swap(module);
            return true;
        } catch (...) { return false; }
    }

    std::shared_ptr<const WorkspacePanelModel> Read() const {
        std::lock_guard lock(_mutex);
        return _snapshot;
    }

    bool Queue(project::abi::WorkspaceAction action) noexcept {
        try {
            std::lock_guard lock(_mutex);
            if (_retired || _projectId.empty() || _actions.size() >= 64 ||
                action.Kind == project::abi::WorkspaceActionKind::Invalid)
                return false;
            _actions.push_back(action);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool Take(project::abi::WorkspaceAction* action) noexcept {
        if (!action || action->StructSize < sizeof(*action)) return false;
        std::lock_guard lock(_mutex);
        if (_retired || _projectId.empty() || _actions.empty()) return false;
        *action = _actions.front();
        _actions.pop_front();
        return true;
    }

    bool Publish(const project::abi::WorkspaceSnapshot* input) noexcept {
        using namespace project::abi;
        const auto valid = [](WorkspaceText text) {
            return text.Size <= 4096 && (text.Data || text.Size == 0) &&
                (!text.Size || !std::memchr(text.Data, 0, text.Size));
        };
        const auto copy = [](WorkspaceText text) {
            return text.Size ? std::string(text.Data, text.Size) : std::string{};
        };
        if (!input || input->StructSize < sizeof(*input) ||
            !valid(input->ProjectId) || !valid(input->ProjectModuleId) ||
            !valid(input->Status) ||
            !valid(input->ErrorCode) || !valid(input->ErrorMessage) ||
            input->RetainHistory > 1 || input->CandidatePending > 1 ||
            input->RequiresRestart > 1 || input->ModuleCount > 512 ||
            input->PluginCount > 512 || input->WorldCount > 128 ||
            (input->ModuleCount && !input->Modules) ||
            (input->PluginCount && !input->Plugins) ||
            (input->WorldCount && !input->Worlds) || input->ExecutionComplete>1 ||
            input->ExecutionCommandCount>4096 || input->ExecutionEdgeCount>16384 || input->ExecutionPortCount>1024 ||
            (input->ExecutionCommandCount && !input->ExecutionCommands) ||
            (input->ExecutionEdgeCount && !input->ExecutionEdges) ||
            (input->ExecutionPortCount && !input->ExecutionPorts) ||
            input->ExecutionControlCount>4096 ||
            (input->ExecutionControlCount && !input->ExecutionControls)) return false;
        try {
            auto next = std::make_shared<WorkspacePanelModel>();
            next->ProjectId = copy(input->ProjectId);
            next->ProjectModuleId = copy(input->ProjectModuleId);
            next->Status = copy(input->Status);
            next->ErrorCode = copy(input->ErrorCode);
            next->ErrorMessage = copy(input->ErrorMessage);
            next->SettingsRevision = input->SettingsRevision;
            next->RetainHistory = input->RetainHistory != 0;
            next->CandidatePending = input->CandidatePending != 0;
            next->RequiresRestart = input->RequiresRestart != 0;
            for (std::size_t i = 0; i < input->ModuleCount; ++i) {
                const auto& source = input->Modules[i];
                if (!valid(source.Id) || !source.Id.Size ||
                    !valid(source.Name) || !valid(source.Version) ||
                    !valid(source.Dependencies) || source.StaticInstalled > 1 ||
                    source.Watch > 1 || source.Kind > 3 ||
                    source.InstalledWorldCount > 128 ||
                    (source.InstalledWorldCount && !source.InstalledWorlds))
                    return false;
                WorkspaceModuleModel item{copy(source.Id), copy(source.Name),
                    copy(source.Version), copy(source.Dependencies), {},
                    source.StaticInstalled != 0, source.Watch != 0,
                    source.Kind};
                for (std::size_t world = 0; world < source.InstalledWorldCount;
                     ++world) {
                    const auto key = source.InstalledWorlds[world];
                    if (!valid(key) || !key.Size) return false;
                    item.Worlds.push_back(copy(key));
                }
                next->Modules.push_back(std::move(item));
            }
            for (std::size_t i = 0; i < input->PluginCount; ++i) {
                const auto& source = input->Plugins[i];
                if (!valid(source.Id) || !source.Id.Size ||
                    !valid(source.Version) || !valid(source.Manifest) ||
                    source.Enabled > 1 || source.WorldCount > 128 ||
                    (source.WorldCount && !source.Worlds)) return false;
                WorkspacePluginModel item{copy(source.Id), copy(source.Version),
                    copy(source.Manifest), {}, source.Enabled != 0};
                for (std::size_t world = 0; world < source.WorldCount; ++world) {
                    const auto key = source.Worlds[world];
                    if (!valid(key) || !key.Size) return false;
                    item.Worlds.push_back(copy(key));
                }
                next->Plugins.push_back(std::move(item));
            }
            for (std::size_t i = 0; i < input->WorldCount; ++i) {
                if (!valid(input->Worlds[i].Key) || !input->Worlds[i].Key.Size ||
                    !valid(input->Worlds[i].Name)) return false;
                next->Worlds.emplace_back(copy(input->Worlds[i].Key),
                                          copy(input->Worlds[i].Name));
                next->WorldIdentities.push_back(input->Worlds[i].RuntimeIdentity);
            }
            next->ExecutionRevision=input->ExecutionRevision;next->ExecutionComplete=input->ExecutionComplete!=0;
            for(std::size_t i=0;i<input->ExecutionCommandCount;++i){const auto& c=input->ExecutionCommands[i];
                if(!valid(c.Name) || !valid(c.ModuleId) || !valid(c.HostName) || !c.WorldIdentity || !c.Generation)return false;
                next->ExecutionCommands.push_back({c.WorldIdentity,copy(c.Name),copy(c.ModuleId),copy(c.HostName),c.Host,c.Slot,c.Generation,c.Expansion,c.Affinity,c.ControlType,c.CodeGeneration});}
            for(std::size_t i=0;i<input->ExecutionEdgeCount;++i){const auto& e=input->ExecutionEdges[i];
                if(e.First>=next->ExecutionCommands.size() || e.Second>=next->ExecutionCommands.size() || e.Kind>1 ||
                    next->ExecutionCommands[e.First].WorldIdentity!=next->ExecutionCommands[e.Second].WorldIdentity)return false;
                next->ExecutionEdges.push_back(e);}
            for(std::size_t i=0;i<input->ExecutionPortCount;++i){const auto& p=input->ExecutionPorts[i];
                if(!p.WorldIdentity || !p.Port || !valid(p.ModuleId) || !valid(p.StableName) || !valid(p.Name))return false;
                next->ExecutionPorts.push_back({p.WorldIdentity,copy(p.ModuleId),copy(p.StableName),copy(p.Name),p.Port});}
            for(std::size_t i=0;i<input->ExecutionControlCount;++i){const auto& c=input->ExecutionControls[i];
                if(!c.WorldIdentity || !c.Type || !valid(c.Name) || !valid(c.ModuleId) ||
                    std::find(next->WorldIdentities.begin(),next->WorldIdentities.end(),c.WorldIdentity)==next->WorldIdentities.end() ||
                    std::any_of(next->ExecutionControls.begin(),next->ExecutionControls.end(),[&](const auto& other){
                        return other.WorldIdentity==c.WorldIdentity && other.Type==c.Type;
                    }))return false;
                next->ExecutionControls.push_back({c.WorldIdentity,c.Type,copy(c.Name),copy(c.ModuleId),c.CodeGeneration,c.Host});}
            for(const auto& c:next->ExecutionCommands)if(c.ControlType &&
                std::none_of(next->ExecutionControls.begin(),next->ExecutionControls.end(),[&](const auto& control){
                    return control.WorldIdentity==c.WorldIdentity && control.Type==c.ControlType;
                }))return false;
            std::lock_guard lock(_mutex);
            if (_retired || _projectId.empty() || next->ProjectId != _projectId ||
                next->ProjectModuleId != _providerModuleId) return false;
            _snapshot = std::move(next);
            return true;
        } catch (...) {
            return false;
        }
    }

    void Retire() noexcept {
        std::lock_guard lock(_mutex);
        _retired = true;
        _actions.clear();
        _snapshot.reset();
    }

    std::vector<project::abi::WorkspaceAction> CapturePending() const {
        std::lock_guard lock(_mutex);
        return {_actions.begin(), _actions.end()};
    }

    bool RestorePending(std::span<const project::abi::WorkspaceAction> actions) {
        if (actions.size() > 64) return false;
        std::deque<project::abi::WorkspaceAction> candidate;
        for (const auto& action : actions) {
            if (action.StructSize != sizeof(action) ||
                action.Kind > project::abi::WorkspaceActionKind::AddWorldExecutionDependency ||
                action.Enabled > 1 || action.Reserved != 0 ||
                !std::memchr(action.Value, 0, sizeof(action.Value)) ||
                !std::memchr(action.World, 0, sizeof(action.World)) ||
                !std::memchr(action.FirstModule, 0, sizeof(action.FirstModule)) ||
                !std::memchr(action.SecondModule, 0, sizeof(action.SecondModule))) return false;
            candidate.push_back(action);
        }
        std::lock_guard lock(_mutex);
        if (_retired || !_actions.empty()) return false;
        _actions = std::move(candidate);
        return true;
    }

private:
    mutable std::mutex _mutex;
    std::string _projectId, _providerModuleId;
    std::deque<project::abi::WorkspaceAction> _actions;
    std::shared_ptr<const WorkspacePanelModel> _snapshot;
    bool _retired = false;
};

inline project::abi::WorkspaceAction MakeWorkspaceAction(
    project::abi::WorkspaceActionKind kind, bool enabled = false,
    std::string_view value = {}, std::string_view world = {},
    std::uint64_t revision = 0) {
    project::abi::WorkspaceAction action{};
    action.Kind = kind;
    action.Enabled = enabled ? 1 : 0;
    action.ExpectedRevision = revision;
    if (value.size() >= sizeof(action.Value) ||
        world.size() >= sizeof(action.World)) return {};
    if (!value.empty()) std::memcpy(action.Value, value.data(), value.size());
    if (!world.empty()) std::memcpy(action.World, world.data(), world.size());
    return action;
}

// One World's transient view of the copied Host snapshot. Array indices are
// valid only with Snapshot and are never persisted or submitted as identity.
struct WorkspaceWorldView final {
    std::shared_ptr<const WorkspacePanelModel> Snapshot;
    std::uint64_t WorldIdentity = 0;
    std::string WorldKey, WorldName;
    std::vector<std::size_t> CommandIndices, ControlIndices, PortIndices;

    bool Registered() const noexcept { return Snapshot != nullptr; }
    bool Complete() const noexcept { return Snapshot && Snapshot->ExecutionComplete; }

    void Capture(WorldHandle world, std::shared_ptr<const WorkspacePanelModel> snapshot) {
        const auto identity = world.IsValid()
            ? (std::uint64_t{world.Index} << 32) | world.Generation : 0;
        if (WorldIdentity == identity && Snapshot == snapshot) return;
        WorkspaceWorldView next;
        next.WorldIdentity = identity;
        if (identity && snapshot) {
            const auto found = std::find(snapshot->WorldIdentities.begin(),
                snapshot->WorldIdentities.end(), identity);
            if (found != snapshot->WorldIdentities.end()) {
                const auto index = static_cast<std::size_t>(found - snapshot->WorldIdentities.begin());
                if (index >= snapshot->Worlds.size())
                    throw std::invalid_argument("Workspace World identity has no copied description.");
                next.WorldKey = snapshot->Worlds[index].first;
                next.WorldName = snapshot->Worlds[index].second;
                for (std::size_t i = 0; i < snapshot->ExecutionCommands.size(); ++i)
                    if (snapshot->ExecutionCommands[i].WorldIdentity == identity)
                        next.CommandIndices.push_back(i);
                for (std::size_t i = 0; i < snapshot->ExecutionControls.size(); ++i)
                    if (snapshot->ExecutionControls[i].WorldIdentity == identity)
                        next.ControlIndices.push_back(i);
                for (std::size_t i = 0; i < snapshot->ExecutionPorts.size(); ++i)
                    if (snapshot->ExecutionPorts[i].WorldIdentity == identity)
                        next.PortIndices.push_back(i);
                next.Snapshot = std::move(snapshot);
            }
        }
        *this = std::move(next);
    }
};

} // namespace tye::project::author

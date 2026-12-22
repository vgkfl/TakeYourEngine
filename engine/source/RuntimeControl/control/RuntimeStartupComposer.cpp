#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>

#include <cstdint>
#include <chrono>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <unordered_set>
#include <vector>

#include <ModuleManager/include/coreOnly/tye/module/ModuleLoadRequest.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifest.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <WorldManager/include/coreOnly/tye/world/OpaqueContextRequest.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldModuleMode.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace tye {
namespace {

struct PreparedModule final {
    RuntimeModulePlan Configuration;
    ModuleManifest Manifest;
};

std::uint64_t LocationDeadline(std::uint32_t waitMilliseconds) noexcept {
    if (!waitMilliseconds) return 0;
    const auto now = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto duration = std::uint64_t{waitMilliseconds} * 1000000;
    return duration > std::numeric_limits<std::uint64_t>::max() - now
        ? std::numeric_limits<std::uint64_t>::max() : now + duration;
}

Result<void> InstallIntoWorld(
    ModuleManager& modules,
    WorldManager& worlds,
    ModuleHandle module,
    WorldHandle world,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    BudgetLedger* budget, std::uint32_t locationWaitMilliseconds) {
    auto definition = modules.AcquireDefinition(module);
    if (!definition) {
        return Result<void>::Failure(definition.GetError());
    }
    const auto& loaded = definition.Value();
    const auto owner = loaded.Owner();
    if (worlds.HasModuleBinding(world, module)) {
        return Result<void>::Success();
    }
    std::vector<WorldManager::LocationQuiesceTarget> sources;
    if (loaded.SourcePreparation()) {
        auto selected = worlds.SelectSourceTargets(world, loaded.SourcePreparation());
        if (!selected) return Result<void>::Failure(selected.GetError());
        sources = std::move(selected).Value();
    }
    auto candidate = worlds.PrepareInstall(
        world,
        owner,
        loaded.ResourceHost(),
        loaded.Descriptor(),
        loaded.CodeLifetime(), configuration, sources,
        LocationDeadline(locationWaitMilliseconds));
    if (!candidate) {
        return Result<void>::Failure(candidate.GetError());
    }
    auto plan = worlds.BuildCandidatePlan(candidate.Value(), budget);
    if (!plan) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(plan.GetError());
    }
    auto committed = worlds.Commit(candidate.Value());
    if (!committed) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(committed.GetError());
    }
    worlds.Retire(candidate.Value());
    return Result<void>::Success();
}

Result<void> InstallStatic(
    ModuleManager& modules,
    WorldManager& worlds,
    ModuleHandle module,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    BudgetLedger* budget, std::uint32_t locationWaitMilliseconds) {
    auto definition = modules.AcquireDefinition(module);
    if (!definition) {
        return Result<void>::Failure(definition.GetError());
    }
    const auto& loaded = definition.Value();
    const auto owner = loaded.Owner();
    if (worlds.HasStaticModuleBinding(module)) {
        return Result<void>::Success();
    }
    std::vector<WorldManager::LocationQuiesceTarget> sources;
    if (loaded.SourcePreparation()) {
        auto selected = worlds.SelectSourceTargets({}, loaded.SourcePreparation());
        if (!selected) return Result<void>::Failure(selected.GetError());
        sources = std::move(selected).Value();
    }
    auto candidate = worlds.PrepareStaticInstall(
        owner,
        loaded.ResourceHost(),
        loaded.Descriptor(),
        loaded.CodeLifetime(), configuration, sources,
        LocationDeadline(locationWaitMilliseconds));
    if (!candidate) {
        return Result<void>::Failure(candidate.GetError());
    }
    auto plan = worlds.BuildCandidatePlan(candidate.Value(), budget);
    if (!plan) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(plan.GetError());
    }
    auto committed = worlds.Commit(candidate.Value());
    if (!committed) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(committed.GetError());
    }
    worlds.Retire(candidate.Value());
    return Result<void>::Success();
}

}  // namespace

struct PreparedRuntimeStartup::Implementation final {
    enum class Phase { Prepared, Loading, Loaded, Binding, Bound };
    RuntimeAssemblyPlan Configuration;
    std::vector<PreparedModule> Modules;
    std::vector<std::size_t> Order;
    RuntimeStartupState ReservedState;
    const RuntimeStartupComposer* Composer = nullptr;
    RuntimeStartupState* State = nullptr;
    Phase Stage = Phase::Prepared;
};

PreparedRuntimeStartup::PreparedRuntimeStartup(std::unique_ptr<Implementation> value) noexcept
    : _implementation(std::move(value)) {}
PreparedRuntimeStartup::PreparedRuntimeStartup(PreparedRuntimeStartup&&) noexcept = default;
PreparedRuntimeStartup& PreparedRuntimeStartup::operator=(PreparedRuntimeStartup&&) noexcept = default;
PreparedRuntimeStartup::~PreparedRuntimeStartup() = default;

RuntimeStartupState::RuntimeStartupState(const RuntimeStartupState& other)
    : Modules(other.Modules), Worlds(other.Worlds), ModulesById(other.ModulesById),
      WorldsByKey(other.WorldsByKey), _snapshot(true) {}

RuntimeStartupState::RuntimeStartupState(RuntimeStartupState&& other) noexcept
    : Modules(std::move(other.Modules)), Worlds(std::move(other.Worlds)),
      ModulesById(std::move(other.ModulesById)), WorldsByKey(std::move(other.WorldsByKey)),
      _snapshot(std::exchange(other._snapshot, true)),
      _preparation(std::exchange(other._preparation, nullptr)) {}

RuntimeStartupState& RuntimeStartupState::operator=(const RuntimeStartupState& other) {
    if (this == &other) return *this;
    RuntimeStartupState snapshot(other);
    return *this = std::move(snapshot);
}

RuntimeStartupState& RuntimeStartupState::operator=(RuntimeStartupState&& other) {
    if (this == &other) return *this;
    if (!_snapshot && !Empty())
        throw std::logic_error("Cannot overwrite unresolved runtime startup ownership.");
    Modules = std::move(other.Modules);
    Worlds = std::move(other.Worlds);
    ModulesById = std::move(other.ModulesById);
    WorldsByKey = std::move(other.WorldsByKey);
    _snapshot = std::exchange(other._snapshot, true);
    _preparation = std::exchange(other._preparation, nullptr);
    return *this;
}

RuntimeStartupComposer::RuntimeStartupComposer(
    ModuleManager& modules,
    WorldManager& worlds,
    EventLog& events, BudgetLedger* budget) noexcept
    : _modules(modules), _worlds(worlds), _events(events), _budget(budget) {}

Result<PreparedRuntimeStartup> RuntimeStartupComposer::Prepare(
    const RuntimeAssemblyPlan& input) try {
    auto storage = std::make_unique<PreparedRuntimeStartup::Implementation>();
    storage->Composer = this;
    storage->Configuration = input;
    const auto& configuration = storage->Configuration;
    auto& prepared = storage->Modules;
    prepared.reserve(configuration.Modules.size());
    std::unordered_map<std::string, std::size_t> indexes;
    for (const auto& module : configuration.Modules) {
        auto manifest = service::LoadModuleManifest(module.Manifest);
        if (!manifest) {
            return Result<PreparedRuntimeStartup>::Failure(manifest.GetError());
        }
        if (!indexes.emplace(manifest.Value().Id, prepared.size()).second) {
            return Result<PreparedRuntimeStartup>::Failure(
                "runtime_config.duplicate_module",
                "A runtime configuration lists the same module id more than once.");
        }
        prepared.push_back(PreparedModule{
            module, std::move(manifest).Value()});
    }

    auto& order = storage->Order;
    std::vector<std::uint8_t> marks(prepared.size(), 0);
    std::function<Result<void>(std::size_t)> visit = [&](std::size_t index) {
        if (marks[index] == 2) {
            return Result<void>::Success();
        }
        if (marks[index] == 1) {
            return Result<void>::Failure(
                "runtime_config.module_dependency_cycle",
                "The runtime module dependency graph contains a cycle.");
        }
        marks[index] = 1;
        for (const auto& dependency : prepared[index].Manifest.Dependencies) {
            const auto found = indexes.find(dependency.Id);
            if (found == indexes.end()) {
                return Result<void>::Failure(
                    "runtime_config.module_dependency_missing",
                    "A runtime module dependency is not listed in runtime.json.");
            }
            auto result = visit(found->second);
            if (!result) {
                return result;
            }
        }
        marks[index] = 2;
        order.push_back(index);
        return Result<void>::Success();
    };
    for (std::size_t index = 0; index < prepared.size(); ++index) {
        auto result = visit(index);
        if (!result) {
            return Result<PreparedRuntimeStartup>::Failure(result.GetError());
        }
    }

    auto& state = storage->ReservedState;
    state.Modules.reserve(order.size());
    state.Worlds.reserve(configuration.Worlds.size());
    state.ModulesById.reserve(prepared.size());
    for (const auto& module : prepared) {
        state.ModulesById.emplace(module.Manifest.Id, ModuleHandle{});
    }
    state.WorldsByKey.reserve(configuration.Worlds.size());
    for (const auto& world : configuration.Worlds) {
        if (!state.WorldsByKey.emplace(world.Key, WorldHandle{}).second) {
            return Result<PreparedRuntimeStartup>::Failure(
                "runtime_config.duplicate_world",
                "A runtime configuration lists the same World key more than once.");
        }
    }
    const auto validateInstall = [&](const auto& install) {
        for (const auto& id : install) {
            if (!state.ModulesById.contains(id)) return false;
        }
        return true;
    };
    if (!validateInstall(configuration.StaticInstall))
        return Result<PreparedRuntimeStartup>::Failure(
            "runtime_config.install_module_missing", "A static installation references an unlisted module.");
    for (const auto& world : configuration.Worlds) {
        if (!validateInstall(world.Install))
            return Result<PreparedRuntimeStartup>::Failure(
                "runtime_config.install_module_missing", "A World installation references an unlisted module.");
        std::unordered_set<TypeId> selectedCommands;
        for (const auto& key : world.SelectedOptionalCommands) {
            const auto id = MakeTypeId(key);
            if (key.empty() || id == 0 || !selectedCommands.insert(id).second)
                return Result<PreparedRuntimeStartup>::Failure(
                    "runtime_config.command_selection_invalid",
                    "A World optional Command selection requires unique non-empty stable keys.");
        }
        for (const auto& dependency : world.CommandPortDependencies) {
            if (dependency.FirstPort.empty() || dependency.SecondPort.empty() ||
                !state.ModulesById.contains(dependency.FirstModule) ||
                !state.ModulesById.contains(dependency.SecondModule) ||
                (dependency.ActivationModule != dependency.FirstModule &&
                 dependency.ActivationModule != dependency.SecondModule)) {
                return Result<PreparedRuntimeStartup>::Failure(
                    "runtime_config.command_port_dependency_invalid",
                    "A World Command Port dependency requires listed modules and named ports.");
            }
        }
    }
    return Result<PreparedRuntimeStartup>::Success(PreparedRuntimeStartup(std::move(storage)));
} catch (...) {
    return Result<PreparedRuntimeStartup>::Failure(
        "runtime.startup_ledger_allocation_failed",
        "Runtime startup could not prepare its input and complete ownership ledger.");
}

Result<void> RuntimeStartupComposer::LoadDefinitions(
    PreparedRuntimeStartup& prepared, RuntimeStartupState& state) try {
    auto* input = prepared._implementation.get();
    using Phase = PreparedRuntimeStartup::Implementation::Phase;
    if (!input || input->Composer != this || input->Stage != Phase::Prepared ||
        state._snapshot || !state.Empty())
        return Result<void>::Failure("runtime.startup_stage_invalid",
            "LoadDefinitions requires this Composer's unused preparation and an empty owning state.");
    state = std::move(input->ReservedState);
    state._preparation = input;
    input->State = &state;
    input->Stage = Phase::Loading; // failure is terminal; Shutdown retains cleanup authority.
    for (const auto index : input->Order) {
        const auto& module = input->Modules[index];
        auto moduleSlot = state.ModulesById.find(module.Manifest.Id);
        if (moduleSlot == state.ModulesById.end()) {
            return Result<void>::Failure(
                "runtime.startup_ledger_invalid",
                "Runtime startup lost a preallocated module ownership slot.");
        }
        auto loaded = _modules.LoadDefinitions(ModuleLoadRequest{
            module.Manifest.Id,
            {},
            input->Configuration.Storage.ModuleShadowRoot,
            abi::RuntimeModuleInterfaceId,
            abi::RuntimeModuleInterfaceVersion,
            static_cast<std::uint32_t>(sizeof(abi::RuntimeModuleDescriptor)),
            module.Configuration.Watch,
            module.Configuration.Manifest,
            module.Configuration.ImmutableSourceLease,
        });
        if (!loaded) {
            return Result<void>::Failure(loaded.GetError());
        }
        state.Modules.push_back(loaded.Value());
        moduleSlot->second = loaded.Value();
    }
    input->Stage = Phase::Loaded;
    return Result<void>::Success();
} catch (...) {
    return Result<void>::Failure("runtime.startup_load_failed",
        "Definition loading failed; acquired ownership remains in the startup state.");
}

Result<void> RuntimeStartupComposer::BindInstallations(
    PreparedRuntimeStartup& prepared, RuntimeStartupState& state,
    std::shared_ptr<const ResourceConfigurationAuthority> authority,
    std::uint32_t locationWaitMilliseconds) try {
    auto* input = prepared._implementation.get();
    using Phase = PreparedRuntimeStartup::Implementation::Phase;
    if (!input || input->Composer != this || input->Stage != Phase::Loaded ||
        input->State != &state || state._snapshot || state._preparation != input)
        return Result<void>::Failure("runtime.startup_stage_invalid",
            "BindInstallations requires the original successfully loaded state exactly once.");
    input->Stage = Phase::Binding;
    const auto& configuration = input->Configuration;
    const auto fail = [](const Error& error) {
        return Result<void>::Failure(error);
    };
    for (const auto& moduleId : configuration.StaticInstall) {
        const auto found = state.ModulesById.find(moduleId);
        if (found == state.ModulesById.end()) {
            return fail(Error{
                "runtime_config.install_module_missing",
                "A static installation references an unloaded module."});
        }
        auto installed = InstallStatic(_modules, _worlds, found->second, authority,
            _budget, locationWaitMilliseconds);
        if (!installed) {
            return fail(installed.GetError());
        }
    }

    for (const auto& worldConfiguration : configuration.Worlds) {
        if (!worldConfiguration.StartActive) continue;
        auto worldSlot = state.WorldsByKey.find(worldConfiguration.Key);
        if (worldSlot == state.WorldsByKey.end()) {
            return fail(Error{
                "runtime.startup_ledger_invalid",
                "Runtime startup lost a preallocated World ownership slot."});
        }
        std::vector<WorldCommandPortDependency> dependencies;
        dependencies.reserve(worldConfiguration.CommandPortDependencies.size());
        for (const auto& dependency : worldConfiguration.CommandPortDependencies) {
            dependencies.push_back(WorldCommandPortDependency{
                state.ModulesById.at(dependency.FirstModule),
                MakeTypeId(dependency.FirstPort),
                state.ModulesById.at(dependency.SecondModule),
                MakeTypeId(dependency.SecondPort),
                state.ModulesById.at(dependency.ActivationModule),
            });
        }
        std::unordered_set<TypeId> selectedCommands;
        for (const auto& key : worldConfiguration.SelectedOptionalCommands)
            selectedCommands.insert(MakeTypeId(key));
        auto world = _worlds.CreateWorld(
            worldConfiguration.Name,
            worldConfiguration.Validation,
            WorldModuleMode::Manual,
            std::move(dependencies),
            std::move(selectedCommands),worldConfiguration.Key);
        if (!world) {
            return fail(world.GetError());
        }
        state.Worlds.push_back(world.Value());
        worldSlot->second = world.Value();
        for (const auto& moduleId : worldConfiguration.Install) {
            const auto found = state.ModulesById.find(moduleId);
            if (found == state.ModulesById.end()) {
                return fail(Error{
                    "runtime_config.install_module_missing",
                    "A World installation references an unloaded module."});
            }
            auto installed = InstallIntoWorld(
                _modules, _worlds, found->second, world.Value(), authority,
                _budget, locationWaitMilliseconds);
            if (!installed) {
                return fail(installed.GetError());
            }
        }
    }

    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Load,
            KernelDiagnosticProducer(
                MakeTypeId("tye.runtime.startup_composer")),
            "runtime.startup_composed",
            "Runtime modules, Static installations, and Worlds were composed from runtime.json.",
            {});
    });
    input->Stage = Phase::Bound;
    return Result<void>::Success();
} catch (...) {
    return Result<void>::Failure("runtime.startup_bind_failed",
        "Installation failed; acquired ownership remains in the startup state.");
}

Result<RuntimeStartupState> RuntimeStartupComposer::Apply(
    const RuntimeAssemblyPlan& configuration, RuntimeStartupState* unresolved) {
    if (!unresolved || !unresolved->Empty() || unresolved->_snapshot)
        return Result<RuntimeStartupState>::Failure("runtime.startup_state_busy",
            "Apply requires an empty owning rollback destination before acquiring any handles.");
    auto prepared = Prepare(configuration);
    if (!prepared) return Result<RuntimeStartupState>::Failure(prepared.GetError());
    auto& state = *unresolved;
    auto applied = LoadDefinitions(prepared.Value(), state);
    if (applied) applied = BindInstallations(prepared.Value(), state);
    if (applied) return Result<RuntimeStartupState>::Success(std::move(state));
    const auto failure = applied.GetError();
    auto cleaned = Shutdown(state);
    if (!cleaned) return Result<RuntimeStartupState>::Failure(Error::Compose(
        "runtime.startup_rollback_blocked", {failure.Code(), ": ", failure.Message(),
        "; cleanup blocked: ", cleaned.GetError().Code(), ": ", cleaned.GetError().Message()}));
    return Result<RuntimeStartupState>::Failure(failure);
}

Result<void> RuntimeStartupComposer::ShutdownWorlds(
    RuntimeStartupState& state, std::uint64_t waitDeadlineNs) noexcept {
    if (state._snapshot) return Result<void>::Failure("runtime.startup_snapshot_read_only",
        "A copied startup snapshot has no cleanup authority.");
    state._preparation = nullptr;
    std::erase_if(state.WorldsByKey, [](const auto& item) { return !item.second.IsValid(); });
    std::optional<Error> failure;
    for (const auto world : state.Worlds) {
        if (!_worlds.IsActive(world)) {
            continue;
        }
        const auto* record = _worlds.Get(world);
        if (record != nullptr && record->State == WorldState::Destroying) {
            continue;
        }
        auto paused = _worlds.RequestPause(
            world,
            "runtime.shutdown",
            "Runtime shutdown is retiring the World.");
        if (!paused && !failure.has_value()) {
            failure = paused.GetError();
        }
    }
    _worlds.FinalizePauses();
    for (std::size_t index = state.Worlds.size(); index != 0; --index) {
        const auto world = state.Worlds[index - 1];
        if (_worlds.IsActive(world)) {
            auto destroyed = _worlds.DestroyWorldForRuntimeShutdown(world, waitDeadlineNs);
            if (!destroyed) {
                if (!failure.has_value()) failure = destroyed.GetError();
                continue;
            }
        }
        for (auto iterator = state.WorldsByKey.begin();
             iterator != state.WorldsByKey.end();) {
            if (iterator->second == world) {
                iterator = state.WorldsByKey.erase(iterator);
            } else {
                ++iterator;
            }
        }
        state.Worlds.erase(state.Worlds.begin() +
                           static_cast<std::ptrdiff_t>(index - 1));
    }
    return failure.has_value()
               ? Result<void>::Failure(failure->Code(), failure->Message())
               : Result<void>::Success();
}

Result<void> RuntimeStartupComposer::ShutdownStaticInstallations(
    RuntimeStartupState& state, std::uint64_t waitDeadlineNs) noexcept {
    if (state._snapshot) return Result<void>::Failure("runtime.startup_snapshot_read_only",
        "A copied startup snapshot has no cleanup authority.");
    state._preparation = nullptr;
    std::optional<Error> failure;
    for (std::size_t index = state.Modules.size(); index != 0; --index) {
        auto removed = _worlds.RemoveStaticModuleAtEpochBoundary(
            state.Modules[index - 1], waitDeadlineNs);
        if (!removed && !failure.has_value()) {
            failure = removed.GetError();
        }
    }
    return failure.has_value()
               ? Result<void>::Failure(failure->Code(), failure->Message())
               : Result<void>::Success();
}

Result<void> RuntimeStartupComposer::Shutdown(
    RuntimeStartupState& state, std::uint64_t waitDeadlineNs) noexcept {
    if (state._snapshot) return Result<void>::Failure("runtime.startup_snapshot_read_only",
        "A copied startup snapshot has no cleanup authority.");
    std::erase_if(state.ModulesById, [](const auto& item) { return !item.second.IsValid(); });
    auto worlds = ShutdownWorlds(state, waitDeadlineNs);
    if (!state.Worlds.empty()) return worlds;

    std::optional<Error> failure;
    for (std::size_t index = state.Modules.size(); index != 0; --index) {
        const auto module = state.Modules[index - 1];
        auto removed = _worlds.RemoveStaticModuleAtEpochBoundary(module, waitDeadlineNs);
        if (!removed) {
            if (!failure.has_value()) failure = removed.GetError();
            continue;
        }
        auto unloaded = _modules.ShutdownModuleAtEpochBoundary(module);
        if (!unloaded) {
            if (!failure.has_value()) failure = unloaded.GetError();
            continue;
        }
        for (auto iterator = state.ModulesById.begin();
             iterator != state.ModulesById.end();) {
            if (iterator->second == module) {
                iterator = state.ModulesById.erase(iterator);
            } else {
                ++iterator;
            }
        }
        state.Modules.erase(state.Modules.begin() +
                            static_cast<std::ptrdiff_t>(index - 1));
    }
    if (failure.has_value()) {
        return Result<void>::Failure(failure->Code(), failure->Message());
    }
    return worlds;
}

}  // namespace tye

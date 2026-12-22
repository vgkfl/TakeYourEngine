#ifndef TYE_ECS_SYSTEM_HOST_HPP
#define TYE_ECS_SYSTEM_HOST_HPP

#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#include <array>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tye::ecs {

inline constexpr TypeId SystemsCommandPort =
    MakeTypeId("tye.ecs.command.systems");
inline constexpr CheckPoint SystemsEntryCheckPoint =
    CheckPoint::Named("tye.ecs.systems.entry");
inline constexpr CheckPoint SystemsExitCheckPoint =
    CheckPoint::Named("tye.ecs.systems.exit");

class EcsRunContext final {
public:
    EcsRunContext(const EcsRunContext&) = delete;
    EcsRunContext& operator=(const EcsRunContext&) = delete;

    [[nodiscard]] const TyeEcsReadApiV1& Read() const noexcept {
        return _api.Read;
    }
    [[nodiscard]] const TyeEcsWriteApiV1& Write() const noexcept {
        return _api.Write;
    }
    [[nodiscard]] const TyeEcsQueryApiV1& Query() const noexcept {
        return _api.Query;
    }
    [[nodiscard]] const TyeEcsEntityRefApiV1& EntityRefs() const noexcept { return _api.EntityRefs; }
    [[nodiscard]] void* World() const noexcept { return _world; }

private:
    friend struct EcsSystemsCommand;

    explicit EcsRunContext(const EcsControlApi& api, void* world) noexcept
        : _api(api), _world(world) {}

    const EcsControlApi& _api;
    void* _world;
};

// Callbacks and State must belong to the same module generation as the Host.
// The Host's Command lifetime pins that generation through State destruction.
// A callback may only borrow EcsRunContext for the duration of Run.
struct EcsSystem final {
    TypeId Id = 0;
    std::string Name;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> State;
    CommandResult (*Run)(void*, const EcsRunContext&) = nullptr;
};

struct EcsSystemsCommand final {
    std::shared_ptr<const std::vector<EcsSystem>> Systems;
    ControlBinding<EcsControlApi> Ecs;

    explicit EcsSystemsCommand(
        std::shared_ptr<const std::vector<EcsSystem>> systems)
        : Systems(std::move(systems)) {}

    Result<void> Bind(CommandBindContext& context) {
        if (!Systems)
            return Result<void>::Failure(
                "ecs.systems_snapshot_missing",
                "An ECS systems Command requires a published snapshot.");
        auto& world = context.Get<WorldContext>();
        auto control = context.Write(world.Get<EcsControlApi>());
        if (!control)
            return Result<void>::Failure(control.GetError());
        Ecs = std::move(control).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            auto control = context.Write(Ecs);
            if (!control)
                return CommandResult::Fatal(control.GetError().Code(),
                                            control.GetError().Message());
            auto borrowed = std::move(control).Value();
            const auto& api = borrowed.Api();
            void* world = api.GetWorld ? api.GetWorld(borrowed.Instance()) : nullptr;
            if (!world)
                return CommandResult::Fatal(
                    "ecs.systems_world_missing",
                    "The bound ECS Control has no World instance.");
            EcsRunContext run(api, world);
            for (const auto& system : *Systems) {
                auto result = system.Run(system.State.get(), run);
                if (!result.Succeeded) return result;
            }
            return CommandResult::Success();
        } catch (...) {
            return CommandResult::AllScopesFailure(
                Severity::RecoverableError,
                "ecs.system_callback_failed",
                "An ECS system or its Control lease threw an exception.");
        }
    }
};

// A producer creates this Host once per World and connects it to the World
// graph. Publish replaces the ordered list as one candidate transaction; a
// running Command retains its own immutable snapshot until retirement.
class EcsSystemHost final : public WorldCommandSystemHost {
public:
    EcsSystemHost(std::string name, ModuleGenerationOwner owner)
        : WorldCommandSystemHost(std::move(name), owner) {
        if (!owner.IsValid())
            throw std::invalid_argument(
                "ECS SystemHost requires an exact module generation.");
    }

    Result<void> Publish(std::vector<EcsSystem> systems) {
        std::scoped_lock lock(_publishMutex);
        std::unordered_set<TypeId> ids;
        try {
            ids.reserve(systems.size());
            for (const auto& system : systems) {
                if (!system.Id || system.Name.empty() ||
                    system.Owner != OwnerGeneration() || !system.Run ||
                    !ids.insert(system.Id).second)
                    return Result<void>::Failure(
                        "ecs.system_registration_invalid",
                        "ECS systems require unique identities and same-generation callbacks.");
            }
            auto snapshot =
                std::make_shared<const std::vector<EcsSystem>>(std::move(systems));
            auto update = BeginUpdate();
            if (!_command.IsValid()) {
                const std::array exitAfter{SystemsEntryCheckPoint};
                auto entry = update.DeclareCheckPoint(
                    CheckPointSpec{.Point = SystemsEntryCheckPoint});
                if (!entry) return entry;
                auto exit = update.DeclareCheckPoint(
                    CheckPointSpec{.Point = SystemsExitCheckPoint,
                                   .After = exitAfter});
                if (!exit) return exit;
            }
            if (_command.IsValid()) {
                auto removed = update.Remove(_command);
                if (!removed) return removed;
            }
            auto command = update.Bind<EcsSystemsCommand>(
                CommandSpec{.Name = "Ecs.Systems",
                            .Before = {SystemsExitCheckPoint},
                            .After = {SystemsEntryCheckPoint}},
                std::move(snapshot));
            if (!command)
                return Result<void>::Failure(command.GetError());
            auto exported = update.Export(SystemsCommandPort, command.Value());
            if (!exported) return exported;
            auto committed = update.Commit();
            if (!committed) return committed;
            _command = command.Value();
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure(
                "ecs.system_registration_failed",
                "ECS could not prepare the ordered system snapshot.");
        }
    }

protected:
    Result<void> TranslateLocal(HostBuildContext& context,
                                Builder& output) const override {
        // The module-side ABI snapshot precedes loader pin injection. Its
        // public defer flag is not authority: Host capture must still supply
        // the real code owner and budget before materializing the plan.
        if (!context.CommandBindingsDeferredForAbiExport() &&
            !CodeLifetime())
            return Result<void>::Failure(
                "ecs.system_host_lifetime_missing",
                "The module loader must pin ECS system callback code before graph publication.");
        return WorldCommandSystemHost::TranslateLocal(context, output);
    }

private:
    std::mutex _publishMutex;
    CommandRef _command;
};

}  // namespace tye::ecs

#endif

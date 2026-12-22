#ifndef TYE_CORE_WORLD_MANAGER_CORE_STATIC_SYSTEM_HOST_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_STATIC_SYSTEM_HOST_HPP

// Internal kernel contract. This header is never installed for modules.

#include <stdexcept>
#include <string>
#include <utility>

#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Support/tye/world/WorldCommand.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldCommandAccessDomain.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>

namespace tye {

class StaticSystemHost final : public SchedulerSystemHost {
public:
    StaticSystemHost(
        std::string name,
        StaticContext context)
        : SchedulerSystemHost(
              std::move(name), ModuleHandle{}),
          _context(std::move(context)) {
        auto provided = ProvideContext<StaticContext>(_context);
        if (!provided) {
            throw std::runtime_error(std::string(provided.GetError().Message()));
        }
        RegisterInput<WorldCommand>(
            [](const CommandPackage<WorldCommand>& input,
               Builder& output,
               HostBuildContext&) -> Result<void> {
                return output.TransformFrom(
                    input,
                    [](const WorldCommand& source) {
                        if (!source.Scopes.Primary ||
                            !source.Scopes.Primary->IsValid()) {
                            return Result<SchedulerCommand>::Failure(
                                "world.command_scope_missing",
                                "A WorldCommand requires a primary World Scope before Static translation.");
                        }
                        SchedulerCommand command;
                        command.Name = source.Name;
                        command.Affinity = source.Affinity;
                        command.Scopes = source.Scopes;
                        command.Owner = source.Owner;
                        command.Instance = source.Instance;
                        command.Contexts = source.Contexts;
                        command.Invoke = source.Invoke;
                        return Result<SchedulerCommand>::Success(
                            std::move(command));
                    });
            });
    }

    [[nodiscard]] StaticContext& Context() noexcept { return _context; }
    [[nodiscard]] const StaticContext& Context() const noexcept {
        return _context;
    }
    [[nodiscard]] std::vector<ISystemHost*> PlanChildren() const {
        return Children();
    }

    Result<CommandPackage<SchedulerCommand>> BuildPlanChild(
        const ISystemHost& child,
        HostBuildContext& context) const {
        auto erased = BuildChildErased(child, context);
        if (!erased) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(erased.GetError());
        }
        const auto* commands = erased.Value().As<SchedulerCommand>();
        if (commands == nullptr) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(
                "world.static_plan_format_invalid",
                "StaticSystemHost did not produce SchedulerCommand output for a child plan unit.");
        }
        return Result<CommandPackage<SchedulerCommand>>::Success(*commands);
    }

    Result<CommandPackage<SchedulerCommand>> BuildCorePlan(
        HostBuildContext& context) const {
        auto erased = BuildLocalErased(context);
        if (!erased) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(erased.GetError());
        }
        const auto* commands = erased.Value().As<SchedulerCommand>();
        if (commands == nullptr) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(
                "world.static_core_plan_format_invalid",
                "StaticSystemHost did not produce SchedulerCommand output for its Core plan unit.");
        }
        return Result<CommandPackage<SchedulerCommand>>::Success(*commands);
    }

protected:
    Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const override {
        auto translated = SchedulerSystemHost::TranslateLocal(
            context, output);
        if (!translated) {
            return translated;
        }
        return ConsumeAccessDomains(output);
    }

    Result<void> FinalizeChildTranslation(
        HostBuildContext&,
        Builder& output) const override {
        return ConsumeAccessDomains(output);
    }

private:
    Result<void> ConsumeAccessDomains(Builder& output) const {
        auto verified = ValidateHostGrantDeclarations(output._package);
        if (!verified) return verified;
        auto grants = output.ConsumeAccessDomain(CanonicalAccessDomain, Id());
        if (!grants) return grants;
        auto resources = output.ConsumeAccessDomain(
            ResourceCommandAccessDomain, Id());
        if (!resources) {
            return resources;
        }
        auto controls = output.ConsumeAccessDomain(
            ControlCommandAccessDomain, Id());
        if (!controls) {
            return controls;
        }
        return output.ConsumeAccessDomain(
            WorldCommandAccessDomain, Id());
    }

    StaticContext _context;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_STATIC_SYSTEM_HOST_HPP

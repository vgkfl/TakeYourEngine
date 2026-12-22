#ifndef TYE_SCHEDULER_HOST_BUILD_CONTEXT_ACCESS_HPP
#define TYE_SCHEDULER_HOST_BUILD_CONTEXT_ACCESS_HPP

#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>

namespace tye::detail {

// The caller owns this declaration view for the complete synchronous build.
// It changes provider selection during Bind only, not token or runtime ownership.
class HostBuildContextAccess final {
public:
    static void SetControlDeclarations(HostBuildContext& context,
        const abi::ControlAccessHostApi* declarations) noexcept {
        context._controlDeclarations = declarations;
    }
    static const abi::ControlAccessHostApi* ControlDeclarations(
        const CommandBindContext& context) noexcept {
        return context._controlDeclarations;
    }
    static std::span<const ModuleGenerationOwner> Providers(const CommandBindContext& context) noexcept {
        return context._capabilityProviders;
    }
    static bool ProvidersSpecified(const CommandBindContext& context) noexcept {
        return context._capabilityProviderScopeSpecified;
    }
    static Result<void> DeclareCapabilityProvider(CommandBindContext& context,
        const CommandCapabilityDeclaration& value) {
        if (!context._binding || value.Command != context.Command() ||
            (ProvidersSpecified(context) &&
             std::find(Providers(context).begin(), Providers(context).end(), value.Provider) ==
                Providers(context).end()))
            return Result<void>::Failure("module.command_capability_scope_invalid",
                "The capability declaration must match the current command and provider scope.");
        return context._binding->DeclareCapability(value.Command, value.Capability,
            value.Provider, value.ContractRevision);
    }
    static Result<void> DeclareControlProvider(CommandBindContext& context, TypeId type,
        ModuleGenerationOwner owner, std::uint64_t hash) {
        if (!context._binding) return Result<void>::Failure("control.binding_unavailable", "Missing Host binding state.");
        return context._binding->DeclareControl(context.Command(), type, owner, hash);
    }
    static Result<void> DeclareVerifiedAccess(CommandBindContext& context, CommandAccessKey key,
        CommandAccessMode mode, std::string name, CommandAccessLayoutEvidence layout) {
        return context.DeclareHostVerifiedAccess(key, mode, std::move(name), std::move(layout));
    }
    static CommandBindContext OwnedInvocation(const CommandBindContext& source,
        std::shared_ptr<const CommandContextTable> contexts,
        std::span<const ModuleGenerationOwner> providers,
        const abi::ControlAccessHostApi* declarations) {
        CommandBindContext result(source._command, std::move(contexts),
            std::make_shared<CommandBindingState>(), source._owner, providers,
            source._capabilityProviderScopeSpecified);
        result._controlDeclarations = declarations;
        return result;
    }
    // Only the caller which observed physical completion may consume this
    // private recorder. Nothing from a timed-out invocation is published.
    static void PublishInvocation(CommandBindContext& destination, CommandBindContext& source) noexcept {
        *destination._binding = std::move(*source._binding);
        destination._contexts = std::move(source._contexts);
        destination._diagnostics = std::move(source._diagnostics);
    }
    static void SetFirstBindAuthority(HostBuildContext& context, const void* owner,
        bool (*owns)(const void*, const HostCommandRecord&) noexcept) noexcept {
        context._bindAuthority = owner;
        context._ownsFirstBind = owns;
    }
};

} // namespace tye::detail
#endif

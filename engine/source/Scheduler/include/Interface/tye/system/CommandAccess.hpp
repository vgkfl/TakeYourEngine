#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_ACCESS_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_ACCESS_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>

namespace tye {

class AccessRegistry;
class HostCommandAccessGrantSet;

enum class CommandAccessMode : std::uint8_t {
    Read,
    Write,
};

enum class AmbiguousAccessPolicy : std::uint8_t {
    Reject,
    StableSerialize,
};

inline constexpr TypeId ControlCommandAccessDomain =
    MakeTypeId("tye.control.command_access");

struct CommandAccessKey final {
    TypeId Domain = 0;
    std::uint64_t Provider = 0;
    std::uint64_t Object = 0;
    TypeId Type = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Domain != 0 && Provider != 0 && Object != 0;
    }

    friend constexpr bool operator==(
        const CommandAccessKey&,
        const CommandAccessKey&) = default;
};

using CommandAccessLayoutValidator = bool (*)(
    const void*, CommandAccessKey, std::uint64_t) noexcept;
using CommandAccessLayoutClaim = bool (*)(
    const void*, CommandAccessKey, std::uint64_t) noexcept;
using CommandAccessLayoutClaimRelease = void (*)(const void*) noexcept;

// Host-owned proof captured while a typed access token is bound. Generic
// access declarations leave this empty; ResourceManager accesses must provide
// a complete proof so publication can reject a stale Handle or schema layout.
struct CommandAccessLayoutEvidence final {
    std::uint64_t Revision = 0;
    const void* Context = nullptr;
    CommandAccessLayoutValidator Validate = nullptr;
    CommandAccessLayoutClaim TryClaim = nullptr;
    CommandAccessLayoutClaimRelease ReleaseClaim = nullptr;
    std::shared_ptr<const void> Lifetime;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Revision == 0 && Context == nullptr && Validate == nullptr &&
               TryClaim == nullptr && ReleaseClaim == nullptr && !Lifetime;
    }
    [[nodiscard]] bool IsValid() const noexcept {
        return Revision != 0 && Context != nullptr && Validate != nullptr &&
               TryClaim != nullptr && ReleaseClaim != nullptr &&
               static_cast<bool>(Lifetime);
    }

    friend bool operator==(
        const CommandAccessLayoutEvidence&,
        const CommandAccessLayoutEvidence&) = default;
};

struct CommandAccessDeclaration final {
    LogicalCommandId Command;
    CommandAccessKey Key;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::string DebugName;
    CommandAccessLayoutEvidence Layout;
};

struct CommandCapabilityDeclaration final {
    LogicalCommandId Command;
    TypeId Capability = 0;
    ModuleGenerationOwner Provider;
    std::uint64_t ContractRevision = 0;

    friend constexpr bool operator==(
        const CommandCapabilityDeclaration&,
        const CommandCapabilityDeclaration&) = default;
};

struct CommandControlDeclaration final {
    LogicalCommandId Command;
    TypeId Control = 0;
    ModuleGenerationOwner Provider;
    std::uint64_t ContractHash = 0;

    friend constexpr bool operator==(
        const CommandControlDeclaration&,
        const CommandControlDeclaration&) = default;
};

struct CommandBindingState final {
    std::vector<CommandAccessDeclaration> Accesses;
    std::vector<CommandCapabilityDeclaration> Capabilities;
    std::vector<CommandControlDeclaration> Controls;
    std::vector<SchedulerScopeId> Scopes;

    const std::shared_ptr<const HostCommandAccessGrantSet>& HostAccessGrants() const noexcept {
        return _hostAccessGrants;
    }

    Result<void> Declare(
        LogicalCommandId command,
        CommandAccessKey key,
        CommandAccessMode mode,
        std::string debugName,
        CommandAccessLayoutEvidence layout = {}) {
        if (!command.IsValid() || !key.IsValid()) {
            return Result<void>::Failure(
                "scheduler.invalid_command_access",
                "A command access requires a valid command and access key.");
        }
        if (!layout.IsEmpty() && !layout.IsValid()) {
            return Result<void>::Failure(
                "scheduler.command_access_layout_invalid",
                "A command access layout proof must provide a revision, context, and validator together.");
        }
        const auto existing = std::find_if(
            Accesses.begin(),
            Accesses.end(),
            [&](const auto& access) { return access.Key == key; });
        if (existing != Accesses.end()) {
            if (existing->Layout.IsValid() && layout.IsValid() &&
                existing->Layout != layout) {
                return Result<void>::Failure(
                    "scheduler.command_access_layout_conflict",
                    "One command declared conflicting layout proofs for the same access identity.");
            }
            if (!existing->Layout.IsValid() && layout.IsValid()) {
                existing->Layout = layout;
            }
            if (mode == CommandAccessMode::Write) {
                existing->Mode = mode;
            }
            return Result<void>::Success();
        }
        Accesses.push_back(CommandAccessDeclaration{
            command, key, mode, std::move(debugName), layout});
        return Result<void>::Success();
    }

    Result<void> DeclareCapability(
        LogicalCommandId command,
        TypeId capability,
        ModuleGenerationOwner provider,
        std::uint64_t contractRevision) {
        if (!command.IsValid() || capability == 0 || !provider.IsValid() ||
            contractRevision == 0) {
            return Result<void>::Failure(
                "scheduler.command_capability_binding_invalid",
                "A Command Capability binding requires exact command, provider, and contract identities.");
        }
        const auto existing = std::find_if(
            Capabilities.begin(), Capabilities.end(), [&](const auto& value) {
                return value.Command == command &&
                       value.Capability == capability;
            });
        const CommandCapabilityDeclaration declaration{
            command, capability, provider, contractRevision};
        if (existing != Capabilities.end()) {
            return *existing == declaration
                       ? Result<void>::Success()
                       : Result<void>::Failure(
                             "scheduler.command_capability_binding_conflict",
                             "One Command resolved the same Capability to conflicting providers.");
        }
        Capabilities.push_back(declaration);
        return Result<void>::Success();
    }

    Result<void> DeclareControl(
        LogicalCommandId command,
        TypeId control,
        ModuleGenerationOwner provider,
        std::uint64_t contractHash) {
        if (!command.IsValid() || control == 0 || !provider.IsValid() ||
            contractHash == 0) {
            return Result<void>::Failure(
                "scheduler.command_control_binding_invalid",
                "A typed Control binding requires exact command, provider, and contract identities.");
        }
        const auto existing = std::find_if(
            Controls.begin(), Controls.end(), [&](const auto& value) {
                return value.Command == command && value.Control == control;
            });
        const CommandControlDeclaration declaration{
            command, control, provider, contractHash};
        if (existing != Controls.end()) {
            return *existing == declaration
                       ? Result<void>::Success()
                       : Result<void>::Failure(
                             "scheduler.command_control_binding_conflict",
                             "One Command resolved the same typed Control to conflicting providers.");
        }
        Controls.push_back(declaration);
        return Result<void>::Success();
    }

    Result<void> AssociateScope(SchedulerScopeId scope) {
        if (!scope.IsValid()) {
            return Result<void>::Failure(
                "scheduler.invalid_command_scope",
                "A command cannot associate an invalid Scheduler Scope.");
        }
        if (std::find(Scopes.begin(), Scopes.end(), scope) == Scopes.end()) {
            Scopes.push_back(scope);
        }
        return Result<void>::Success();
    }

private:
    friend class AccessRegistry;
    std::shared_ptr<const HostCommandAccessGrantSet> _hostAccessGrants;
};

template <typename Provider>
struct CommandAccessTraits;

template <typename Token>
struct CommandAccessTokenTraits;

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_ACCESS_HPP

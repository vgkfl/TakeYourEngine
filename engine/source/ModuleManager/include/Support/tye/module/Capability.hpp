#ifndef TYE_CORE_MODULE_MANAGER_BASE_CAPABILITY_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_CAPABILITY_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <cstddef>
#include <concepts>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

template <typename Token>
struct CommandAccessTokenTraits;

struct CapabilityRequirement final {
    TypeId Capability = 0;
    std::uint32_t MinimumVersion = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
};

[[nodiscard]] constexpr std::uint64_t MakeCapabilityContractRevision(
    const CapabilityRequirement& requirement) noexcept {
    std::uint64_t revision = 1469598103934665603ull;
    const auto append = [&revision](std::uint64_t value) constexpr noexcept {
        revision ^= value;
        revision *= 1099511628211ull;
    };
    append(requirement.Capability);
    append(requirement.MinimumVersion);
    append(requirement.InterfaceSize);
    append(requirement.ContractHash);
    return revision == 0 ? 1 : revision;
}

struct CapabilityLeaseData final {
    std::shared_ptr<const void> Lifetime;
    const void* Interface = nullptr;
    ModuleGenerationOwner Owner;
    std::uint32_t Version = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t ContractRevision = 0;
};

template <typename T>
class CapabilityLease final {
public:
    CapabilityLease() noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return _interface != nullptr && static_cast<bool>(_lifetime);
    }
    [[nodiscard]] const T* Get() const noexcept { return _interface; }
    [[nodiscard]] const T* operator->() const noexcept { return _interface; }
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept {
        return _owner;
    }
    [[nodiscard]] std::uint32_t Version() const noexcept { return _version; }
    [[nodiscard]] std::uint64_t ContractRevision() const noexcept {
        return _contractRevision;
    }

private:
    friend class CapabilityContext;

    explicit CapabilityLease(CapabilityLeaseData data) noexcept
        : _lifetime(std::move(data.Lifetime)),
          _interface(static_cast<const T*>(data.Interface)),
          _owner(data.Owner),
          _version(data.Version),
          _contractRevision(data.ContractRevision) {}

    std::shared_ptr<const void> _lifetime;
    const T* _interface = nullptr;
    ModuleGenerationOwner _owner;
    std::uint32_t _version = 0;
    std::uint64_t _contractRevision = 0;
};

struct CapabilityResolver final {
    void* Context = nullptr;
    Result<CapabilityLeaseData> (*Acquire)(
        void*, const CapabilityRequirement&) = nullptr;
    std::shared_ptr<const void> Lifetime;
    Result<CapabilityLeaseData> (*AcquireForOwner)(
        void*, const CapabilityRequirement&, ModuleGenerationOwner) = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return Context != nullptr && Acquire != nullptr &&
               static_cast<bool>(Lifetime);
    }
};

template <typename T>
concept CapabilityInterface = requires {
    { T::TyeCapabilityId } -> std::convertible_to<TypeId>;
    { T::TyeCapabilityVersion } -> std::convertible_to<std::uint32_t>;
    { T::TyeCapabilityContractHash } -> std::convertible_to<std::uint64_t>;
};

class CapabilityContext;
class CommandBindContext;

template <CapabilityInterface T>
class CapabilityRead final {
public:
    CapabilityRead() noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept {
        return _command.IsValid() && static_cast<bool>(_lease);
    }

    [[nodiscard]] ModuleGenerationOwner ProviderOwner() const noexcept {
        return _lease.Owner();
    }
    [[nodiscard]] std::uint64_t ContractRevision() const noexcept {
        return _lease.ContractRevision();
    }

private:
    friend class CapabilityContext;
    template <typename>
    friend struct CommandAccessTokenTraits;

    CapabilityRead(
        LogicalCommandId command,
        CapabilityLease<T> lease) noexcept
        : _command(command), _lease(std::move(lease)) {}

    LogicalCommandId _command;
    CapabilityLease<T> _lease;
};

class CapabilityContext final {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.module.capability_context";

    CapabilityContext() noexcept = default;
    explicit CapabilityContext(CapabilityResolver resolver) noexcept
        : _resolver(std::move(resolver)) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return _resolver.IsValid();
    }

    Result<CapabilityLeaseData> AcquireData(
        const CapabilityRequirement& requirement) const {
        if (!IsValid()) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_context_unavailable",
                "The capability resolver is unavailable.");
        }
        return _resolver.Acquire(_resolver.Context, requirement);
    }

    Result<CapabilityLeaseData> AcquireDataForOwner(
        const CapabilityRequirement& requirement,
        ModuleGenerationOwner owner) const {
        if (!IsValid() || _resolver.AcquireForOwner == nullptr) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_owner_resolution_unavailable",
                "The capability resolver cannot resolve an exact provider owner.");
        }
        auto acquired = _resolver.AcquireForOwner(
            _resolver.Context, requirement, owner);
        if (acquired && acquired.Value().Owner != owner) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_acquire_invalid",
                "The capability resolver returned a different provider generation.");
        }
        return acquired;
    }

    template <CapabilityInterface T>
    Result<CapabilityLease<T>> Acquire() const {
        if (!IsValid()) {
            return Result<CapabilityLease<T>>::Failure(
                "module.capability_context_unavailable",
                "The capability resolver is unavailable.");
        }
        const CapabilityRequirement requirement{
            static_cast<TypeId>(T::TyeCapabilityId),
            static_cast<std::uint32_t>(T::TyeCapabilityVersion),
            static_cast<std::uint32_t>(sizeof(T)),
            static_cast<std::uint64_t>(T::TyeCapabilityContractHash),
        };
        auto lease = _resolver.Acquire(_resolver.Context, requirement);
        if (!lease) {
            return Result<CapabilityLease<T>>::Failure(lease.GetError());
        }
        return Result<CapabilityLease<T>>::Success(
            CapabilityLease<T>(std::move(lease).Value()));
    }

private:
    friend class CommandBindContext;

    template <CapabilityInterface T>
    Result<CapabilityRead<T>> BindForCommand(
        LogicalCommandId command,
        std::span<const ModuleGenerationOwner> providerScope,
        bool providerScopeSpecified = false) const {
        if (!command.IsValid() || !IsValid()) {
            return Result<CapabilityRead<T>>::Failure(
                "module.capability_context_unavailable",
                "A command requires an active capability context.");
        }
        auto lease = AcquireForBinding<T>(
            providerScope, providerScopeSpecified);
        if (!lease) {
            return Result<CapabilityRead<T>>::Failure(lease.GetError());
        }
        return Result<CapabilityRead<T>>::Success(
            CapabilityRead<T>(command, std::move(lease).Value()));
    }

    template <CapabilityInterface T>
    Result<CapabilityLease<T>> AcquireForBinding(
        std::span<const ModuleGenerationOwner> providerScope,
        bool providerScopeSpecified) const {
        const CapabilityRequirement requirement{
            static_cast<TypeId>(T::TyeCapabilityId),
            static_cast<std::uint32_t>(T::TyeCapabilityVersion),
            static_cast<std::uint32_t>(sizeof(T)),
            static_cast<std::uint64_t>(T::TyeCapabilityContractHash),
        };
        auto lease = AcquireForBinding(requirement, providerScope, providerScopeSpecified);
        if (!lease) return Result<CapabilityLease<T>>::Failure(lease.GetError());
        return Result<CapabilityLease<T>>::Success(CapabilityLease<T>(std::move(lease).Value()));
    }

    Result<CapabilityLeaseData> AcquireForBinding(
        const CapabilityRequirement& requirement,
        std::span<const ModuleGenerationOwner> providerScope,
        bool providerScopeSpecified) const {
        using Output = Result<CapabilityLeaseData>;
        if (providerScope.empty() && !providerScopeSpecified) return AcquireData(requirement);
        if (providerScope.empty()) {
            return Output::Failure(
                "module.capability_not_provided_in_scope",
                "The Command plan scope contains no Capability provider generation.");
        }
        if (_resolver.AcquireForOwner == nullptr) {
            return Output::Failure(
                "module.capability_owner_resolution_unavailable",
                "A scoped Command requires exact Capability provider resolution.");
        }
        CapabilityLeaseData selected;
        bool found = false;
        for (const auto owner : providerScope) {
            if (!owner.IsValid()) {
                return Output::Failure(
                    "module.capability_provider_scope_invalid",
                    "A scoped Command contains an invalid Capability provider owner.");
            }
            auto lease = AcquireDataForOwner(requirement, owner);
            if (!lease) {
                if (lease.GetError().Code() ==
                    "module.capability_not_provided_by_generation") {
                    continue;
                }
                return Output::Failure(lease.GetError());
            }
            if (found) {
                return Output::Failure(
                    "module.capability_provider_ambiguous",
                    "More than one generation in the Command scope provides the requested Capability.");
            }
            selected = std::move(lease).Value();
            found = true;
        }
        if (!found) {
            return Output::Failure(
                "module.capability_not_provided_in_scope",
                "No exact provider generation in the Command scope provides the requested Capability.");
        }
        return Output::Success(std::move(selected));
    }

    CapabilityResolver _resolver;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_CAPABILITY_HPP

#ifndef TYE_CORE_RESOURCE_RESOURCE_HOST_API_PROVIDER_HPP
#define TYE_CORE_RESOURCE_RESOURCE_HOST_API_PROVIDER_HPP

// Narrow internal contract used by ModuleManager. This header is never
// installed for runtime modules.

#include <cstddef>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceIdentity.hpp>
#include <common/include/coreOnly/tye/common/HostBorrowIdentity.hpp>

namespace tye {

// Host-only evidence. Registration stores a weak ticket, never a generation
// pin. Snapshot use protects callback-table storage; Object and Callback uses
// additionally prevent module-instance migration. No module chooses its owner.
enum class ResourceCodeUse : std::uint8_t { Snapshot, Object, Callback };

struct ResourceCodeOwnerTicket final {
    using AcquireCallback = Result<std::shared_ptr<const void>> (*)(
        const std::shared_ptr<void>&, ModuleGenerationOwner, ResourceCodeUse, const std::weak_ptr<void>&);
    std::weak_ptr<void> Gate;
    ModuleGenerationOwner Owner;
    AcquireCallback Acquire = nullptr;
    std::weak_ptr<void> CandidateAdmission;

    [[nodiscard]] Result<std::shared_ptr<const void>> Pin(ResourceCodeUse use) const {
        auto gate = Gate.lock();
        if (!gate || !Acquire || !Owner.IsValid()) {
            return Result<std::shared_ptr<const void>>::Failure(
                "resource.codec_owner_unavailable", "The codec owner is no longer available.");
        }
        return Acquire(gate, Owner, use, CandidateAdmission);
    }
};

struct ResourceCodecRegistrationInvocation final {
    abi::ResourceHostApi TrustedResources{};
    ResourceCodeOwnerTicket Owner;
    std::string ModuleId;
    TyeAbiHostExtensionQueryApi Fallback{};
};
TyeAbiHostExtensionQueryApi MakeResourceCodecRegistrationQuery(
    ResourceCodecRegistrationInvocation&) noexcept;

enum class ResourceReloadCommitStatus : std::uint8_t {
    Committed,
    Busy,
    Invalid,
};

enum class ResourceOwnerCleanupBlocker : std::uint8_t {
    None,
    ProviderUnavailable,
    ActiveHostCalls,
    ReloadReservation,
    LayoutPublication,
    MembershipInvariant,
    RegistryInvariant,
    Exception,
};

struct ResourceOwnerCleanupReport final {
    std::size_t ReleasedResources = 0;
    std::size_t ReleasedBindings = 0;
    std::size_t RemainingResources = 0;
    std::size_t RemainingBindings = 0;
    ResourceSlotHandle FirstBlockedResource;
    ResourceOwnerCleanupBlocker Blocker =
        ResourceOwnerCleanupBlocker::None;

    [[nodiscard]] bool Complete() const noexcept {
        return Blocker == ResourceOwnerCleanupBlocker::None &&
               RemainingResources == 0 && RemainingBindings == 0;
    }
};

struct ResourceHostApiBinding final {
    using BeginCleanupCallback = void (*)(void*) noexcept;
    using SealCleanupCallback = bool (*)(void*) noexcept;
    using CleanupCallback = ResourceOwnerCleanupReport (*)(
        void*, ModuleGenerationOwner) noexcept;
    using CloseCallback = void (*)(void*) noexcept;

    abi::ResourceHostApi Api{};
    std::shared_ptr<void> ContextLifetime;
    BeginCleanupCallback BeginCleanup = nullptr;
    SealCleanupCallback SealCleanup = nullptr;
    CleanupCallback CleanupOwner = nullptr;
    CloseCallback Close = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept {
        return Api.Context != nullptr && ContextLifetime != nullptr &&
               BeginCleanup != nullptr && CleanupOwner != nullptr &&
               SealCleanup != nullptr && Close != nullptr;
    }

    void BeginOwnerCleanup() const noexcept {
        if (*this) BeginCleanup(ContextLifetime.get());
    }
    [[nodiscard]] bool TrySealOwnerCleanup() const noexcept {
        return *this && SealCleanup(ContextLifetime.get());
    }
    [[nodiscard]] ResourceOwnerCleanupReport ReleaseOwnerResources(
        ModuleGenerationOwner owner) const noexcept {
        if (!*this) {
            return ResourceOwnerCleanupReport{
                .RemainingResources = 1,
                .Blocker =
                    ResourceOwnerCleanupBlocker::ProviderUnavailable};
        }
        return CleanupOwner(ContextLifetime.get(), owner);
    }
    void CloseOwnerHost() const noexcept {
        if (*this) Close(ContextLifetime.get());
    }
};

class ResourceReloadHostTransaction {
public:
    virtual ~ResourceReloadHostTransaction() = default;

    ResourceReloadHostTransaction(const ResourceReloadHostTransaction&) = delete;
    ResourceReloadHostTransaction& operator=(
        const ResourceReloadHostTransaction&) = delete;

    [[nodiscard]] virtual const ResourceHostApiBinding& HostApi()
        const noexcept = 0;

    virtual Result<ResourceSlotHandle> AllocateUntyped(TypeId type) = 0;
    virtual Result<void> ReleaseUntyped(
        TypeId type,
        ResourceSlotHandle handle) = 0;
    virtual Result<void> RetainUntyped(
        TypeId type,
        ResourceSlotHandle handle) = 0;
    virtual Result<void> StageBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        std::uint64_t token) = 0;
    virtual Result<void> RollbackStagedBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle) = 0;
    [[nodiscard]] virtual bool IsActiveUntyped(
        TypeId type,
        ResourceSlotHandle handle) const noexcept = 0;
    virtual Result<Revision> GetRevisionUntyped(
        TypeId type,
        ResourceSlotHandle handle) const = 0;
    virtual Result<std::optional<ResourceBinding>> ReadBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle) const = 0;

    virtual Result<void> Preflight() = 0;
    // Host-only preparation; candidate authority must name the actual module
    // transaction. No codec callback is run by CommitAtEpochBoundary.
    virtual Result<void> PrepareCodecs(const ResourceCodeOwnerTicket&) = 0;
    virtual bool DiscardPreparedCodecs() noexcept = 0;
    virtual bool RetireCodecVersions() noexcept = 0;
    [[nodiscard]] virtual ResourceReloadCommitStatus
    CommitAtEpochBoundary() noexcept = 0;
    [[nodiscard]] virtual ResourceOwnerCleanupReport Rollback() noexcept = 0;

protected:
    ResourceReloadHostTransaction() = default;
};

struct ResourceHostProviderBinding final {
    using CreateCallback = Result<ResourceHostApiBinding> (*)(
        void*, ModuleGenerationOwner);
    using BeginReloadCallback =
        Result<std::shared_ptr<ResourceReloadHostTransaction>> (*)(
            void*, ModuleGenerationOwner, ModuleGenerationOwner);
    using CleanupCallback = ResourceOwnerCleanupReport (*)(
        void*, ModuleGenerationOwner) noexcept;

    std::shared_ptr<void> ContextLifetime;
    CreateCallback Create = nullptr;
    BeginReloadCallback BeginReload = nullptr;
    CleanupCallback CleanupOwner = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept {
        return ContextLifetime != nullptr && Create != nullptr &&
               BeginReload != nullptr && CleanupOwner != nullptr;
    }
};

class ResourceHostApiProvider {
public:
    virtual ~ResourceHostApiProvider() = default;

    ResourceHostApiProvider(const ResourceHostApiProvider&) = delete;
    ResourceHostApiProvider& operator=(const ResourceHostApiProvider&) = delete;

    virtual Result<ResourceHostApiBinding> CreateResourceHostApi(
        ModuleGenerationOwner owner) = 0;
    virtual Result<std::shared_ptr<ResourceReloadHostTransaction>> BeginReload(
        ModuleGenerationOwner previousOwner,
        ModuleGenerationOwner candidateOwner) = 0;
    [[nodiscard]] virtual ResourceOwnerCleanupReport ReleaseOwnerResources(
        ModuleGenerationOwner owner) noexcept = 0;
    [[nodiscard]] virtual ResourceHostProviderBinding BindProvider()
        noexcept = 0;

protected:
    ResourceHostApiProvider() = default;
};

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_RESOURCE_HOST_API_PROVIDER_HPP

#ifndef TYE_CORE_MODULE_MANAGER_MODULE_LIFECYCLE_TEST_HOOKS_HPP
#define TYE_CORE_MODULE_MANAGER_MODULE_LIFECYCLE_TEST_HOOKS_HPP

// Internal test contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <memory>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

namespace tye {

class ModuleChangeCandidate;
class ModuleManager;

enum class ModuleReloadCommitStatus : std::uint8_t;

namespace module_manager_test {
// Idle control-owner, forward-only original snapshot revision injection.
bool SeedCapabilityRevisionForTest(ModuleManager&, std::uint64_t);
// Default-null observation of the original process shadow-cache mutex.
void SetShadowCacheMutexHook(void (*hook)(const void*)) noexcept;
enum class ModuleMutex : std::uint8_t { CleanupRegistry, Lifecycle };
// Original Host mutex identity/mode. Default null; isolated facility probes
// only, never a module callback or a replacement lock/registry.
using ModuleMutexHook = void (*)(ModuleMutex, const void*, bool tryOnly);
void SetModuleMutexHook(ModuleMutexHook hook) noexcept;

enum class RetirementKind : std::uint8_t {
    Reload,
    Unload,
};

enum class LifecycleIdentity : std::uint8_t { Change, UnloadPreflight, Retirement };
bool SetNextLifecycleIdentityForTest(ModuleManager& manager, ModuleHandle module,
                                     LifecycleIdentity kind, std::uint64_t next) noexcept;

using RetirementClaimHook = void (*)(RetirementKind) noexcept;
using RetainedCleanupClaimHook = void (*)(
    std::size_t slot,
    std::uint64_t generation) noexcept;
using ModuleDestroyHook = void (*)(ModuleGenerationOwner owner) noexcept;
// Weak value identity only; observing must not retain the generation/services.
using ServicesLifetimeHook = void (*)(ModuleGenerationOwner, std::uint64_t,
    const std::weak_ptr<const void>&) noexcept;
using LifecycleWakeRebindWaitHook = void (*)() noexcept;
enum class SourceObservationStage : std::uint8_t { Captured, Hashed, Read };
using SourceObservationHook = void (*)(ModuleHandle, SourceObservationStage) noexcept;
void SetSourceObservationHook(SourceObservationHook hook) noexcept;

struct RetainedModuleCleanupSnapshot final {
    std::size_t Capacity = 0;
    std::size_t Reserved = 0;
    std::size_t Resident = 0;
    std::size_t Retained = 0;
    std::size_t Reaped = 0;
    std::size_t CapacityFailures = 0;
    std::size_t WorkerStarts = 0;
    std::size_t PumpPasses = 0;
    std::size_t Claimed = 0;
    bool WorkerRunning = false;
    bool ProcessStopping = false;
};

void SetRetirementClaimHook(RetirementClaimHook hook) noexcept;
void SetRetainedCleanupClaimHook(RetainedCleanupClaimHook hook) noexcept;
void SetModuleDestroyHook(ModuleDestroyHook hook) noexcept;
void SetServicesLifetimeHook(ServicesLifetimeHook hook) noexcept;
void SetLifecycleWakeRebindWaitHook(
    LifecycleWakeRebindWaitHook hook) noexcept;

ModuleReloadCommitStatus LastReloadCommitStatus(
    const ModuleChangeCandidate& candidate) noexcept;

[[nodiscard]] RetainedModuleCleanupSnapshot
RetainedModuleCleanupSnapshotForTesting() noexcept;
void NotifyRetainedModuleCleanupForTesting() noexcept;
// Bounded-slot probes use the production reservation and RAII release paths.
[[nodiscard]] std::shared_ptr<void> ReserveCleanupSlotForTesting();
bool SetFreeCleanupSlotGenerationForTesting(std::size_t slot, std::uint64_t generation) noexcept;
bool TransferCleanupSlotForTesting(const std::shared_ptr<void>& reservation,
                                  const std::shared_ptr<void>& state,
                                  bool (*reap)(const std::shared_ptr<void>&) noexcept) noexcept;

[[nodiscard]] std::shared_ptr<const void>
RetainInstalledGenerationForTesting(
    const ModuleManager& manager,
    ModuleHandle module);

bool SetNextCodeGenerationForTest(
    ModuleManager& manager,
    ModuleHandle module,
    std::uint64_t nextGeneration) noexcept;

}  // namespace module_manager_test

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_MODULE_LIFECYCLE_TEST_HOOKS_HPP

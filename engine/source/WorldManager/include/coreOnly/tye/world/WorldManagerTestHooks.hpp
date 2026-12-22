#pragma once

#include <cstddef>
#include <memory>

#include <ModuleManager/include/coreOnly/tye/module/ModuleBinaryApi.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <span>

namespace tye { class BudgetLedger; class AccessProviderSession; class WorldChangeCandidate; class LocationObjectConstruction; class WorldManager; struct AccessBackingHandle; }

namespace tye::world_test {

// Passive observation of original preparation storage; no strong owner retained.
struct CandidateStorageAccess {
    struct Observation { const void* State; std::uint64_t Reservation; };
    static Observation Capture(const WorldChangeCandidate&) noexcept;
    struct PreparationObservation {
        const void* Storage;
        std::uint64_t Reservation;
        std::weak_ptr<const void> Owner;
    };
    static PreparationObservation CapturePreparation(const WorldChangeCandidate&) noexcept;
};
// Only observes the original snapshot owner, allocation and reservation.
struct StateCaptureStorageAccess {
    struct Observation {
        const void* Storage;
        std::uint64_t Reservation;
        std::weak_ptr<const void> Owner;
    };
    static Observation Capture(const WorldManager::OwnedStateSnapshot&) noexcept;
};
struct QuiesceStorageAccess {
    using Observation = StateCaptureStorageAccess::Observation;
    static Observation Capture(const WorldQuiesceTransaction&, bool target) noexcept;
};
struct AccessStorageAccess {
    using Observation = StateCaptureStorageAccess::Observation;
    static Observation Capture(const AccessRegistry&, bool publicationOwner) noexcept;
    static Observation CaptureSession(const std::shared_ptr<AccessProviderSession>&) noexcept;
    static Observation CaptureRoot(const AccessRegistry&, const AccessBackingHandle&) noexcept;
    static Observation CaptureGrant(const std::shared_ptr<const void>&) noexcept;
    static Observation CaptureGrantSet(const std::shared_ptr<const HostCommandAccessGrantSet>&, bool entries) noexcept;
    using NativeStorageHook = void (*)(const void*, std::uint64_t, std::weak_ptr<const void>) noexcept;
    static void SetNativeStoragePreparedHook(NativeStorageHook) noexcept;
};
// Passive exact original object allocation/reservation observation.
struct LocationStorageAccess {
    struct Observation { const void* Storage; std::uint64_t Reservation; };
    static Observation Capture(const LocationObjectConstruction&) noexcept;
    static Observation CaptureController(const LocationObjectConstruction&) noexcept;
    static Observation CaptureIndex(const WorldManager&) noexcept;
};

using HostPortHook = void (*)() noexcept;
using CapabilityNodeHook = void (*)(const void*, std::uint64_t) noexcept;
// Passive original prepared map node observation, before Commit/publication.
void SetCapabilityNodePreparedHook(CapabilityNodeHook hook) noexcept;
// Inspect the actual Object Host bridge while its callback context is valid.
std::shared_ptr<AccessProviderSession> AccessSessionFromHost(
    const TyeAbiObjectHostContext& host) noexcept;

void SetHostPortMutationLockedHook(HostPortHook hook) noexcept;
void SetHostPortSealAttemptHook(HostPortHook hook) noexcept;
// Finite exception-path proof after units are assembled, before snapshot Finish.
void SetPlanSnapshotFinishFailure(bool fail) noexcept;
// Isolated exhaustion probes may only advance a live original owner counter.
bool SeedNextScopeProviderIdentityForTesting(std::uint64_t next) noexcept;
// Finite boundary proof through the production allocator/encoder, no live token injection.
TyeAbiOpaqueHandle TakeControlIdentityForTesting(std::uint64_t& next, std::uint64_t provider) noexcept;
// Calls the same full-edge append helper used by World snapshot construction.
Result<void> AppendHostPortEdgesForTesting(std::vector<CommandPackageEdge>& edges,
    std::span<const CommandPackageEdge> pending, BudgetLedger* budget = nullptr);

struct CAbiResourceBridgeProbe final {
    std::shared_ptr<void> Lifetime;
    const TyeAbiObjectHostContext* Host = nullptr;
};

[[nodiscard]] CAbiResourceBridgeProbe MakeCAbiResourceBridgeProbe(
    ModuleGenerationOwner owner,
    WorldHandle world,
    abi::ResourceHostApi resources) noexcept;
void BeginCAbiResourceBridgeRetirement(
    const std::shared_ptr<void>& lifetime) noexcept;
[[nodiscard]] std::size_t CAbiResourceBridgeMintCount(
    const std::shared_ptr<void>& lifetime) noexcept;

}  // namespace tye::world_test

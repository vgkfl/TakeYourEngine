#pragma once

// Private to this owner; state layout and ownership are unchanged.
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstddef>
#include <exception>
#include <memory>
#include <cstring>
#include <new>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <ModuleManager/include/coreOnly/tye/module/ModuleBinaryApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include <common/include/coreOnly/tye/common/DiagnosticBridge.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SystemHostTopologyTransaction.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/HostBuildContextAccess.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include <WorldManager/include/coreOnly/tye/world/OwnedSourceSnapshot.hpp>
#include "WorldCAbiCommandPrivate.hpp"
#include "WorldObjectHostPrivate.hpp"
#include "WorldSourcePlanPrivate.hpp"
#include "WorldLocationObjectPrivate.hpp"
#include "WorldHostPortPrivate.hpp"


namespace tye::worldmanager_detail {
extern std::atomic<std::uint64_t> NextWorldScopeProviderId;
} // namespace tye::worldmanager_detail
namespace tye {
using namespace worldmanager_detail;
} // namespace tye
namespace tye::worldmanager_detail {
extern std::atomic<std::uint32_t> NextLauncherBindingIndex;

extern std::atomic<bool> PlanSnapshotFinishFailureForTesting;

Result<std::shared_ptr<LocationPreparationInputs>> MakeLocationPreparationInputs(
    const std::shared_ptr<LocationDirectory>& directory, std::uint64_t deadlineNs);

Result<void> AppendHostPortEdges(std::vector<CommandPackageEdge>& edges,
                                std::span<const CommandPackageEdge> pending,
                                BudgetLedger* budget, BudgetScopeOwner owner);

WorldHandle DecodeWorldScope(SchedulerScopeId scope) noexcept;

void SetModuleError(
    abi::ModuleError* error,
    const char* code,
    const char* message) noexcept;

std::uint64_t TakeControlIdentity(std::uint64_t& next) noexcept;

std::uint64_t AsyncFeatureMask(
    const AsyncCapabilitySnapshot& capability) noexcept;

AsyncRuntimeGrant MakeRuntimeAsyncGrant(
    ModuleGenerationOwner owner,
    AsyncScopeIdentity scope,
    const AsyncCapabilitySnapshot& capability) noexcept;
} // namespace tye::worldmanager_detail
namespace tye::world_test {
TyeAbiOpaqueHandle TakeControlIdentityForTesting(std::uint64_t& next, std::uint64_t provider) noexcept;

std::shared_ptr<AccessProviderSession> AccessSessionFromHost(
    const TyeAbiObjectHostContext& host) noexcept;

CAbiResourceBridgeProbe MakeCAbiResourceBridgeProbe(
    ModuleGenerationOwner owner,
    WorldHandle world,
    abi::ResourceHostApi resources) noexcept;

void BeginCAbiResourceBridgeRetirement(
    const std::shared_ptr<void>& lifetime) noexcept;

std::size_t CAbiResourceBridgeMintCount(
    const std::shared_ptr<void>& lifetime) noexcept;
} // namespace tye::world_test
namespace tye::worldmanager_detail {
TyeAbiObjectHostContext MakeCAbiObjectHostContext(
    ModuleGenerationOwner owner,
    WorldHandle world,
    DiagnosticBridge* diagnostics) noexcept;

std::uint64_t EncodeIdentity(std::uint32_t index, std::uint32_t generation);

Result<void> ValidateScopedGenerationIsolationUnits(
    PlanUnitId targetId,
    ModuleHandle module,
    std::span<const std::shared_ptr<const RuntimePlanUnit>> units);

bool IsNativeCAbiDescriptor(
    const ControlDescriptorSnapshot& descriptor) noexcept;

bool IsNativeCAbiDescriptor(
    const SystemDescriptorSnapshot& descriptor) noexcept;

bool IsNativeCAbiDescriptor(
    const LauncherDescriptorSnapshot& descriptor) noexcept;

// The caller owns candidate admission and ordering. Keep the reader and the
// original shared object alive for the complete synchronous lifecycle callback.
// Missing Control state is different from an existing, empty state record.
template<class Descriptor>
Result<void> RestoreCandidateObject(const Descriptor& descriptor,
    const std::shared_ptr<void>& object, const std::vector<std::uint8_t>* state) {
    constexpr bool control = std::is_same_v<Descriptor, ControlDescriptorSnapshot>;
    constexpr bool launcher = std::is_same_v<Descriptor, LauncherDescriptorSnapshot>;
    if constexpr (control) { if (!state) return Result<void>::Success(); }
    const auto* data = !state || state->empty() ? nullptr : state->data();
    const auto size = state ? state->size() : 0;
    std::string code, message;
    if (IsNativeCAbiDescriptor(descriptor)) {
        const TyeAbiStateReader reader{data, static_cast<std::uint64_t>(size)};
        TyeAbiModuleError error{};
        if (descriptor.CAbiLifecycle.Restore(descriptor.CAbiLifecycle.Context,
                object.get(), &reader, &error) != 0) return Result<void>::Success();
        code = ReadModuleText(error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        message = ReadModuleText(error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        if constexpr (launcher) {
            if (code.empty()) code = "launcher.c_state_restore_failed";
            if (message.empty()) message = "A C ABI Launcher rejected state restore.";
        }
    } else {
        using Reader = std::conditional_t<std::is_same_v<Descriptor, SystemDescriptorSnapshot>,
            abi::SystemStateReader, abi::ObjectStateReader>;
        const Reader reader{data, size};
        abi::ModuleError error{};
        if (descriptor.RestoreState(object.get(), &reader, &error) != 0)
            return Result<void>::Success();
        code = ReadModuleText(error.Code, abi::ModuleErrorCodeCapacity);
        message = ReadModuleText(error.Message, abi::ModuleErrorMessageCapacity);
        if constexpr (launcher) {
            if (code.empty()) code = "launcher.state_restore_failed";
            if (message.empty()) message = "A static Launcher rejected state restore.";
        }
    }
    return Result<void>::Failure(std::move(code), std::move(message));
}
} // namespace tye::worldmanager_detail
namespace tye {
// namespace

struct LocationObjectFactoryAccess::RestoreDispatch final : LocationDirectory::HostDispatch {
        std::shared_ptr<LocationObjectConstruction> Object;
        std::shared_ptr<void> Value;
        service::ModuleSourcePreparation::ObjectRequest Request;
        WorldHandle World;
        std::optional<std::vector<std::uint8_t>> Bytes;
        Result<void> Outcome = Result<void>::Failure("world.location_restore_incomplete", "Restore has not proved complete physical execution.");
        explicit RestoreDispatch(const service::ModuleSourcePreparation::ObjectRequest& request) : Request(request) {}
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
            try {
                auto begun = BeginRestore(Object, Value, Request, World, ticket);
                if (!begun) { Outcome = std::move(begun); return false; }
                const auto invoke = [&]() -> Result<void> {
                    try {
                        const auto* bytes = Bytes ? &*Bytes : nullptr;
                        if (const auto* descriptor = Request.Control()) return RestoreCandidateObject(*descriptor, Value, bytes);
                        if (const auto* descriptor = Request.System()) return RestoreCandidateObject(*descriptor, Value, bytes);
                        return RestoreCandidateObject(*Request.Launcher(), Value, bytes);
                    } catch (...) {
                        return Result<void>::Failure("world.location_restore_exception", "Candidate Restore threw and will retire on its original owner.");
                    }
                };
                auto restored = invoke();
                auto finished = FinishRestore(Object, restored.IsSuccess());
                Outcome = restored ? std::move(finished) : std::move(restored);
                return Outcome.IsSuccess();
            } catch (...) { Retain(Object); return false; }
        }
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {}
    };
} // namespace tye
namespace tye::worldmanager_detail {
template <typename Descriptor>
Result<std::shared_ptr<void>> CreateOpaqueContextValue(
    const Descriptor& descriptor,
    ModuleGenerationOwner owner,
    abi::ResourceHostApi resources,
    CapabilityContext* capabilities,
    abi::ControlAccessHostApi controls,
    const std::shared_ptr<HostPortObjectBridge>& ports,
    const abi::LauncherBindingContext* launcherBinding,
    WorldHandle world,
    EventLog& events,
    std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<DiagnosticBridge>* outDiagnostics,
    std::shared_ptr<void>* outCAbiHostServices = nullptr,
    std::shared_ptr<LocationObjectConstruction> location = {},
    const service::ModuleSourcePreparation::ObjectRequest* sourceRequest = nullptr) {
    const auto objectType = [&] {
        if constexpr (std::is_same_v<Descriptor, LauncherDescriptorSnapshot>) return descriptor.Launcher;
        else return descriptor.Type;
    }();
    if (outDiagnostics != nullptr) outDiagnostics->reset();
    if (outCAbiHostServices != nullptr) outCAbiHostServices->reset();
    const auto defaultConstruction =
        descriptor.Construction == abi::ObjectConstructionKind::Default;
    const auto hostConstruction =
        descriptor.Construction == abi::ObjectConstructionKind::HostInjected;
    const auto& cLifecycle = descriptor.CAbiLifecycle;
    const bool cAbi = IsNativeCAbiDescriptor(descriptor);
    if (!defaultConstruction && !hostConstruction) {
        return Result<std::shared_ptr<void>>::Failure(
            "world.opaque_requires_project_factory",
            "ProjectFactory objects must be constructed by project composition code.");
    }
    if (objectType == 0 || descriptor.Size == 0 ||
        descriptor.Alignment == 0 || !std::has_single_bit(descriptor.Alignment) ||
        (cAbi
             ? cLifecycle.InterfaceVersion !=
                       2u ||
                   cLifecycle.ContractHash !=
                       TYE_OBJECT_LIFECYCLE_V2_HASH ||
                   cLifecycle.Construct == nullptr ||
                   cLifecycle.Destroy == nullptr ||
                   !AllZero(cLifecycle.Reserved)
             : descriptor.Destroy == nullptr ||
                   (defaultConstruction && descriptor.Construct == nullptr) ||
                   (hostConstruction && descriptor.ConstructWithHost == nullptr))) {
        return Result<std::shared_ptr<void>>::Failure(
            "world.invalid_opaque_descriptor",
            "The module object descriptor is incomplete or has an invalid alignment.");
    }
    if (cAbi && !IsUsableNativeObjectLifecycle(cLifecycle)) {
        if (location && cLifecycle.Bind == nullptr)
            return Result<std::shared_ptr<void>>::Failure("world.location_bind_required", "Location object requires an actual Bind callback.");
        return Result<std::shared_ptr<void>>::Failure(
            "world.invalid_opaque_descriptor",
            "The module object descriptor is incomplete or has an invalid alignment.");
    }

    if (location) {
        if (!cAbi) return Result<std::shared_ptr<void>>::Failure("world.location_c_lifecycle_required", "Location construction requires native lifecycle identity.");
        bool matchedSource = false;
        if (sourceRequest && sourceRequest->Preparation()) {
            if constexpr (std::is_same_v<Descriptor, ControlDescriptorSnapshot>) matchedSource = sourceRequest->Control() == &descriptor;
            if constexpr (std::is_same_v<Descriptor, SystemDescriptorSnapshot>) matchedSource = sourceRequest->System() == &descriptor;
            if constexpr (std::is_same_v<Descriptor, LauncherDescriptorSnapshot>) matchedSource = sourceRequest->Launcher() == &descriptor;
            matchedSource = matchedSource && sourceRequest->Preparation()->Owner() == owner &&
                sourceRequest->Preparation()->RootLifetime() == codeLifetime;
        }
        if (descriptor.Plan.Role != TYE_PLAN_ROLE_NONE && !matchedSource)
            return Result<std::shared_ptr<void>>::Failure("world.location_source_unavailable", "Location Source admission requires a matching preparation proof for this descriptor, owner, and code lifetime.");
        if constexpr (!std::is_same_v<Descriptor, ControlDescriptorSnapshot> && !std::is_same_v<Descriptor, SystemDescriptorSnapshot> && !std::is_same_v<Descriptor, LauncherDescriptorSnapshot>)
            return Result<std::shared_ptr<void>>::Failure("world.location_kind_unavailable", "This object kind has no connected location lifecycle.");
        constexpr auto kind = std::is_same_v<Descriptor, LauncherDescriptorSnapshot> ? LocationObjectConstruction::Kind::Launcher :
            std::is_same_v<Descriptor, SystemDescriptorSnapshot> ? LocationObjectConstruction::Kind::System : LocationObjectConstruction::Kind::Control;
        auto prepared = LocationObjectFactoryAccess::Prepare(location, owner, kind, objectType, world,
            cLifecycle, descriptor.Size, descriptor.Alignment, codeLifetime,
            matchedSource && sourceRequest->Selected()->Source != TYE_LOCATION_SOURCE_NONE);
        if (!prepared) return Result<std::shared_ptr<void>>::Failure(prepared.GetError());
    }
    struct LocationGuard {
        std::shared_ptr<LocationObjectConstruction> Value;
        ~LocationGuard() { if (Value) LocationObjectFactoryAccess::Abandon(Value); }
    } locationGuard{location};
    std::shared_ptr<DiagnosticBridge> diagnosticBridge;
    if (hostConstruction || cAbi) {
        try {
            diagnosticBridge = std::make_shared<DiagnosticBridge>(
                events,
                owner,
                world,
                objectType,
                DiagnosticPhase::Construct);
        } catch (...) {
            return Result<std::shared_ptr<void>>::Failure(
                "world.diagnostic_bridge_allocation_failed",
                "Core could not allocate the object diagnostic bridge.");
        }
    }

    void* storage = nullptr;
    try {
        storage = ::operator new(
            descriptor.Size,
            std::align_val_t(descriptor.Alignment));
    } catch (...) {
        return Result<std::shared_ptr<void>>::Failure(
            "world.opaque_allocation_failed",
            "Core could not allocate storage for the module-owned object.");
    }

    std::shared_ptr<CAbiObjectHostServices> cHostServices;
    if (cAbi) {
        try {
            std::shared_ptr<AccessProviderSession> accessSession;
            // controls is the internal WorldManager host API supplied by this
            // factory's callers, never a module-provided Context pointer.
            if (outCAbiHostServices && controls.Context) {
                auto* manager = static_cast<WorldManager*>(controls.Context);
                if (manager->Accesses()) {
                    auto prepared = manager->CreateObjectAccessSession(owner, world, codeLifetime);
                    if (!prepared) {
                        ::operator delete(storage, std::align_val_t(descriptor.Alignment));
                        return Result<std::shared_ptr<void>>::Failure(prepared.GetError());
                    }
                    accessSession = std::move(prepared).Value();
                }
            }
            cHostServices = CreateCAbiObjectHostServices(
                owner,
                world,
                resources,
                controls,
                ports == nullptr ? abi::HostPortHostApi{} : ports->Api(),
                launcherBinding,
                diagnosticBridge.get(),
                capabilities, std::move(accessSession), static_cast<bool>(location));
        } catch (...) {
            ::operator delete(storage, std::align_val_t(descriptor.Alignment));
            return Result<std::shared_ptr<void>>::Failure(
                "world.c_host_bridge_allocation_failed",
                "Core could not allocate the ABI 13 object Host bridge.");
        }
    }

    abi::ModuleError error{};
    TyeAbiModuleError cError{};
    std::uint32_t constructed = 0;
    std::shared_ptr<void> locationValue;
    if (location) {
        // Prepare the value's control block and resident outer owner BEFORE
        // Construct. Allocation failure cannot strand an already-live object.
        try {
            locationValue = LocationObjectFactoryAccess::WrapValue(location, storage);
        } catch (...) {
            return Result<std::shared_ptr<void>>::Failure("world.location_value_owner", "Value owner preparation failed before Construct.");
        }
    }
    if (cAbi) {
        if (location) {
            auto completed = LocationObjectFactoryAccess::RunConstruct(location, locationValue, descriptor.Size,
                diagnosticBridge, cHostServices, ports, constructed, cError);
            if (constructed) locationGuard.Value.reset(); // even cancelled success must use original Destroy
            if (!completed) return Result<std::shared_ptr<void>>::Failure(completed.GetError());
        } else {
            const auto& host = ObjectHostContext(*cHostServices);
            constructed = cLifecycle.Construct(cLifecycle.Context, storage, descriptor.Size, &host, &cError);
        }
    } else if (defaultConstruction) {
        constructed = descriptor.Construct(storage, descriptor.Size, &error);
    } else {
        const abi::ObjectHostContext host{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ObjectHostContext)),
            .Owner = owner.Module,
            .CodeGeneration = owner.CodeGeneration,
            .World = world,
            .Resources = resources,
            .Controls = controls,
            .Ports = ports == nullptr ? abi::HostPortHostApi{} : ports->Api(),
            .LauncherBinding = launcherBinding,
            .Diagnostics = diagnosticBridge->Api(),
            .Capabilities = capabilities,
        };
        constructed = descriptor.ConstructWithHost(
            storage, descriptor.Size, &host, &error);
    }
    if (constructed == 0) {
        if (cHostServices != nullptr) {
            BeginObjectHostRetire(*cHostServices);
        }
        if (diagnosticBridge != nullptr) {
            diagnosticBridge->BeginQuiesce();
            diagnosticBridge->CloseCallbacksAndWait();
        }
        if (!location) ::operator delete(storage, std::align_val_t(descriptor.Alignment));
        auto code = cAbi
                        ? ReadModuleText(
                              cError.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY)
                        : ReadModuleText(
                              error.Code, abi::ModuleErrorCodeCapacity);
        auto message = ReadModuleText(
            cAbi ? cError.Message : error.Message,
            cAbi ? TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY
                 : abi::ModuleErrorMessageCapacity);
        return Result<std::shared_ptr<void>>::Failure(
            code.empty() ? "world.opaque_construction_failed" : std::move(code),
            message.empty()
                ? "The module rejected construction of its registered object."
                : std::move(message));
    }

    if (outCAbiHostServices != nullptr && cHostServices != nullptr) {
        *outCAbiHostServices = cHostServices;
    }

    if (diagnosticBridge != nullptr) {
        diagnosticBridge->SetPhase(DiagnosticPhase::Runtime);
    }
    if (location) {
        locationGuard.Value.reset();
        LocationObjectFactoryAccess::RememberValue(location, locationValue, sourceRequest);
        return Result<std::shared_ptr<void>>::Success(std::move(locationValue));
    }
    const auto destroy = descriptor.Destroy;
    const auto alignment = descriptor.Alignment;
    auto value = std::shared_ptr<void>(
        storage,
        [destroy,
         cLifecycle,
         cAbi,
         alignment,
         codeLifetime = std::move(codeLifetime),
         bridge = diagnosticBridge,
         cHostServices = std::move(cHostServices),
         portBridge = ports](
            void* value) mutable noexcept {
            if (value == nullptr) {
                return;
            }
            if (cHostServices != nullptr) {
                BeginObjectHostRetire(*cHostServices);
            }
            if (bridge != nullptr) {
                bridge->BeginQuiesce();
                bridge->SetPhase(DiagnosticPhase::Destroy);
            }
            if (portBridge != nullptr) {
                portBridge->BeginRetire();
            }
            if (cAbi) {
                cLifecycle.Destroy(cLifecycle.Context, value);
            } else {
                destroy(value);
            }
            if (bridge != nullptr) {
                bridge->CloseCallbacksAndWait();
            }
            if (portBridge != nullptr) {
                portBridge->FinishRetire();
            }
            ::operator delete(value, std::align_val_t(alignment));
            // Weak object identities can survive physical destruction. Return
            // the original services and code now, rather than pinning their
            // module until the last weak control block happens to disappear.
            portBridge.reset();
            cHostServices.reset();
            bridge.reset();
            codeLifetime.reset();
        });
    if (outDiagnostics != nullptr) {
        *outDiagnostics = diagnosticBridge;
    }
    return Result<std::shared_ptr<void>>::Success(std::move(value));
}

const TyeAbiObjectHostContext* CAbiObjectHostContextFrom(
    const std::shared_ptr<void>& services) noexcept;

std::shared_ptr<AccessProviderSession> AccessSessionFrom(const std::shared_ptr<void>& services) noexcept;

void PublishAccessSession(const std::shared_ptr<void>& services) noexcept;

void RetireAccessSession(const std::shared_ptr<void>& services) noexcept;

template<class Entries> void RetireAccessEntries(const Entries& entries) noexcept {
    for (const auto& [key, entry] : entries) {
        static_cast<void>(key); RetireAccessSession(entry.AbiHostServices);
    }
}

Result<void> BindControlEntry(
    const ControlDescriptorSnapshot& descriptor,
    void* value,
    const abi::ControlBindContext& context,
    ModuleGenerationOwner owner,
    DiagnosticBridge* diagnostics,
    const TyeAbiObjectHostContext* cHostContext = nullptr,
    const std::shared_ptr<LocationObjectConstruction>& location = {});

Result<void> BindSystemEntry(
    const SystemDescriptorSnapshot& descriptor,
    void* value,
    const abi::SystemBindContext& context,
    ModuleGenerationOwner owner,
    DiagnosticBridge* diagnostics,
    const TyeAbiObjectHostContext* cHostContext = nullptr,
    const std::shared_ptr<LocationObjectConstruction>& location = {});

struct PreparedControlHost final {
    ISystemHost* Host = nullptr;
    SystemHostConnectionToken Token;
    std::shared_ptr<ISystemHost> OwnedHost;
};

template <typename Entry>
ISystemHost* EntrySystemHost(Entry& entry) noexcept {
    if (entry.SystemHost != nullptr) return entry.SystemHost.get();
    if (!entry.Lifecycle || entry.Value == nullptr ||
        entry.Lifecycle->GetSystemHost == nullptr) {
        return nullptr;
    }
    return entry.Lifecycle->GetSystemHost(entry.Value.get());
}

template <typename Entry>
const ISystemHost* EntrySystemHost(const Entry& entry) noexcept {
    if (entry.SystemHost != nullptr) return entry.SystemHost.get();
    if (!entry.Lifecycle || entry.Value == nullptr ||
        entry.Lifecycle->GetSystemHost == nullptr) {
        return nullptr;
    }
    return entry.Lifecycle->GetSystemHost(entry.Value.get());
}

Result<PreparedControlHost> PrepareControlHost(
    const ControlDescriptorSnapshot& descriptor,
    const std::shared_ptr<void>& value,
    ModuleGenerationOwner owner,
    WorldHandle world,
    SchedulerScopeId scope,
    std::shared_ptr<const void> codeLifetime,
    abi::ResourceHostApi resources,
    ISystemHost& parent,
    const std::shared_ptr<void>& cAbiHostServices,
    abi::ControlAccessHostApi controls);

void RetireControlEntryAtCommit(ContextEntry& entry) noexcept;

Result<void> QuiesceControlEntry(
    ContextEntry& entry,
    WorldHandle world = {});

std::vector<DiagnosticSubject> WorldObjectDiagnosticSubjects(
    ModuleGenerationOwner owner,
    WorldHandle world);

void EmitPlanBuildDiagnostics(EventLog& events, const HostBuildContext& context,
                              SystemHostId host, WorldHandle world = {},
                              ModuleGenerationOwner installation = {}) noexcept;

void StopControlEntry(
    ContextEntry& entry,
    EventLog& events,
    WorldHandle world);

Result<void> QuiesceSystemEntry(
    SystemContextEntry& entry,
    WorldHandle world = {});

extern void RetireSystemEntryAtCommit(SystemContextEntry& entry) noexcept;

void StopSystemEntry(
    SystemContextEntry& entry,
    EventLog& events,
    WorldHandle world);

void RetireSystemEntryAtCommit(SystemContextEntry& entry) noexcept;

struct CaptureWriteContext final {
    enum class Failure { None, WriteRejected, PerChangeLimit, TotalLimit };
    std::vector<std::uint8_t>& Bytes;
    BudgetReservation* Budget = nullptr;
    Failure Failed = Failure::None;
    std::size_t MaximumBytes = std::numeric_limits<std::size_t>::max();
    std::size_t MaximumTotalBytes = std::numeric_limits<std::size_t>::max();
    Result<std::vector<std::uint8_t>> Finish(bool accepted, Error error) noexcept {
        using R = Result<std::vector<std::uint8_t>>;
        if (Failed == Failure::PerChangeLimit) return R::Failure(
            "world.state_capture_budget_exceeded", "Captured state exceeds the admitted payload byte limit.");
        if (Failed == Failure::TotalLimit) return R::Failure(
            "world.total_state_capture_budget_exceeded", "Captured state exceeds the remaining total payload byte limit.");
        if (!accepted || Failed != Failure::None) return R::Failure(error);
        return R::Success(std::move(Bytes));
    }
    static std::uint32_t Write(void* context, const void* data, std::uint64_t size) noexcept {
        if (!context) return 0;
        auto& self = *static_cast<CaptureWriteContext*>(context);
        if (self.Failed != Failure::None) return 0;
        const auto accepted = Append(self, data, size);
        if (!accepted && self.Failed == Failure::None) self.Failed = Failure::WriteRejected;
        return accepted;
    }
    static std::uint32_t Append(CaptureWriteContext& self, const void* data, std::uint64_t size) noexcept {
        if ((!data && size) || size > std::numeric_limits<std::size_t>::max()) return 0;
        if (self.Bytes.size() > self.MaximumBytes || size > self.MaximumBytes - self.Bytes.size()) {
            self.Failed = Failure::PerChangeLimit;
            return 0;
        }
        if (self.Bytes.size() > self.MaximumTotalBytes || size > self.MaximumTotalBytes - self.Bytes.size()) {
            self.Failed = Failure::TotalLimit;
            return 0;
        }
        if (!size) return 1;
        try {
            if (size > self.Bytes.max_size() - self.Bytes.size()) return 0;
            const auto required = self.Bytes.size() + static_cast<std::size_t>(size);
            if (required > self.Bytes.capacity()) {
                const auto oldCapacity = self.Bytes.capacity();
                const auto capacity = std::min(std::min(self.MaximumBytes, self.MaximumTotalBytes),
                    oldCapacity <= self.Bytes.max_size() / 2 ? std::max(required, oldCapacity * 2) : required);
                const auto before = self.Budget ? self.Budget->Bytes() : 0;
                if (self.Budget) {
                    if (capacity > UINT64_MAX - before) return 0;
                    auto charged = self.Budget->Resize(before + capacity);
                    if (!charged) return 0;
                }
                try { self.Bytes.reserve(capacity); }
                catch (...) {
                    if (self.Budget) static_cast<void>(self.Budget->Resize(before));
                    return 0;
                }
                if (self.Budget && !self.Budget->Resize(before + capacity - oldCapacity)) return 0;
            }
            const auto* begin = static_cast<const std::uint8_t*>(data);
            self.Bytes.insert(self.Bytes.end(), begin, begin + static_cast<std::size_t>(size));
            return 1;
        } catch (...) { return 0; }
    }
};

Result<std::vector<std::uint8_t>> CaptureCAbiState(const TyeObjectLifecycleV2& lifecycle,
    void* value, BudgetReservation* budget, const char* failureCode, const char* failureMessage,
    std::size_t maximumBytes = std::numeric_limits<std::size_t>::max(),
    std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max());

Result<std::vector<std::uint8_t>> CaptureSystemState(
    const SystemContextEntry& entry, BudgetReservation* budget = nullptr,
    std::size_t maximumBytes = std::numeric_limits<std::size_t>::max(),
    std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max());

Result<std::vector<std::uint8_t>> CaptureControlState(
    const ContextEntry& entry, BudgetReservation* budget = nullptr,
    std::size_t maximumBytes = std::numeric_limits<std::size_t>::max(),
    std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max());
} // namespace tye::worldmanager_detail
namespace tye::world_test {
void SetPlanSnapshotFinishFailure(bool fail) noexcept;

Result<void> AppendHostPortEdgesForTesting(std::vector<CommandPackageEdge>& edges,
                                         std::span<const CommandPackageEdge> pending, BudgetLedger* budget);
} // namespace tye::world_test

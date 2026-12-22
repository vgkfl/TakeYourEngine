#include "WorldManagerPrivate.hpp"

namespace tye::worldmanager_detail {
Result<void> ValidateScopedGenerationIsolationUnits(
    PlanUnitId targetId,
    ModuleHandle module,
    std::span<const std::shared_ptr<const RuntimePlanUnit>> units) {
    const RuntimePlanUnit* target = nullptr;
    for (const auto& unit : units) {
        if (unit != nullptr && unit->Id() == targetId) {
            target = unit.get();
            break;
        }
    }
    if (target == nullptr) {
        return Result<void>::Failure(
            "world.scoped_reload_target_unproven",
            "The runtime plan does not contain the scoped reload World.");
    }

    const auto sharesCapability = [&](const RuntimePlanUnit& other) {
        for (const auto& capability : target->Publication().Capabilities) {
            if (capability.Provider.Module != module) continue;
            const auto found = std::find_if(
                other.Publication().Capabilities.begin(),
                other.Publication().Capabilities.end(),
                [&](const auto& candidate) {
                    return candidate.Capability == capability.Capability &&
                           candidate.Provider == capability.Provider &&
                           candidate.Revision == capability.Revision;
                });
            if (found != other.Publication().Capabilities.end()) return true;
        }
        return false;
    };
    const auto sharesResourceLayout = [&](const RuntimePlanUnit& other) {
        for (const auto& layout : target->Publication().ResourceLayouts) {
            const auto found = std::find_if(
                other.Publication().ResourceLayouts.begin(),
                other.Publication().ResourceLayouts.end(),
                [&](const auto& candidate) {
                    return candidate.Owner.Domain == layout.Owner.Domain &&
                           candidate.Owner.Provider == layout.Owner.Provider &&
                           candidate.Owner.Object == layout.Owner.Object;
                });
            if (found != other.Publication().ResourceLayouts.end()) return true;
        }
        return false;
    };
    const auto sharesStaticState = [&](const RuntimePlanUnit& other) {
        if (other.Publication().Scope != RuntimePlanUnitScopeKind::Static) {
            return false;
        }
        return std::any_of(
            other.Publication().ModulePins.begin(),
            other.Publication().ModulePins.end(),
            [&](const auto& pin) { return pin.Owner.Module == module; });
    };

    for (const auto& unit : units) {
        if (unit == nullptr || unit.get() == target ||
            unit->Id() == targetId) {
            continue;
        }
        if (sharesCapability(*unit) || sharesResourceLayout(*unit) ||
            sharesStaticState(*unit)) {
            return Result<void>::Failure(
                "world.scoped_reload_shared_coupling",
                "The scoped reload shares Capability, Resource layout, or Static interpretation state with another plan unit.");
        }
    }
    return Result<void>::Success();
}

bool IsNativeCAbiDescriptor(
    const ControlDescriptorSnapshot& descriptor) noexcept {
    return descriptor.CAbiLifecycle.StructSize >=
               sizeof(descriptor.CAbiLifecycle) &&
           descriptor.Construct == nullptr &&
           descriptor.ConstructWithHost == nullptr &&
           descriptor.Destroy == nullptr;
}

bool IsNativeCAbiDescriptor(
    const SystemDescriptorSnapshot& descriptor) noexcept {
    return descriptor.CAbiLifecycle.StructSize >=
               sizeof(descriptor.CAbiLifecycle) &&
           descriptor.Construct == nullptr &&
           descriptor.ConstructWithHost == nullptr &&
           descriptor.Destroy == nullptr;
}

bool IsNativeCAbiDescriptor(
    const LauncherDescriptorSnapshot& descriptor) noexcept {
    return descriptor.CAbiLifecycle.StructSize >=
               sizeof(descriptor.CAbiLifecycle) &&
           descriptor.Construct == nullptr &&
           descriptor.ConstructWithHost == nullptr &&
           descriptor.Destroy == nullptr;
}
} // namespace tye::worldmanager_detail
namespace tye {
Result<void> LocationObjectFactoryAccess::Restore(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<void>& value, const service::ModuleSourcePreparation::ObjectRequest& request,
        WorldHandle world, const std::vector<std::uint8_t>* bytes) try {
        auto& s = *object->_state;
        constexpr auto fixed = sizeof(RestoreDispatch) + 64;
        if (bytes && bytes->size() > std::numeric_limits<std::size_t>::max() - fixed)
            return Result<void>::Failure("world.location_restore_budget", "Owned Restore payload size overflow.");
        auto budget = s.Directory->ReserveHostStorage(fixed + (bytes ? bytes->size() : 0));
        if (!budget) return Result<void>::Failure(budget.GetError());
        auto dispatch = std::make_shared<RestoreDispatch>(request);
        dispatch->Object = object; dispatch->Value = value; dispatch->World = world;
        if (bytes) dispatch->Bytes.emplace(*bytes);
        const auto ticket = s.Restore;
        auto attached = AttachPreparation(s, ticket, dispatch, std::move(budget).Value());
        if (!attached) return attached;
        auto driven = DispatchPreparation(*s.Directory, s.Location, ticket, s.PreparationInputs ? s.PreparationInputs->DeadlineNs : 0);
        if (!driven) return driven;
        const auto observed = s.Directory->InspectWork(ticket);
        if (!observed || observed.Value().DispatchPending ||
            (dispatch->Outcome && observed.Value().Phase != LocationDirectory::WorkState::Completed))
            return Result<void>::Failure("world.location_restore_exit_unproven", "Restore success requires the original completed invocation and tail.");
        return std::move(dispatch->Outcome);
    } catch (...) {
        return Result<void>::Failure("world.location_restore_dispatch_allocation", "Restore payload preparation failed.");
    }
} // namespace tye
namespace tye::worldmanager_detail {
const TyeAbiObjectHostContext* CAbiObjectHostContextFrom(
    const std::shared_ptr<void>& services) noexcept {
    if (services == nullptr) return nullptr;
    return &ObjectHostContext(*static_cast<CAbiObjectHostServices*>(services.get()));
}

std::shared_ptr<AccessProviderSession> AccessSessionFrom(const std::shared_ptr<void>& services) noexcept {
    return services ? ObjectHostAccessSession(*static_cast<CAbiObjectHostServices*>(services.get())) : nullptr;
}

void PublishAccessSession(const std::shared_ptr<void>& services) noexcept {
    if (auto session = AccessSessionFrom(services)) session->Publish();
}

void RetireAccessSession(const std::shared_ptr<void>& services) noexcept {
    if (auto session = AccessSessionFrom(services)) session->Retire();
}

Result<void> BindControlEntry(
    const ControlDescriptorSnapshot& descriptor,
    void* value,
    const abi::ControlBindContext& context,
    ModuleGenerationOwner owner,
    DiagnosticBridge* diagnostics,
    const TyeAbiObjectHostContext* cHostContext,
    const std::shared_ptr<LocationObjectConstruction>& location) {
    if (location) {
        return LocationObjectFactoryAccess::RunBind(location, value, owner, LocationObjectConstruction::Kind::Control,
            context.World, descriptor.Type, cHostContext);
    }
    if (IsNativeCAbiDescriptor(descriptor)) {
        ObjectHostBindWindow providerQuery(cHostContext);
        TyeAbiModuleError error{};
        const auto host = cHostContext == nullptr
                              ? MakeCAbiObjectHostContext(
                                    owner, context.World, diagnostics)
                              : *cHostContext;
        if (descriptor.CAbiLifecycle.Bind(
                descriptor.CAbiLifecycle.Context,
                value,
                &host,
                &error) != 0) {
            return Result<void>::Success();
        }
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<void>::Failure(
            code.empty() ? "world.c_control_bind_failed" : std::move(code),
            message.empty()
                ? "A C ABI Control rejected its bind context."
                : std::move(message));
    }
    if (descriptor.BindControl == nullptr) {
        return Result<void>::Success();
    }
    abi::ModuleError error{};
    if (descriptor.BindControl(value, &context, &error) != 0) {
        return Result<void>::Success();
    }
    auto code = ReadModuleText(error.Code, abi::ModuleErrorCodeCapacity);
    auto message = ReadModuleText(
        error.Message, abi::ModuleErrorMessageCapacity);
    return Result<void>::Failure(
        code.empty() ? "world.control_bind_failed" : std::move(code),
        message.empty()
            ? "A module Control rejected its bind context."
            : std::move(message));
}

Result<void> BindSystemEntry(
    const SystemDescriptorSnapshot& descriptor,
    void* value,
    const abi::SystemBindContext& context,
    ModuleGenerationOwner owner,
    DiagnosticBridge* diagnostics,
    const TyeAbiObjectHostContext* cHostContext,
    const std::shared_ptr<LocationObjectConstruction>& location) {
    if (location) {
        return LocationObjectFactoryAccess::RunBind(location, value, owner, LocationObjectConstruction::Kind::System,
            context.World, descriptor.Type, cHostContext);
    }
    if (IsNativeCAbiDescriptor(descriptor)) {
        ObjectHostBindWindow providerQuery(cHostContext);
        TyeAbiModuleError error{};
        const auto host = cHostContext == nullptr
                              ? MakeCAbiObjectHostContext(
                                    owner, context.World, diagnostics)
                              : *cHostContext;
        if (descriptor.CAbiLifecycle.Bind(
                descriptor.CAbiLifecycle.Context,
                value,
                &host,
                &error) != 0) {
            return Result<void>::Success();
        }
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<void>::Failure(
            code.empty() ? "world.c_system_bind_failed" : std::move(code),
            message.empty()
                ? "A C ABI System rejected its bind context."
                : std::move(message));
    }
    if (descriptor.BindWorld == nullptr) {
        return Result<void>::Success();
    }
    abi::ModuleError error{};
    if (descriptor.BindWorld(value, &context, &error) != 0) {
        return Result<void>::Success();
    }
    auto code = ReadModuleText(error.Code, abi::ModuleErrorCodeCapacity);
    auto message = ReadModuleText(
        error.Message, abi::ModuleErrorMessageCapacity);
    return Result<void>::Failure(
        code.empty() ? "world.system_bind_failed" : std::move(code),
        message.empty()
            ? "A module System rejected its bind context."
            : std::move(message));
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
    abi::ControlAccessHostApi controls) {
    std::shared_ptr<ISystemHost> ownedHost;
    ISystemHost* host = nullptr;
    if (IsNativeCAbiDescriptor(descriptor)) {
        if (descriptor.Plan.Role == TYE_PLAN_ROLE_NONE)
            return Result<PreparedControlHost>::Success({});
        auto created = CreateCAbiSystemHost(
            descriptor.Plan,
            value,
            owner,
            world,
            codeLifetime,
            resources, {}, {}, AccessSessionFrom(cAbiHostServices), controls);
        if (!created) {
            return Result<PreparedControlHost>::Failure(created.GetError());
        }
        ownedHost = std::move(created).Value();
        host = ownedHost.get();
        if (host != nullptr && world.IsValid()) {
            auto scoped = host->SetPrimaryScope(scope);
            if (!scoped) {
                return Result<PreparedControlHost>::Failure(scoped.GetError());
            }
        }
    } else if (descriptor.GetSystemHost != nullptr) {
        host = descriptor.GetSystemHost(value.get());
        if (host != nullptr) host->SetCodeLifetime(std::move(codeLifetime));
    } else {
        return Result<PreparedControlHost>::Success({});
    }
    if (host == nullptr) {
        return Result<PreparedControlHost>::Failure(
            "world.control_system_host_missing",
            "A Control declared a SystemHost accessor but returned null.");
    }
    auto prepared = host->PrepareConnect(
        parent, BoundaryContract::ScopedServices());
    if (!prepared) {
        return Result<PreparedControlHost>::Failure(prepared.GetError());
    }
    return Result<PreparedControlHost>::Success(
        PreparedControlHost{
            host, std::move(prepared).Value(), std::move(ownedHost)});
}

void RetireControlEntryAtCommit(ContextEntry& entry) noexcept {
    RetireAccessSession(entry.AbiHostServices);
    if (auto* host = EntrySystemHost(entry); host != nullptr) host->Disconnect();
}

Result<void> QuiesceControlEntry(
    ContextEntry& entry,
    WorldHandle world) {
    RetireAccessSession(entry.AbiHostServices); // terminal direct Stop path, not Prepared/Abort
    if (!entry.Lifecycle || entry.Value == nullptr) {
        return Result<void>::Success();
    }
    const bool cAbi = IsNativeCAbiDescriptor(*entry.Lifecycle);
    if (!cAbi && entry.Lifecycle->PrepareQuiesce == nullptr) {
        return Result<void>::Success();
    }
    if (entry.Diagnostics != nullptr) {
        entry.Diagnostics->SetPhase(DiagnosticPhase::Quiesce);
    }
    static std::atomic<std::uint64_t> nextTransaction{1};
    const auto transaction = abi::QuiesceTransactionHandle{
        nextTransaction.fetch_add(1, std::memory_order_relaxed), 1};
    if (cAbi) {
        TyeAbiModuleError error{};
        const auto cTransaction = ToCAbi(transaction);
        const TyeAbiObjectQuiesceContext context{
            sizeof(TyeAbiObjectQuiesceContext),
            TYE_ABI_QUIESCE_STOP,
            cTransaction,
            ToCAbi(entry.Owner),
            ToCAbi(world),
            {0, 0},
        };
        if (entry.Lifecycle->CAbiLifecycle.PrepareQuiesce(
                entry.Lifecycle->CAbiLifecycle.Context,
                entry.Value.get(),
                &context,
                &error) != 0 &&
            entry.Lifecycle->CAbiLifecycle.CommitQuiesce(
                entry.Lifecycle->CAbiLifecycle.Context,
                entry.Value.get(),
                cTransaction,
                &error) != 0) {
            if (entry.Diagnostics != nullptr) entry.Diagnostics->BeginQuiesce();
            return Result<void>::Success();
        }
        if (entry.Diagnostics != nullptr) {
            entry.Diagnostics->SetPhase(DiagnosticPhase::Runtime);
        }
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<void>::Failure(
            code.empty() ? "module.c_control_quiesce_failed" : std::move(code),
            message.empty()
                ? "A C ABI Control rejected module-instance quiescence."
                : std::move(message));
    }
    abi::ModuleError error{};
    const abi::ObjectQuiesceContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ObjectQuiesceContext)),
        .Reason = abi::ObjectQuiesceReason::Stop,
        .Transaction = transaction,
        .Owner = entry.Owner,
    };
    if (entry.Lifecycle->PrepareQuiesce(
            entry.Value.get(), &context, &error) != 0 &&
        entry.Lifecycle->CommitQuiesce(
            entry.Value.get(), transaction, &error) != 0) {
        if (entry.Diagnostics != nullptr) {
            entry.Diagnostics->BeginQuiesce();
        }
        return Result<void>::Success();
    }
    if (entry.Diagnostics != nullptr) {
        entry.Diagnostics->SetPhase(DiagnosticPhase::Runtime);
    }
    auto code = ReadModuleText(error.Code, abi::ModuleErrorCodeCapacity);
    auto message = ReadModuleText(
        error.Message, abi::ModuleErrorMessageCapacity);
    return Result<void>::Failure(
        code.empty() ? "module.control_quiesce_failed" : std::move(code),
        message.empty()
            ? "A Control rejected module-instance quiescence."
            : std::move(message));
}

std::vector<DiagnosticSubject> WorldObjectDiagnosticSubjects(
    ModuleGenerationOwner owner,
    WorldHandle world) {
    std::vector<DiagnosticSubject> subjects;
    subjects.reserve(
        static_cast<std::size_t>(owner.IsValid()) +
        static_cast<std::size_t>(world.IsValid()));
    if (owner.IsValid()) {
        subjects.push_back(HostVerifiedDiagnosticSubject(
            abi::MakeModuleSubject(owner)));
    }
    if (world.IsValid()) {
        subjects.push_back(HostVerifiedDiagnosticSubject(
            abi::MakeWorldSubject(world)));
    }
    return subjects;
}

void EmitPlanBuildDiagnostics(EventLog& events, const HostBuildContext& context,
                              SystemHostId host, WorldHandle world,
                              ModuleGenerationOwner installation) noexcept {
    if (context.Diagnostics.empty()) return;
    // BuildErased deliberately returns a stable outer error. Retain its
    // original causes before the caller's local build context goes away.
    // The caller knows a build host/scope, not the failing Command. Never
    // infer Command identity or its owner by matching diagnostic text.
    const auto count = std::min<std::size_t>(context.Diagnostics.size(), 64);
    events.EmitKernel([&] {
        return Event::Create(Severity::RecoverableError, DiagnosticPhase::Construct,
            KernelDiagnosticProducer(MakeTypeId("tye.world.manager"), {}, world),
            "world.plan_build_context",
            "host=" + std::to_string(host) + " command=unavailable causes=" +
                std::to_string(count) + "/" + std::to_string(context.Diagnostics.size()) +
                " truncated=" + (count != context.Diagnostics.size() ? "1" : "0"),
            WorldObjectDiagnosticSubjects(installation, world));
    });
    for (std::size_t i = 0; i < count; ++i) {
        const auto& cause = context.Diagnostics[i];
        events.EmitKernel([&] {
            return Event::Create(Severity::RecoverableError, DiagnosticPhase::Construct,
                KernelDiagnosticProducer(MakeTypeId("tye.world.manager"), {}, world),
                cause.Code(), cause.Message(), WorldObjectDiagnosticSubjects(installation, world));
        });
    }
}

void StopControlEntry(
    ContextEntry& entry,
    EventLog& events,
    WorldHandle world) {
    if (!entry.Lifecycle || entry.Value == nullptr) {
        return;
    }
    auto quiesced = QuiesceControlEntry(entry, world);
    if (!quiesced) {
        const auto owner = entry.Diagnostics != nullptr
                               ? entry.Diagnostics->ModuleOwner()
                               : ModuleGenerationOwner{};
        events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Quiesce,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.world.manager"), owner, world),
                "world.control_quiesce_rejected",
                "Module Control quiesce returned [" +
                    std::string(quiesced.GetError().Code()) + "]: " +
                    std::string(quiesced.GetError().Message()),
                WorldObjectDiagnosticSubjects(owner, world));
        });
    }
    RetireControlEntryAtCommit(entry);
}

Result<void> QuiesceSystemEntry(
    SystemContextEntry& entry,
    WorldHandle world) {
    RetireAccessSession(entry.AbiHostServices);
    if (!entry.Lifecycle || entry.Value == nullptr) {
        return Result<void>::Success();
    }
    const bool cAbi = IsNativeCAbiDescriptor(*entry.Lifecycle);
    if (!cAbi && entry.Lifecycle->PrepareQuiesce == nullptr) {
        return Result<void>::Success();
    }
    if (entry.Diagnostics != nullptr) {
        entry.Diagnostics->SetPhase(DiagnosticPhase::Quiesce);
    }
    static std::atomic<std::uint64_t> nextTransaction{1};
    const auto transaction = abi::QuiesceTransactionHandle{
        nextTransaction.fetch_add(1, std::memory_order_relaxed), 1};
    if (cAbi) {
        TyeAbiModuleError error{};
        const auto cTransaction = ToCAbi(transaction);
        const TyeAbiObjectQuiesceContext context{
            sizeof(TyeAbiObjectQuiesceContext),
            TYE_ABI_QUIESCE_STOP,
            cTransaction,
            ToCAbi(entry.Owner),
            ToCAbi(world),
            {0, 0},
        };
        if (entry.Lifecycle->CAbiLifecycle.PrepareQuiesce(
                entry.Lifecycle->CAbiLifecycle.Context,
                entry.Value.get(),
                &context,
                &error) != 0 &&
            entry.Lifecycle->CAbiLifecycle.CommitQuiesce(
                entry.Lifecycle->CAbiLifecycle.Context,
                entry.Value.get(),
                cTransaction,
                &error) != 0) {
            if (entry.Diagnostics != nullptr) entry.Diagnostics->BeginQuiesce();
            return Result<void>::Success();
        }
        if (entry.Diagnostics != nullptr) {
            entry.Diagnostics->SetPhase(DiagnosticPhase::Runtime);
        }
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<void>::Failure(
            code.empty() ? "module.c_system_quiesce_failed" : std::move(code),
            message.empty()
                ? "A C ABI System rejected module-instance quiescence."
                : std::move(message));
    }
    abi::ModuleError error{};
    const abi::ObjectQuiesceContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ObjectQuiesceContext)),
        .Reason = abi::ObjectQuiesceReason::Stop,
        .Transaction = transaction,
        .Owner = entry.Owner,
    };
    if (entry.Lifecycle->PrepareQuiesce(
            entry.Value.get(), &context, &error) != 0 &&
        entry.Lifecycle->CommitQuiesce(
            entry.Value.get(), transaction, &error) != 0) {
        if (entry.Diagnostics != nullptr) {
            entry.Diagnostics->BeginQuiesce();
        }
        return Result<void>::Success();
    }
    if (entry.Diagnostics != nullptr) {
        entry.Diagnostics->SetPhase(DiagnosticPhase::Runtime);
    }
    auto code = ReadModuleText(error.Code, abi::ModuleErrorCodeCapacity);
    auto message = ReadModuleText(
        error.Message, abi::ModuleErrorMessageCapacity);
    return Result<void>::Failure(
        code.empty() ? "module.system_quiesce_failed" : std::move(code),
        message.empty()
            ? "A System rejected module-instance quiescence."
            : std::move(message));
}

void RetireSystemEntryAtCommit(SystemContextEntry& entry) noexcept;

void StopSystemEntry(
    SystemContextEntry& entry,
    EventLog& events,
    WorldHandle world) {
    if (!entry.Lifecycle || entry.Value == nullptr) {
        return;
    }
    auto quiesced = QuiesceSystemEntry(entry, world);
    if (!quiesced) {
        const auto owner = entry.Diagnostics != nullptr
                               ? entry.Diagnostics->ModuleOwner()
                               : ModuleGenerationOwner{};
        events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Quiesce,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.world.manager"), owner, world),
                "world.system_quiesce_rejected",
                "Module System quiesce returned [" +
                    std::string(quiesced.GetError().Code()) + "]: " +
                    std::string(quiesced.GetError().Message()),
                WorldObjectDiagnosticSubjects(owner, world));
        });
    }
    RetireSystemEntryAtCommit(entry);
}

void RetireSystemEntryAtCommit(SystemContextEntry& entry) noexcept {
    RetireAccessSession(entry.AbiHostServices);
    if (auto* host = EntrySystemHost(entry); host != nullptr) host->Disconnect();
}

Result<std::vector<std::uint8_t>> CaptureCAbiState(const TyeObjectLifecycleV2& lifecycle,
    void* value, BudgetReservation* budget, const char* failureCode, const char* failureMessage,
    std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    std::vector<std::uint8_t> state;
    CaptureWriteContext sink{state, budget};
    sink.MaximumBytes = maximumBytes;
    sink.MaximumTotalBytes = maximumTotalBytes;
    TyeAbiStateWriter writer{&sink, CaptureWriteContext::Write};
    TyeAbiModuleError error{};
    const auto captured = lifecycle.Capture(lifecycle.Context, value, &writer, &error);
    return sink.Finish(captured != 0, Error::FromBuffers(error.Code, error.Message,
        failureCode, failureMessage));
}

Result<std::vector<std::uint8_t>> CaptureSystemState(
    const SystemContextEntry& entry, BudgetReservation* budget, std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    std::vector<std::uint8_t> state;
    CaptureWriteContext sink{state, budget};
    sink.MaximumBytes = maximumBytes;
    sink.MaximumTotalBytes = maximumTotalBytes;
    if (!entry.Lifecycle || entry.Value == nullptr) {
        return Result<std::vector<std::uint8_t>>::Success(std::move(state));
    }
    if (IsNativeCAbiDescriptor(*entry.Lifecycle)) {
        return CaptureCAbiState(entry.Lifecycle->CAbiLifecycle, entry.Value.get(), budget,
            "module.c_system_state_capture_failed", "A C ABI System rejected state capture.", maximumBytes, maximumTotalBytes);
    }
    abi::SystemStateWriter writer{&sink, [](void* context, const void* data, std::size_t size) noexcept {
        return CaptureWriteContext::Write(context, data, size);
    }};
    abi::ModuleError error{};
    const auto captured = entry.Lifecycle->CaptureState(entry.Value.get(), &writer, &error);
    return sink.Finish(captured != 0, Error::FromBuffers(error.Code, error.Message,
        "module.system_state_capture_failed", "A System rejected state capture."));
}

Result<std::vector<std::uint8_t>> CaptureControlState(
    const ContextEntry& entry, BudgetReservation* budget, std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    std::vector<std::uint8_t> state;
    CaptureWriteContext sink{state, budget};
    sink.MaximumBytes = maximumBytes;
    sink.MaximumTotalBytes = maximumTotalBytes;
    if (entry.Value == nullptr || !entry.Lifecycle) {
        return Result<std::vector<std::uint8_t>>::Success(std::move(state));
    }
    if (IsNativeCAbiDescriptor(*entry.Lifecycle)) {
        return CaptureCAbiState(entry.Lifecycle->CAbiLifecycle, entry.Value.get(), budget,
            "module.c_control_state_capture_failed", "A C ABI Control rejected state capture.", maximumBytes, maximumTotalBytes);
    }
    abi::ObjectStateWriter writer{&sink, [](void* context, const void* data, std::size_t size) noexcept {
        return CaptureWriteContext::Write(context, data, size);
    }};
    abi::ModuleError error{};
    const auto captured = entry.Lifecycle->CaptureState(entry.Value.get(), &writer, &error);
    return sink.Finish(captured != 0, Error::FromBuffers(error.Code, error.Message,
        "module.control_state_capture_failed", "A Control rejected state capture."));
}
} // namespace tye::worldmanager_detail
namespace tye::world_test {
void SetPlanSnapshotFinishFailure(bool fail) noexcept {
    PlanSnapshotFinishFailureForTesting.store(fail, std::memory_order_release);
}

Result<void> AppendHostPortEdgesForTesting(std::vector<CommandPackageEdge>& edges,
                                         std::span<const CommandPackageEdge> pending, BudgetLedger* budget) {
    return AppendHostPortEdges(edges, pending, budget,
        {MakeTypeId("tye.world.host_port_edge_index"), 1, 1});
}
} // namespace tye::world_test

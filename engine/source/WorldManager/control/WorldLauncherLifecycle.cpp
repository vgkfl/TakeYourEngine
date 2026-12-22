#include "WorldManagerPrivate.hpp"

namespace tye::worldmanager_detail {
bool RetainLauncherInstanceAfterScopeRemoval(
    const LauncherInstanceKey& key,
    const LauncherInstanceRecord& instance,
    const LauncherBindingMap& bindings,
    bool ownerRemainsInstalled,
    WorldHandle removedWorld) noexcept {
    const bool hasRemainingBinding = std::any_of(
        bindings.begin(), bindings.end(), [&](const auto& entry) {
            return entry.second.View.Owner == key.Owner &&
                   entry.second.View.Launcher == key.Launcher &&
                   (!removedWorld.IsValid() ||
                    entry.second.View.World != removedWorld);
        });
    if (hasRemainingBinding) return true;
    return ownerRemainsInstalled &&
           instance.Descriptor.Activation ==
               abi::LauncherActivation::AlwaysActive;
}

ControlDescriptorSnapshot LauncherObjectDescriptor(
    const LauncherDescriptorSnapshot& launcher) {
    return ControlDescriptorSnapshot{
        .Type = launcher.Launcher,
        .Name = launcher.Name,
        .Construction = launcher.Construction,
        .Size = launcher.Size,
        .Alignment = launcher.Alignment,
        .ContractHash = launcher.DescriptorHash,
        .Construct = launcher.Construct,
        .ConstructWithHost = launcher.ConstructWithHost,
        .Destroy = launcher.Destroy,
        .BindControl = nullptr,
        .GetSystemHost = launcher.GetSystemHost,
        .PrepareQuiesce = launcher.PrepareQuiesce,
        .CommitQuiesce = launcher.CommitQuiesce,
        .AbortQuiesce = launcher.AbortQuiesce,
        .CaptureState = launcher.CaptureState,
        .RestoreState = launcher.RestoreState,
        .CAbiLifecycle = launcher.CAbiLifecycle,
        .Plan = launcher.Plan,
        .Scope = abi::ObjectScope::Static,
    };
}

Result<PreparedLauncherObject> PrepareLauncherObject(
    const LauncherDescriptorSnapshot& launcher, const ModuleDescriptorSnapshot& module,
    ModuleGenerationOwner owner, abi::ResourceHostApi resources, CapabilityContext* capabilities,
    abi::ControlAccessHostApi controls, EventLog& events, std::shared_ptr<const void> code,
    const std::shared_ptr<LocationObjectConstruction>& location,
    const service::ModuleSourcePreparation::ObjectRequest* request) {
    using Output = Result<PreparedLauncherObject>;
    PreparedLauncherObject prepared;
    prepared.Ports = CreateHostPortBridge(owner, {}, launcher.Launcher, abi::ObjectScope::Static, module, code);
    if (!prepared.Ports) return Output::Failure("launcher.required_host_port_missing", "A Launcher descriptor has no matching static Host Port bridge.");
    auto value = CreateOpaqueContextValue(launcher, owner, resources, capabilities, controls, prepared.Ports,
        nullptr, {}, events, std::move(code), &prepared.Diagnostics, &prepared.Services, location, request);
    if (!value) return Output::Failure(value.GetError());
    prepared.Object = std::move(value).Value();
    if (IsNativeCAbiDescriptor(launcher)) {
        auto lifecycle = LauncherObjectDescriptor(launcher);
        const abi::ControlBindContext context{.StructSize = sizeof(context), .Scope = abi::ObjectScope::Static, .Controls = controls};
        const auto* hostContext = CAbiObjectHostContextFrom(prepared.Services);
        auto invoke = [&] { return BindControlEntry(lifecycle, prepared.Object.get(), context, owner, prepared.Diagnostics.get(), hostContext); };
        auto bound = location ? LocationObjectFactoryAccess::RunBind(location, prepared.Object.get(), owner,
            LocationObjectConstruction::Kind::Launcher, {}, launcher.Launcher, hostContext) : invoke();
        if (!bound) return Output::Failure(bound.GetError());
    }
    return Output::Success(std::move(prepared));
}

Result<void> QuiesceLauncherInstance(LauncherInstanceRecord& entry) {
    RetireAccessSession(entry.AbiHostServices);
    if (entry.Value == nullptr) {
        return Result<void>::Success();
    }
    const bool cAbi = IsNativeCAbiDescriptor(entry.Descriptor);
    if (!cAbi && entry.Descriptor.PrepareQuiesce == nullptr) {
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
            ToCAbi(WorldHandle{}),
            {0, 0},
        };
        if (entry.Descriptor.CAbiLifecycle.PrepareQuiesce(
                entry.Descriptor.CAbiLifecycle.Context,
                entry.Value.get(),
                &context,
                &error) != 0 &&
            entry.Descriptor.CAbiLifecycle.CommitQuiesce(
                entry.Descriptor.CAbiLifecycle.Context,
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
            code.empty() ? "launcher.c_quiesce_failed" : std::move(code),
            message.empty()
                ? "A C ABI static Launcher rejected quiescence."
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
    if (entry.Descriptor.PrepareQuiesce(
            entry.Value.get(), &context, &error) != 0 &&
        entry.Descriptor.CommitQuiesce(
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
        code.empty() ? "launcher.quiesce_failed" : std::move(code),
        message.empty() ? "A static Launcher rejected quiescence."
                        : std::move(message));
}

Result<std::vector<std::uint8_t>> CaptureLauncherState(
    const LauncherInstanceRecord& entry, BudgetReservation* budget, std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    std::vector<std::uint8_t> state;
    CaptureWriteContext sink{state, budget};
    sink.MaximumBytes = maximumBytes;
    sink.MaximumTotalBytes = maximumTotalBytes;
    if (entry.Value == nullptr) {
        return Result<std::vector<std::uint8_t>>::Success(std::move(state));
    }
    if (IsNativeCAbiDescriptor(entry.Descriptor)) {
        return CaptureCAbiState(entry.Descriptor.CAbiLifecycle, entry.Value.get(), budget,
            "launcher.c_state_capture_failed", "A C ABI static Launcher rejected state capture.", maximumBytes, maximumTotalBytes);
    }
    if (entry.Descriptor.CaptureState == nullptr) {
        return Result<std::vector<std::uint8_t>>::Success(std::move(state));
    }
    abi::ObjectStateWriter writer{&sink, [](void* context, const void* data, std::size_t size) noexcept {
        return CaptureWriteContext::Write(context, data, size);
    }};
    abi::ModuleError error{};
    const auto captured = entry.Descriptor.CaptureState(entry.Value.get(), &writer, &error);
    return sink.Finish(captured != 0, Error::FromBuffers(error.Code, error.Message,
        "launcher.state_capture_failed", "A static Launcher rejected state capture."));
}
} // namespace tye::worldmanager_detail

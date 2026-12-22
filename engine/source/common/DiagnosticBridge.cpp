#include <common/include/coreOnly/tye/common/DiagnosticBridge.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tye {
namespace {

void SetBridgeError(
    abi::ModuleError* error,
    std::string_view code,
    std::string_view message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* destination, std::size_t capacity,
                         std::string_view source) {
        const auto size = std::min(capacity - 1, source.size());
        std::memcpy(destination, source.data(), size);
        destination[size] = '\0';
    };
    copy(error->Code, abi::ModuleErrorCodeCapacity, code);
    copy(error->Message, abi::ModuleErrorMessageCapacity, message);
}

bool IsKnownSeverity(Severity severity) noexcept {
    return severity == Severity::Info || severity == Severity::Warning ||
           severity == Severity::RecoverableError ||
           severity == Severity::CoreFatal;
}

bool IsKnownSubjectKind(abi::DiagnosticSubjectKind kind) noexcept {
    return kind == abi::DiagnosticSubjectKind::Module ||
           kind == abi::DiagnosticSubjectKind::World ||
           kind == abi::DiagnosticSubjectKind::Command ||
           kind == abi::DiagnosticSubjectKind::Ticket ||
           kind == abi::DiagnosticSubjectKind::Binding;
}

bool IsReservedCode(std::string_view code) noexcept {
    constexpr std::array prefixes{
        "bootstrap.", "code_owner.", "diagnostic.", "executor.",
        "hot_reload.", "kernel.", "module.", "module_manifest.",
        "project.", "resource.", "runtime.", "runtime_config.",
        "runtime_module.", "scheduler.", "system_host.", "world.",
    };
    return std::any_of(prefixes.begin(), prefixes.end(), [&](const char* value) {
        return code.starts_with(value);
    });
}

bool ValidCommandSubject(const abi::DiagnosticSubjectView& subject) noexcept {
    const auto slot = static_cast<std::uint32_t>(subject.Values[1]);
    const auto generation = static_cast<std::uint32_t>(subject.Values[1] >> 32u);
    return subject.StructSize >= sizeof(abi::DiagnosticSubjectView) &&
           subject.Reserved0 == 0 && subject.Reserved1 == 0 &&
           subject.Values[0] != 0 && slot != 0 && generation != 0 &&
           subject.Values[3] == 0;
}

void SetCAbiBridgeError(
    TyeAbiModuleError* error,
    const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* destination, std::size_t capacity,
                         const char* source) noexcept {
        if (capacity == 0 || source == nullptr) return;
        const auto size = std::min(std::strlen(source), capacity - 1);
        std::memcpy(destination, source, size);
        destination[size] = '\0';
    };
    copy(error->Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY, code);
    copy(error->Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY, message);
}

bool AllZero(const std::uint64_t (&values)[2]) noexcept {
    return values[0] == 0 && values[1] == 0;
}

std::uint32_t TYE_ABI_CALL EmitCAbiDiagnostic(
    void* context,
    const TyeAbiDiagnosticEvent* event,
    TyeAbiModuleError* error) noexcept {
    if (error != nullptr) *error = {};
    if (context == nullptr || event == nullptr) {
        SetCAbiBridgeError(
            error,
            "diagnostic.c_abi_invalid_view",
            "The C ABI diagnostic context and event must be non-null.");
        return 0;
    }
    if (event->StructSize < sizeof(TyeAbiDiagnosticEvent) ||
        event->Reserved0 != 0 || !AllZero(event->Reserved) ||
        event->Severity > static_cast<std::uint32_t>(Severity::CoreFatal) ||
        event->Code == 0 || event->CodeName.Size == 0 ||
        event->CodeName.Size > abi::DiagnosticCodeNameCapacity ||
        event->Message.Size > abi::DiagnosticMessageCapacity ||
        event->CodeName.Data == nullptr ||
        ((event->Message.Data == nullptr) != (event->Message.Size == 0)) ||
        event->SubjectCount > abi::DiagnosticMaximumSubjects ||
        (event->Subjects == nullptr && event->SubjectCount != 0)) {
        SetCAbiBridgeError(
            error,
            "diagnostic.c_abi_invalid_view",
            "The C ABI diagnostic event contains an invalid field or reserved value.");
        return 0;
    }

    std::array<abi::DiagnosticSubjectView, abi::DiagnosticMaximumSubjects>
        subjects{};
    for (std::uint32_t index = 0; index < event->SubjectCount; ++index) {
        const auto& source = event->Subjects[index];
        if (source.StructSize < sizeof(TyeAbiDiagnosticSubject) ||
            source.Kind < static_cast<std::uint32_t>(
                              abi::DiagnosticSubjectKind::Module) ||
            source.Kind > static_cast<std::uint32_t>(
                              abi::DiagnosticSubjectKind::Binding) ||
            !AllZero(source.Reserved)) {
            SetCAbiBridgeError(
                error,
                "diagnostic.c_abi_invalid_subject",
                "The C ABI diagnostic subject contains an invalid field or reserved value.");
            return 0;
        }
        auto& target = subjects[index];
        target.StructSize = sizeof(target);
        target.Kind = static_cast<abi::DiagnosticSubjectKind>(source.Kind);
        std::copy(
            std::begin(source.Values), std::end(source.Values),
            std::begin(target.Values));
    }

    abi::ModuleDiagnosticEventView converted{};
    converted.StructSize = sizeof(converted);
    converted.Level = static_cast<Severity>(event->Severity);
    converted.Code = event->Code;
    converted.CodeName = {
        event->CodeName.Data,
        static_cast<std::uint32_t>(event->CodeName.Size),
        0};
    converted.Message = {
        event->Message.Data,
        static_cast<std::uint32_t>(event->Message.Size),
        0};
    converted.Subjects =
        event->SubjectCount == 0 ? nullptr : subjects.data();
    converted.SubjectCount = event->SubjectCount;

    abi::ModuleError convertedError{};
    auto api = static_cast<DiagnosticBridge*>(context)->Api();
    const auto emitted =
        api.Emit(api.Context, &converted, &convertedError);
    if (emitted == 0) {
        SetCAbiBridgeError(
            error, convertedError.Code, convertedError.Message);
    }
    return emitted;
}

}  // namespace

TyeAbiDiagnosticHostApi MakeCAbiDiagnosticHostApi(
    DiagnosticBridge* bridge) noexcept {
    TyeAbiDiagnosticHostApi result{};
    if (bridge == nullptr) return result;
    result.StructSize = sizeof(result);
    result.InterfaceVersion = abi::DiagnosticHostApiVersion;
    result.ContractHash = abi::DiagnosticHostApiContractHash;
    result.Context = bridge;
    result.Emit = &EmitCAbiDiagnostic;
    return result;
}

DiagnosticBridge::DiagnosticBridge(
    EventLog& events,
    ModuleGenerationOwner owner,
    WorldHandle world,
    TypeId component,
    DiagnosticPhase phase) noexcept
    : _events(&events),
      _producer{DiagnosticOrigin::Module, component, owner, world},
      _phase(phase) {}

abi::DiagnosticHostApi DiagnosticBridge::Api() noexcept {
    abi::DiagnosticHostApi result;
    result.StructSize = sizeof(abi::DiagnosticHostApi);
    result.InterfaceVersion = abi::DiagnosticHostApiVersion;
    result.Context = this;
    result.Emit = &DiagnosticBridge::Emit;
    return result;
}

void DiagnosticBridge::SetPhase(DiagnosticPhase phase) noexcept {
    _phase.store(phase, std::memory_order_release);
}

void DiagnosticBridge::BeginQuiesce() noexcept {
    std::lock_guard lock(_mutex);
    if (_state == DiagnosticBridgeState::Open) {
        _state = DiagnosticBridgeState::Quiescing;
    }
}

void DiagnosticBridge::AbortQuiesce() noexcept {
    std::lock_guard lock(_mutex);
    if (_state == DiagnosticBridgeState::Quiescing) {
        _state = DiagnosticBridgeState::Open;
    }
}

void DiagnosticBridge::CloseCallbacksAndWait() noexcept {
    std::unique_lock lock(_mutex);
    _state = DiagnosticBridgeState::Closed;
    _condition.wait(lock, [this] { return _callbackBodiesInFlight == 0; });
}

DiagnosticBridgeState DiagnosticBridge::State() const noexcept {
    std::lock_guard lock(_mutex);
    return _state;
}

bool DiagnosticBridge::ClaimCallback() noexcept {
    std::lock_guard lock(_mutex);
    if (_state == DiagnosticBridgeState::Closed) return false;
    ++_callbackBodiesInFlight;
    return true;
}

void DiagnosticBridge::ReleaseCallback() noexcept {
    std::lock_guard lock(_mutex);
    if (--_callbackBodiesInFlight == 0 &&
        _state == DiagnosticBridgeState::Closed) {
        _condition.notify_all();
    }
}

std::uint32_t DiagnosticBridge::Emit(
    void* context,
    const abi::ModuleDiagnosticEventView* event,
    abi::ModuleError* outError) noexcept {
    if (outError != nullptr) *outError = {};
    if (context == nullptr || event == nullptr) {
        SetBridgeError(
            outError, "diagnostic.invalid_view",
            "Diagnostic context and event view must be non-null.");
        return 0;
    }
    return static_cast<DiagnosticBridge*>(context)->Emit(*event, outError);
}

std::uint32_t DiagnosticBridge::Emit(
    const abi::ModuleDiagnosticEventView& event,
    abi::ModuleError* outError) noexcept {
    if (!ClaimCallback()) {
        SetBridgeError(
            outError, "diagnostic.bridge_closed",
            "The diagnostic producer has already been retired.");
        return 0;
    }
    struct ClaimGuard final {
        DiagnosticBridge* Bridge;
        ~ClaimGuard() { Bridge->ReleaseCallback(); }
    } guard{this};

    if (event.StructSize < sizeof(abi::ModuleDiagnosticEventView) ||
        event.Reserved0 != 0 || event.Reserved1 != 0 ||
        event.Reserved2 != 0 || event.Reserved3 != 0 ||
        !IsKnownSeverity(event.Level) || event.Code == 0 ||
        event.CodeName.Size == 0 ||
        event.CodeName.Size > abi::DiagnosticCodeNameCapacity ||
        event.Message.Size > abi::DiagnosticMessageCapacity ||
        event.CodeName.Reserved != 0 || event.Message.Reserved != 0 ||
        event.CodeName.Data == nullptr ||
        ((event.Message.Data == nullptr) != (event.Message.Size == 0)) ||
        (event.Subjects == nullptr && event.SubjectCount != 0)) {
        SetBridgeError(
            outError, "diagnostic.invalid_view",
            "The diagnostic event contains an invalid field or reserved value.");
        return 0;
    }
    if (event.Level == Severity::CoreFatal) {
        SetBridgeError(
            outError, "diagnostic.severity_forbidden",
            "Modules must report fatal execution through CommandResult.");
        return 0;
    }
    const std::string_view codeName(event.CodeName.Data, event.CodeName.Size);
    if (MakeTypeId(codeName) != event.Code || IsReservedCode(codeName)) {
        SetBridgeError(
            outError,
            MakeTypeId(codeName) != event.Code
                ? "diagnostic.code_mismatch"
                : "diagnostic.code_namespace_reserved",
            MakeTypeId(codeName) != event.Code
                ? "Diagnostic Code must equal MakeTypeId(CodeName)."
                : "Modules cannot emit codes in a kernel-owned namespace.");
        return 0;
    }

    const auto automaticSubjects =
        static_cast<std::size_t>(_producer.Module.IsValid()) +
        static_cast<std::size_t>(_producer.World.IsValid());
    if (event.SubjectCount > abi::DiagnosticMaximumSubjects ||
        automaticSubjects + event.SubjectCount >
            abi::DiagnosticMaximumSubjects) {
        SetBridgeError(
            outError, "diagnostic.subject_limit_exceeded",
            "Automatic and submitted diagnostic subjects exceed the ABI limit.");
        return 0;
    }

    try {
        std::array<DiagnosticSubject, abi::DiagnosticMaximumSubjects> subjects{};
        std::size_t subjectCount = 0;
        if (_producer.Module.IsValid()) {
            subjects[subjectCount++] = Event::ToSubject(
                abi::MakeModuleSubject(_producer.Module),
                DiagnosticSubjectTrust::HostVerified);
        }
        if (_producer.World.IsValid()) {
            subjects[subjectCount++] = Event::ToSubject(
                abi::MakeWorldSubject(_producer.World),
                DiagnosticSubjectTrust::HostVerified);
        }
        for (std::uint32_t index = 0; index < event.SubjectCount; ++index) {
            const auto& source = event.Subjects[index];
            if (!IsKnownSubjectKind(source.Kind)) {
                SetBridgeError(
                    outError, "diagnostic.invalid_subject",
                    "The diagnostic subject kind is not part of ABI 13.");
                return 0;
            }
            if (source.Kind != abi::DiagnosticSubjectKind::Command) {
                SetBridgeError(
                    outError, "diagnostic.subject_forbidden",
                    "Modules may submit only claimed Command subjects.");
                return 0;
            }
            if (!ValidCommandSubject(source)) {
                SetBridgeError(
                    outError, "diagnostic.invalid_subject",
                    "The Command subject has an invalid layout or identity.");
                return 0;
            }
            subjects[subjectCount++] = Event::ToSubject(
                source, DiagnosticSubjectTrust::ModuleClaimed);
        }

        auto accepted = _events->Emit(Event::FromModuleFixed(
            event.Level,
            _phase.load(std::memory_order_acquire),
            _producer,
            codeName,
            event.Message.Size == 0
                ? std::string_view{}
                : std::string_view(event.Message.Data, event.Message.Size),
            std::span(subjects.data(), subjectCount)));
        if (!accepted) {
            SetBridgeError(
                outError, "diagnostic.revision_exhausted",
                "The host diagnostic revision space is exhausted.");
            return 0;
        }
        return 1;
    } catch (...) {
        SetBridgeError(
            outError, "diagnostic.emit_failed",
            "The host could not retain the diagnostic event.");
        return 0;
    }
}

}  // namespace tye

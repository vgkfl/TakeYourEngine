#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <string_view>
#include <thread>
#include <vector>

#include <common/include/coreOnly/tye/common/DiagnosticBridge.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace {

using namespace tye;

std::atomic<bool> FailNextDiagnosticStorage{false};

bool InjectDiagnosticStorageFailure() noexcept {
    return FailNextDiagnosticStorage.exchange(false, std::memory_order_acq_rel);
}

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

abi::ModuleDiagnosticEventView ValidEvent(
    const abi::DiagnosticSubjectView* subjects = nullptr,
    std::uint32_t subjectCount = 0) {
    constexpr std::string_view code = "test.module.diagnostic";
    constexpr std::string_view message = "module diagnostic";
    abi::ModuleDiagnosticEventView event;
    event.StructSize = sizeof(event);
    event.Level = Severity::Warning;
    event.Code = MakeTypeId(code);
    event.CodeName = {code.data(), static_cast<std::uint32_t>(code.size()), 0};
    event.Message = {
        message.data(), static_cast<std::uint32_t>(message.size()), 0};
    event.Subjects = subjects;
    event.SubjectCount = subjectCount;
    return event;
}

std::string_view ErrorCode(const abi::ModuleError& error) {
    return error.Code;
}

void TestHandleAndSubjectEncoding() {
    constexpr ModuleHandle module{7, 3};
    constexpr auto encoded = abi::EncodeDiagnosticHandle(module);
    static_assert(encoded == (std::uint64_t{3} << 32u | 7));
    static_assert(abi::DecodeDiagnosticHandle<ModuleHandle>(encoded) == module);
    static_assert(abi::EncodeDiagnosticHandle(ModuleHandle{}) == 0);
    static_assert(!abi::DecodeDiagnosticHandle<ModuleHandle>(0).IsValid());

    constexpr auto binding = abi::MakeWorldModuleBindingSubject(
        WorldHandle{5, 2}, module, 11);
    static_assert(binding.Values[0] ==
                  MakeTypeId("tye.binding.world_module"));
    static_assert(binding.Values[1] == (std::uint64_t{2} << 32u | 5));
    static_assert(binding.Values[2] == encoded);
    static_assert(binding.Values[3] == 11);
}

void TestTrustedOriginAndSubjects() {
    EventLog events;
    const ModuleGenerationOwner owner{ModuleHandle{7, 3}, 19};
    const WorldHandle world{5, 2};
    DiagnosticBridge bridge(
        events,
        owner,
        world,
        MakeTypeId("test.module.component"),
        DiagnosticPhase::Runtime);
    auto api = bridge.Api();
    const auto command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{31, 4, 6}, 2});
    const auto event = ValidEvent(&command, 1);
    abi::ModuleError error{};
    Require(api.Emit(api.Context, &event, &error) == 1,
            "A valid module diagnostic was rejected.");
    auto emptyMessage = ValidEvent();
    emptyMessage.Message = {};
    Require(api.Emit(api.Context, &emptyMessage, &error) == 1,
            "The canonical empty diagnostic message was rejected.");

    const auto snapshot = events.Reader().Snapshot();
    Require(snapshot.Events.size() == 2,
            "Valid module diagnostics were not retained.");
    const auto& stored = snapshot.Events.front();
    Require(stored.Producer.Origin == DiagnosticOrigin::Module &&
                stored.Producer.Module == owner &&
                stored.Producer.World == world &&
                stored.CodeId == event.Code &&
                stored.Subjects.size() == 3,
            "The host did not freeze the diagnostic producer identity.");
    Require(stored.Subjects[0].Kind == abi::DiagnosticSubjectKind::Module &&
                stored.Subjects[0].Trust ==
                    DiagnosticSubjectTrust::HostVerified &&
                stored.Subjects[1].Kind == abi::DiagnosticSubjectKind::World &&
                stored.Subjects[1].Trust ==
                    DiagnosticSubjectTrust::HostVerified &&
                stored.Subjects[2].Kind == abi::DiagnosticSubjectKind::Command &&
                stored.Subjects[2].Trust ==
                    DiagnosticSubjectTrust::ModuleClaimed,
            "Automatic and claimed diagnostic subjects lost their trust level.");
}

void TestAuthorityAndSeverityRejection() {
    EventLog events;
    DiagnosticBridge bridge(
        events,
        ModuleGenerationOwner{ModuleHandle{1, 1}, 1},
        WorldHandle{2, 1},
        MakeTypeId("test.module.component"),
        DiagnosticPhase::Runtime);
    auto api = bridge.Api();

    const std::array forbidden{
        abi::MakeModuleSubject(
            ModuleGenerationOwner{ModuleHandle{1, 1}, 1}),
        abi::MakeWorldSubject(WorldHandle{2, 1}),
        abi::MakeTicketSubject(ModuleHandle{1, 1}, 3),
        abi::MakeWorldModuleBindingSubject(
            WorldHandle{2, 1}, ModuleHandle{1, 1}, 4),
    };
    for (const auto& subject : forbidden) {
        auto event = ValidEvent(&subject, 1);
        abi::ModuleError error{};
        Require(api.Emit(api.Context, &event, &error) == 0 &&
                    ErrorCode(error) == "diagnostic.subject_forbidden",
                "A module forged a host-authoritative diagnostic subject.");
    }

    auto fatal = ValidEvent();
    fatal.Level = Severity::CoreFatal;
    abi::ModuleError error{};
    Require(api.Emit(api.Context, &fatal, &error) == 0 &&
                ErrorCode(error) == "diagnostic.severity_forbidden",
            "A module emitted CoreFatal directly.");

    constexpr std::string_view reserved = "runtime.module_forgery";
    auto reservedEvent = ValidEvent();
    reservedEvent.Code = MakeTypeId(reserved);
    reservedEvent.CodeName = {
        reserved.data(), static_cast<std::uint32_t>(reserved.size()), 0};
    error = {};
    Require(api.Emit(api.Context, &reservedEvent, &error) == 0 &&
                ErrorCode(error) ==
                    "diagnostic.code_namespace_reserved",
            "A module emitted a diagnostic in a kernel-owned namespace.");
    Require(events.Stats().Retained == 0,
            "A rejected module diagnostic was partially retained.");
}

void TestMalformedViewsAndSubjectLimit() {
    EventLog events;
    DiagnosticBridge bridge(
        events,
        ModuleGenerationOwner{ModuleHandle{1, 1}, 1},
        WorldHandle{2, 1},
        MakeTypeId("test.module.component"),
        DiagnosticPhase::Runtime);
    auto api = bridge.Api();
    const auto expectInvalid = [&](abi::ModuleDiagnosticEventView event,
                                   std::string_view code) {
        abi::ModuleError error{};
        Require(api.Emit(api.Context, &event, &error) == 0 &&
                    ErrorCode(error) == code,
                "A malformed diagnostic view was accepted or misclassified.");
    };

    abi::ModuleError nullError{};
    Require(api.Emit(nullptr, nullptr, &nullError) == 0 &&
                ErrorCode(nullError) == "diagnostic.invalid_view",
            "A null diagnostic context/view was accepted.");

    auto event = ValidEvent();
    event.StructSize = sizeof(event) - 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Reserved0 = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Reserved1 = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Reserved2 = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Code = 0;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.CodeName.Data = nullptr;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Message.Data = nullptr;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Message.Size = 0;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Level = static_cast<Severity>(255);
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Reserved3 = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.CodeName.Reserved = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Message.Reserved = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.CodeName.Size = abi::DiagnosticCodeNameCapacity + 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Message.Size = abi::DiagnosticMessageCapacity + 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    event.Subjects = nullptr;
    event.SubjectCount = 1;
    expectInvalid(event, "diagnostic.invalid_view");
    event = ValidEvent();
    ++event.Code;
    expectInvalid(event, "diagnostic.code_mismatch");

    auto command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.Kind = static_cast<abi::DiagnosticSubjectKind>(999);
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");
    command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.StructSize = sizeof(command) - 1;
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");
    command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.Reserved0 = 1;
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");
    command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.Reserved1 = 1;
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");
    command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.Values[0] = 0;
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");
    command = abi::MakeCommandSubject(
        ExecutionNodeId{LogicalCommandId{9, 2, 3}, 1});
    command.Values[3] = 1;
    event = ValidEvent(&command, 1);
    expectInvalid(event, "diagnostic.invalid_subject");

    std::array<abi::DiagnosticSubjectView, 7> commands;
    for (std::size_t index = 0; index < commands.size(); ++index) {
        commands[index] = abi::MakeCommandSubject(ExecutionNodeId{
            LogicalCommandId{9, static_cast<std::uint32_t>(index + 1), 3},
            0});
    }
    event = ValidEvent(commands.data(), commands.size());
    expectInvalid(event, "diagnostic.subject_limit_exceeded");
    Require(events.Stats().Retained == 0,
            "Malformed diagnostics changed the retained event window.");
}

void TestBridgeQuiesceCloseAndConcurrentEmit() {
    EventLog events;
    DiagnosticBridge bridge(
        events,
        ModuleGenerationOwner{ModuleHandle{1, 1}, 1},
        {},
        MakeTypeId("test.module.component"),
        DiagnosticPhase::Runtime);
    auto api = bridge.Api();
    const auto event = ValidEvent();

    bridge.BeginQuiesce();
    bridge.SetPhase(DiagnosticPhase::Destroy);
    abi::ModuleError error{};
    Require(api.Emit(api.Context, &event, &error) == 1,
            "A module destructor could not emit before bridge closure.");

    std::atomic<bool> start{false};
    std::atomic<std::size_t> accepted{0};
    std::vector<std::thread> writers;
    for (std::size_t index = 0; index < 4; ++index) {
        writers.emplace_back([&] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (std::size_t attempt = 0; attempt < 100; ++attempt) {
                abi::ModuleError threadError{};
                if (api.Emit(api.Context, &event, &threadError) != 0) {
                    accepted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    start.store(true, std::memory_order_release);
    bridge.CloseCallbacksAndWait();
    for (auto& writer : writers) writer.join();
    Require(bridge.State() == DiagnosticBridgeState::Closed,
            "Diagnostic bridge did not reach Closed after waiting for Emit.");
    error = {};
    Require(api.Emit(api.Context, &event, &error) == 0 &&
                ErrorCode(error) == "diagnostic.bridge_closed",
            "A closed diagnostic bridge accepted a saved API call.");

    const auto snapshot = events.Reader().Snapshot();
    Require(!snapshot.Events.empty() &&
                snapshot.Events.front().Phase == DiagnosticPhase::Destroy &&
                snapshot.Events.size() == accepted.load() + 1,
            "Concurrent bridge retirement lost an accepted Emit claim.");
}

void TestBridgeClassifiesStorageFailure() {
    EventLog events;
    DiagnosticBridge bridge(
        events,
        ModuleGenerationOwner{ModuleHandle{1, 1}, 1},
        {},
        MakeTypeId("test.module.component"),
        DiagnosticPhase::Runtime);
    auto api = bridge.Api();
    const auto event = ValidEvent();

    event_log_test::SetStorageFailureHook(&InjectDiagnosticStorageFailure);
    FailNextDiagnosticStorage.store(true, std::memory_order_release);
    abi::ModuleError error{};
    const auto emitted = api.Emit(api.Context, &event, &error);
    event_log_test::SetStorageFailureHook(nullptr);
    Require(emitted == 0 && ErrorCode(error) == "diagnostic.emit_failed" &&
                events.Stats().Retained == 0 &&
                events.Stats().NextRevision == 1 &&
                !events.Stats().RevisionExhausted,
            "A diagnostic storage failure was committed or misclassified as exhaustion.");

    error = {};
    Require(api.Emit(api.Context, &event, &error) == 1 &&
                events.Snapshot().front().Revision == 1,
            "The diagnostic bridge did not reuse an uncommitted Revision.");
}

unsigned FacilityLockCalls = 0, FailFacilityLock = 1;
void InjectDiagnosticLockFailure() {
    if (++FacilityLockCalls == FailFacilityLock)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test Host diagnostic mutex failure");
}
int ExerciseFatalDiagnosticLock(std::string_view route) {
    EventLog events;
    const auto event = [] {
        return Event::CreateFixed(Severity::Info, DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(MakeTypeId("test.diagnostic.facility")),
            "test.diagnostic.facility", "Host mutex facility probe", {});
    };
    FacilityLockCalls = 0;
    FailFacilityLock = route == "critical" ? 2 : 1;
    event_log_test::SetLockHook(&InjectDiagnosticLockFailure);
    struct Restore {
        ~Restore() { event_log_test::SetLockHook(nullptr); event_log_test::SetStorageFailureHook(nullptr); }
    } restore;
    if (route == "kernel") {
        const auto accepted = events.EmitKernel(event);
        std::cout << "kernel accepted=" << accepted << '\n';
    } else if (route == "critical") {
        event_log_test::SetStorageFailureHook([]() noexcept { return true; });
        const auto accepted = events.EmitCriticalKernel(event);
        std::cout << "critical accepted=" << accepted << " lock_calls=" << FacilityLockCalls << '\n';
    } else if (route == "cabi") {
        DiagnosticBridge bridge(events, ModuleGenerationOwner{ModuleHandle{1,1},1}, {},
            MakeTypeId("test.diagnostic.facility"), DiagnosticPhase::Runtime);
        auto api = MakeCAbiDiagnosticHostApi(&bridge);
        constexpr std::string_view code = "test.diagnostic.facility";
        TyeAbiDiagnosticEvent record{};
        record.StructSize = sizeof(record);
        record.Severity = static_cast<std::uint32_t>(Severity::Info);
        record.Code = MakeTypeId(code); record.CodeName = {code.data(), code.size()};
        TyeAbiModuleError error{};
        const auto accepted = api.Emit(api.Context, &record, &error);
        std::cout << "cabi accepted=" << accepted << " code=" << error.Code << '\n';
    } else if (route == "read") {
        static_cast<void>(events.Reader().Snapshot(1, 1));
    } else if (route == "stats") {
        static_cast<void>(events.Stats());
    } else throw std::runtime_error("Unknown diagnostic facility route.");
    return 42; // A facility failure must never return as an ordinary outcome.
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--fatal-diagnostic-lock")
            return ExerciseFatalDiagnosticLock(argv[2]);
        TestHandleAndSubjectEncoding();
        TestTrustedOriginAndSubjects();
        TestAuthorityAndSeverityRejection();
        TestMalformedViewsAndSubjectLimit();
        TestBridgeQuiesceCloseAndConcurrentEmit();
        TestBridgeClassifiesStorageFailure();
        std::cout << "diagnostic tests passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "diagnostic test failed: " << exception.what() << '\n';
        return 1;
    }
}

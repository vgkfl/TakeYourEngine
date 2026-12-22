#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace reader_storage_probe {
thread_local bool RejectAllocations = false;
thread_local const void* Watched = nullptr;
thread_local tye::BudgetLedger* Ledger = nullptr;
thread_local bool Released = false;
thread_local std::uint64_t ChargedAtRelease = 0;
void Observe(void* pointer) noexcept {
    if (!Watched || pointer != Watched) return;
    Watched = nullptr;
    Released = true;
    ChargedAtRelease = Ledger->Snapshot().Global.ChargedBytes;
}
}

void* operator new(std::size_t bytes) {
    if (reader_storage_probe::RejectAllocations) throw std::bad_alloc{};
    if (void* pointer = std::malloc(std::max<std::size_t>(bytes, 1))) return pointer;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { reader_storage_probe::Observe(pointer); std::free(pointer); }
void operator delete[](void* pointer) noexcept { ::operator delete(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { ::operator delete(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { ::operator delete(pointer); }

namespace {

using namespace tye;

std::atomic<bool> FailNextStorageCommit{false};

bool InjectStorageFailure() noexcept {
    return FailNextStorageCommit.exchange(false, std::memory_order_acq_rel);
}

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

Event TestEvent(Severity level, std::string code, std::string message) {
    return Event::Create(
        level,
        DiagnosticPhase::Runtime,
        DiagnosticProducer{
            DiagnosticOrigin::Kernel,
            MakeTypeId("test.event_log"),
            {},
            {}},
        std::move(code),
        std::move(message),
        {});
}

void TestBoundedConcurrentRetention() {
    constexpr std::size_t threadCount = 4;
    constexpr std::size_t eventsPerThread = 2000;
    EventLog events;
    std::vector<std::thread> writers;
    writers.reserve(threadCount);
    for (std::size_t thread = 0; thread < threadCount; ++thread) {
        writers.emplace_back([&, thread] {
            for (std::size_t index = 0; index < eventsPerThread; ++index) {
                events.Emit(TestEvent(
                    Severity::Info,
                    "test.event." + std::to_string(thread),
                    std::to_string(index)));
            }
        });
    }
    for (auto& writer : writers) writer.join();

    const auto stats = events.Stats();
    Require(
        stats.Capacity ==
                EventLog::DefaultCapacity + EventLog::CriticalCapacity &&
            stats.Retained != 0 &&
            stats.Retained <= stats.Capacity &&
            events.Snapshot().size() == stats.Retained &&
            stats.DroppedCount + stats.Retained ==
                threadCount * eventsPerThread,
        "EventLog did not enforce its bounded concurrent retention contract.");

    const auto retained = events.Reader().Snapshot(stats.OldestRevision);
    Require(retained.Events.size() == stats.Retained &&
                !retained.RevisionGap && !retained.HasMore &&
                retained.ContinuationRevision == retained.NextRevision,
            "A concurrent EventLog snapshot was not internally consistent.");
    for (std::size_t index = 1; index < retained.Events.size(); ++index) {
        Require(retained.Events[index].Revision ==
                    retained.Events[index - 1].Revision + 1,
                "Concurrent EventLog revisions were not strictly monotonic.");
    }

    const auto page = events.Reader().Snapshot(stats.OldestRevision, 17);
    const auto afterRead = events.Stats();
    Require(
        page.Events.size() == 17 &&
            afterRead.Retained == stats.Retained &&
            page.ContinuationRevision == page.Events.back().Revision + 1,
        "EventLog incremental read did not preserve the retained window.");

    EventLog empty;
    const auto emptyStats = empty.Stats();
    Require(emptyStats.Retained == 0 &&
                emptyStats.OldestRevision == emptyStats.NextRevision,
            "An empty EventLog exposed an inconsistent revision window.");
}

void TestRevisionCursorProtocol() {
    EventLog events;
    for (std::size_t index = 0; index < 5; ++index) {
        Require(events.Emit(TestEvent(
                    Severity::Info,
                    "test.cursor",
                    std::to_string(index))),
                "Could not emit a cursor fixture event.");
    }

    const auto first = events.Reader().Snapshot(0, 2);
    Require(first.OldestRevision == 1 && first.NextRevision == 6 &&
                first.Events.size() == 2 &&
                first.Events.front().Revision == 1 &&
                first.ContinuationRevision == 3 && first.HasMore &&
                !first.RevisionGap,
            "The zero/inclusive diagnostic cursor contract changed.");

    const auto zeroMaximum = events.Reader().Snapshot(3, 0);
    Require(zeroMaximum.Events.empty() &&
                zeroMaximum.ContinuationRevision == 3 &&
                zeroMaximum.HasMore && !zeroMaximum.RevisionGap,
            "maximum=0 did not return consistent cursor metadata.");

    const auto completed = events.Reader().Snapshot(3, 10);
    Require(completed.Events.size() == 3 &&
                completed.Events.front().Revision == 3 &&
                completed.ContinuationRevision == completed.NextRevision &&
                !completed.HasMore && !completed.RevisionGap,
            "The inclusive continuation cursor skipped or repeated an event.");

    const auto future = events.Reader().Snapshot(20, 4);
    Require(future.Events.empty() && future.RevisionGap &&
                future.ContinuationRevision == future.NextRevision &&
                !future.HasMore,
            "A future diagnostic cursor did not report a revision gap.");
}

void TestDroppedEvidenceIsIncomplete() {
    EventLog events;
    for (std::size_t index = 0;
         index < EventLog::DefaultCapacity + 32;
         ++index) {
        Require(events.Emit(TestEvent(
                    Severity::Warning,
                    "test.evidence",
                    std::to_string(index))),
                "Could not emit an evidence fixture event.");
    }
    const auto snapshot = events.Reader().Snapshot(1, 4);
    const bool evidenceIncomplete = snapshot.RevisionGap;
    Require(evidenceIncomplete && snapshot.DroppedCount != 0 &&
                !snapshot.Events.empty() &&
                snapshot.Events.front().Revision == snapshot.OldestRevision,
            "A stale long-test cursor was allowed to claim complete evidence.");
}

void TestRevisionExhaustionIsSticky() {
    EventLog events(std::numeric_limits<std::uint64_t>::max() - 1);
    Require(events.Emit(TestEvent(
                Severity::Info,
                "test.exhaustion",
                "last accepted event")),
            "EventLog rejected the last non-overflowing revision.");
    const auto exhausted = events.Stats();
    Require(exhausted.NextRevision ==
                    std::numeric_limits<std::uint64_t>::max() &&
                exhausted.RevisionExhausted,
            "EventLog did not enter sticky revision exhaustion.");
    Require(!events.Emit(TestEvent(
                Severity::Info,
                "test.exhaustion",
                "must be rejected")),
            "EventLog wrapped or reused an exhausted revision.");
    const auto snapshot = events.Reader().Snapshot(
        std::numeric_limits<std::uint64_t>::max() - 1);
    Require(snapshot.RevisionExhausted && snapshot.Events.size() == 1 &&
                snapshot.Events.front().Revision ==
                    std::numeric_limits<std::uint64_t>::max() - 1 &&
                snapshot.ContinuationRevision == snapshot.NextRevision,
            "Revision exhaustion metadata did not match retained evidence.");
}

void TestNewestEventsRemainObservable() {
    EventLog events;
    for (std::size_t index = 0;
         index < EventLog::DefaultCapacity + 32;
         ++index) {
        events.Emit(TestEvent(
            Severity::Warning,
            "test.sequence",
            std::to_string(index)));
    }
    const auto snapshot = events.Snapshot();
    Require(
        !snapshot.empty() &&
            snapshot.size() <= EventLog::DefaultCapacity &&
            snapshot.back().Message ==
                std::to_string(EventLog::DefaultCapacity + 31),
        "EventLog retention did not preserve the newest event.");
}

void TestStorageFailurePreservesRevisionWindow() {
    EventLog events;
    Require(events.Emit(TestEvent(
                Severity::Info,
                "test.storage_failure",
                "retained")),
            "Could not create the storage failure baseline.");
    const auto before = events.Stats();
    const auto retainedBefore = events.Snapshot();

    event_log_test::SetStorageFailureHook(&InjectStorageFailure);
    FailNextStorageCommit.store(true, std::memory_order_release);
    bool failed = false;
    try {
        static_cast<void>(events.Emit(TestEvent(
            Severity::Warning,
            "test.storage_failure",
            "must not commit")));
    } catch (const std::bad_alloc&) {
        failed = true;
    }
    event_log_test::SetStorageFailureHook(nullptr);

    const auto afterFailure = events.Stats();
    const auto retainedAfterFailure = events.Snapshot();
    Require(failed &&
                afterFailure.Retained == before.Retained &&
                afterFailure.OldestRevision == before.OldestRevision &&
                afterFailure.NextRevision == before.NextRevision &&
                afterFailure.DroppedCount == before.DroppedCount &&
                afterFailure.RevisionExhausted == before.RevisionExhausted &&
                retainedAfterFailure.size() == retainedBefore.size() &&
                retainedAfterFailure.front().Revision ==
                    retainedBefore.front().Revision,
            "A non-full EventLog storage failure changed committed state.");

    Require(events.Emit(TestEvent(
                Severity::Info,
                "test.storage_failure",
                "recovered")),
            "EventLog did not recover after an injected storage failure.");
    const auto recovered = events.Snapshot();
    Require(recovered.size() == 2 && recovered.back().Revision == before.NextRevision,
            "EventLog left a Revision hole after storage recovery.");
}

void TestFullWindowStorageFailureDoesNotEvict() {
    EventLog events;
    for (std::size_t index = 0; index < EventLog::DefaultCapacity; ++index) {
        Require(events.Emit(TestEvent(
                    Severity::Info,
                    "test.full_storage_failure",
                    std::to_string(index))),
                "Could not fill the EventLog failure window.");
    }
    const auto before = events.Stats();
    const auto firstRevision = events.Snapshot().front().Revision;

    event_log_test::SetStorageFailureHook(&InjectStorageFailure);
    FailNextStorageCommit.store(true, std::memory_order_release);
    bool failed = false;
    try {
        static_cast<void>(events.Emit(TestEvent(
            Severity::Warning,
            "test.full_storage_failure",
            "must not evict")));
    } catch (const std::bad_alloc&) {
        failed = true;
    }
    event_log_test::SetStorageFailureHook(nullptr);

    const auto afterFailure = events.Stats();
    const auto retainedAfterFailure = events.Snapshot();
    Require(failed &&
                afterFailure.Retained == before.Retained &&
                afterFailure.OldestRevision == before.OldestRevision &&
                afterFailure.NextRevision == before.NextRevision &&
                afterFailure.DroppedCount == before.DroppedCount &&
                !retainedAfterFailure.empty() &&
                retainedAfterFailure.front().Revision == firstRevision,
            "A full EventLog evicted evidence before storage committed.");

    Require(events.Emit(TestEvent(
                Severity::Info,
                "test.full_storage_failure",
                "recovered")),
            "A full EventLog did not recover after storage failure.");
    const auto recovered = events.Reader().Snapshot();
    Require(recovered.DroppedCount == EventLog::DefaultCapacity / 4 &&
                recovered.NextRevision == before.NextRevision + 1 &&
                !recovered.Events.empty() &&
                recovered.Events.back().Revision == before.NextRevision,
            "A recovered full EventLog did not commit one contiguous Revision.");
    for (std::size_t index = 1; index < recovered.Events.size(); ++index) {
        Require(recovered.Events[index].Revision ==
                    recovered.Events[index - 1].Revision + 1,
                "A full EventLog recovery exposed an internal Revision hole.");
    }
}

void TestKernelEmissionFailureIsContained() {
    EventLog events;
    const auto before = events.Stats();

    event_log_test::SetStorageFailureHook(&InjectStorageFailure);
    FailNextStorageCommit.store(true, std::memory_order_release);
    Require(!events.EmitKernel([&] {
                return TestEvent(
                    Severity::Warning,
                    "test.kernel_emit_failure",
                    "storage failure");
            }),
            "Kernel diagnostic storage failure escaped its noexcept boundary.");
    event_log_test::SetStorageFailureHook(nullptr);
    Require(!events.EmitKernel([]() -> Event { throw std::bad_alloc{}; }),
            "Kernel diagnostic construction failure escaped its noexcept boundary.");

    const auto failed = events.Reader().Snapshot();
    Require(failed.Events.empty() &&
                failed.NextRevision == before.NextRevision &&
                failed.DroppedCount == before.DroppedCount &&
                failed.FailedEmitCount == 2,
            "Kernel diagnostic failure changed evidence or was not counted.");
    Require(events.EmitKernel([&] {
                return TestEvent(
                    Severity::Info,
                    "test.kernel_emit_failure",
                    "recovered");
            }),
            "Kernel diagnostics did not recover after isolated failures.");
    const auto recovered = events.Reader().Snapshot();
    Require(recovered.Events.size() == 1 &&
                recovered.Events.front().Revision == before.NextRevision &&
                recovered.FailedEmitCount == 2,
            "Kernel diagnostic recovery did not preserve a contiguous Revision.");
}

void TestFixedSubjectStorageRejectsOverflow() {
    std::vector<DiagnosticSubject> subjects(
        DiagnosticSubjects::Capacity + 1);
    bool rejected = false;
    try {
        static_cast<void>(Event::Create(
            Severity::Info,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(MakeTypeId("test.event_log")),
            "test.subject_overflow",
            "must be rejected",
            std::move(subjects)));
    } catch (const std::length_error&) {
        rejected = true;
    }
    Require(
        rejected,
        "Event creation silently truncated subjects beyond the fixed capacity.");
}

void TestFixedTextAndCriticalFallback() {
    EventLog events;
    bool rejected = false;
    try {
        static_cast<void>(Event::Create(
            Severity::Info,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(MakeTypeId("test.event_log")),
            std::string(abi::DiagnosticCodeNameCapacity + 1, 'x'),
            "must be rejected",
            {}));
    } catch (const std::length_error&) {
        rejected = true;
    }
    Require(rejected && events.Stats().NextRevision == 1,
            "Oversized retained diagnostic text was truncated or committed.");

    auto longMessage = Event::Create(
        Severity::Warning,
        DiagnosticPhase::Runtime,
        KernelDiagnosticProducer(MakeTypeId("test.event_log")),
        "test.message_truncated",
        std::string(abi::DiagnosticMessageCapacity + 1, 'm'),
        {});
    Require(longMessage.MessageTruncated &&
                longMessage.Message.size() ==
                    abi::DiagnosticMessageCapacity &&
                longMessage.Code == "test.message_truncated",
            "A bounded diagnostic message lost its stable error identity or hid truncation.");

    event_log_test::SetStorageFailureHook(&InjectStorageFailure);
    FailNextStorageCommit.store(true, std::memory_order_release);
    Require(events.EmitKernel([&] {
                return TestEvent(
                    Severity::CoreFatal,
                    "test.critical_fallback",
                    "critical evidence");
            }),
            "A critical kernel diagnostic did not use its fixed fallback slot.");
    event_log_test::SetStorageFailureHook(nullptr);
    const auto critical = events.Reader().Snapshot();
    Require(critical.Events.size() == 1 &&
                critical.Events.front().Code ==
                    "test.critical_fallback" &&
                critical.Events.front().Revision == 1 &&
                critical.FailedEmitCount == 0 &&
                events.Stats().CriticalRetained == 1,
            "Critical fallback evidence was lost, duplicated or miscounted.");
}

void TestDiagnosticBudgetAndReaderScratch() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(created),
            "Could not create the diagnostic budget fixture.");
    auto budget = std::move(created).Value();
    const auto diagnostic =
        BudgetSubsystemIndex(BudgetSubsystem::Diagnostic);
    {
        EventLog events;
        Require(static_cast<bool>(events.BindBudget(*budget)),
                "EventLog could not reserve its fixed diagnostic storage.");
        const auto retainedCharge =
            budget->Snapshot().Subsystems[diagnostic].ChargedBytes;
        Require(retainedCharge >=
                    sizeof(Event) *
                        (EventLog::DefaultCapacity +
                         budget->Config().CriticalDiagnosticSlots),
                "Fixed normal and critical diagnostic storage was not charged.");
        Require(events.Emit(TestEvent(
                    Severity::Info,
                    "test.reader_budget",
                    "reader scratch")),
                "Could not emit the reader budget fixture.");
        {
            auto snapshot = events.Reader().Snapshot();
            Require(snapshot.Complete && snapshot.Events.size() == 1 &&
                        snapshot.Events.BudgetBytes() != 0 &&
                        budget->Snapshot()
                                .Subsystems[diagnostic]
                                .ChargedBytes > retainedCharge,
                    "A diagnostic reader did not retain its bounded scratch reservation.");
        }
        Require(budget->Snapshot().Subsystems[diagnostic].ChargedBytes ==
                    retainedCharge,
                "Diagnostic reader scratch was not released with its snapshot.");
    }
    Require(budget->Snapshot().Subsystems[diagnostic].ChargedBytes == 0,
            "EventLog destruction did not release fixed diagnostic storage.");

    DiagnosticSnapshot detachedSnapshot;
    {
        auto detachedBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(detachedBudget.IsSuccess(),
                "Could not create the detached snapshot budget fixture.");
        EventLog detachedEvents;
        Require(detachedEvents.BindBudget(*detachedBudget.Value()) &&
                    detachedEvents.Emit(TestEvent(
                        Severity::Info,
                        "test.detached_reader",
                        "outlives ledger")),
                "Could not initialize the detached snapshot fixture.");
        detachedSnapshot = detachedEvents.Reader().Snapshot();
        Require(detachedSnapshot.Events.BudgetBytes() != 0,
                "Detached diagnostic snapshot did not retain its scratch token.");
    }
    detachedSnapshot = {};

    auto rejectingConfig = BudgetLedgerConfig::Defaults();
    rejectingConfig.DiagnosticReaderScratchLimit = 1;
    auto rejecting = BudgetLedger::Create(rejectingConfig);
    Require(static_cast<bool>(rejecting),
            "Could not create the rejecting reader budget fixture.");
    EventLog rejectedEvents;
    Require(static_cast<bool>(rejectedEvents.BindBudget(*rejecting.Value())) &&
                rejectedEvents.Emit(TestEvent(
                    Severity::Info,
                    "test.reader_rejected",
                    "reader scratch")),
            "Could not initialize the rejecting reader fixture.");
    const auto rejected = rejectedEvents.Reader().Snapshot();
    Require(!rejected.Complete && rejected.Events.empty() &&
                rejected.BudgetRejectedCount == 1 &&
                rejectedEvents.Stats().Retained == 1,
            "Reader scratch rejection changed retained evidence or was not counted.");
}

void TestCriticalWindowCapacitiesAndMerge() {
    for (std::size_t capacity : {1u, 2u, 3u, 4u, 5u, 7u, 8u, 32u, 64u}) {
        auto config = BudgetLedgerConfig::Defaults();
        config.CriticalDiagnosticSlots = capacity;
        auto created = BudgetLedger::Create(config);
        Require(created.IsSuccess(), "critical window config rejected");
        auto budget = std::move(created).Value();
        auto events = std::make_unique<EventLog>();
        Require(events->BindBudget(*budget).IsSuccess(), "critical window bind failed");
        event_log_test::SetStorageFailureHook(&InjectStorageFailure);
        std::size_t emitted = 0;
        for (std::size_t index = 0; index < capacity * 4 + 5; ++index) {
            FailNextStorageCommit.store(true);
            Require(events->EmitCriticalKernel([] {
                return Event::CreateFixed(Severity::CoreFatal, DiagnosticPhase::Shutdown,
                    KernelDiagnosticProducer(MakeTypeId("test.critical_window")),
                    "test.critical_capacity", "critical evidence", {});
            }), "critical fallback failed");
            ++emitted;
            Require(events->Stats().CriticalRetained <= capacity,
                    "critical ring retained more events than configured slots");
            if (index % 3 == 0) {
                Require(events->Emit(TestEvent(Severity::Info, "test.normal_merge", "normal evidence")),
                        "normal merge event failed");
                ++emitted;
            }
        }
        event_log_test::SetStorageFailureHook(nullptr);
        const auto stats = events->Stats();
        const auto snapshot = events->Reader().Snapshot();
        Require(snapshot.Complete && snapshot.Events.size() == stats.Retained &&
                stats.Retained + stats.DroppedCount == emitted && !snapshot.HasMore &&
                snapshot.ContinuationRevision == stats.NextRevision,
                "critical/normal merge lost retention or cursor accounting");
        for (std::size_t index = 1; index < snapshot.Events.size(); ++index)
            Require(snapshot.Events[index - 1].Revision < snapshot.Events[index].Revision,
                    "critical/normal merge duplicated or reordered a revision");
    }
}

void TestReaderStorageOwnsBudget() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "create shared diagnostic storage budget");
    auto budget = std::move(created).Value();
    auto events = std::make_unique<EventLog>();
    Require(events->BindBudget(*budget) && events->Emit(TestEvent(Severity::Info,
        "test.shared_reader", "retained event")), "initialize shared diagnostic storage");
    const auto baseline = budget->Snapshot().Global.ChargedBytes;
    auto page = events->Reader().Snapshot();
    const auto charge = page.Events.BudgetBytes();
    Require(charge == sizeof(Event), "reader did not charge the exact event buffer");
    reader_storage_probe::RejectAllocations = true;
    auto copy = page;
    DiagnosticSnapshot assigned;
    assigned = copy;
    auto extracted = std::move(page.Events);
    reader_storage_probe::RejectAllocations = false;
    static_assert(std::is_same_v<decltype(extracted[0]), const Event&>);
    Require(copy.Events.data() == extracted.data() && assigned.Events.data() == extracted.data() &&
        budget->Snapshot().Global.ChargedBytes == baseline + charge,
        "copying diagnostic snapshots duplicated uncharged bytes");
    page = {}; copy = {}; assigned = {};
    Require(extracted.size() == 1 && budget->Snapshot().Global.ChargedBytes == baseline + charge,
        "extracting events separated their budget from their storage");
    reader_storage_probe::Ledger = budget.get();
    reader_storage_probe::Watched = extracted.data();
    reader_storage_probe::Released = false;
    extracted = {};
    Require(reader_storage_probe::Released && reader_storage_probe::ChargedAtRelease == baseline + charge &&
        budget->Snapshot().Global.ChargedBytes == baseline,
        "reader refunded its charge before actual event buffer deallocation");
    auto convenience = events->Snapshot();
    auto alias = convenience;
    convenience = {};
    Require(alias.size() == 1 && budget->Snapshot().Global.ChargedBytes == baseline + sizeof(Event),
        "convenience snapshot or its copy escaped scratch accounting");
    alias = {};
    Require(budget->Snapshot().Global.ChargedBytes == baseline, "last reader alias leaked its charge");
    reader_storage_probe::Ledger = nullptr;
}

void TestIncrementalReaderChargesOnlyReturnedEvents() {
    auto config = BudgetLedgerConfig::Defaults();
    config.DiagnosticReaderScratchLimit = 2 * sizeof(Event);
    auto created = BudgetLedger::Create(config);
    Require(created.IsSuccess(), "incremental budget config rejected");
    auto budget = std::move(created).Value();
    auto events = std::make_unique<EventLog>();
    Require(events->BindBudget(*budget).IsSuccess(), "incremental reader bind failed");
    for (std::size_t index = 0; index < EventLog::DefaultCapacity + 37; ++index)
        Require(events->Emit(TestEvent(Severity::Info, "test.incremental", "event")),
                "incremental reader fixture emission failed");
    const auto stats = events->Stats();
    {
        const auto tail = events->Reader().Snapshot(stats.NextRevision - 1);
        Require(tail.Complete && tail.Events.size() == 1 &&
                tail.Events.BudgetBytes() == sizeof(Event) && !tail.HasMore &&
                tail.ContinuationRevision == stats.NextRevision,
                "one-event delta was charged for the retained history");
    }
    const auto rejectionCount = events->Stats().BudgetRejectedCount;
    budget->CloseOrdinaryAdmission();
    const auto empty = events->Reader().Snapshot(stats.NextRevision);
    const auto zero = events->Reader().Snapshot(stats.NextRevision - 1, 0);
    Require(empty.Complete && empty.Events.empty() && !empty.Events.BudgetBytes() && !empty.HasMore &&
            empty.ContinuationRevision == stats.NextRevision && zero.Complete && zero.HasMore &&
            !zero.Events.BudgetBytes() && zero.ContinuationRevision == stats.NextRevision - 1 &&
            events->Stats().BudgetRejectedCount == rejectionCount,
            "empty/zero-size delta reserved scratch during closed admission");
    const auto rejected = events->Reader().Snapshot(stats.NextRevision - 1);
    Require(!rejected.Complete && rejected.Events.empty() && rejected.HasMore &&
            rejected.ContinuationRevision == stats.NextRevision - 1,
            "reader failure rewound the requested continuation cursor");
    budget->OpenOrdinaryAdmission();
    const auto retry = events->Reader().Snapshot(stats.NextRevision - 2);
    Require(retry.Complete && retry.Events.size() == 2 &&
            retry.Events.BudgetBytes() == 2 * sizeof(Event),
            "exact scratch limit or retry lost wrapped-ring events");
}

}  // namespace

int main() {
    try {
        TestBoundedConcurrentRetention();
        TestRevisionCursorProtocol();
        TestDroppedEvidenceIsIncomplete();
        TestRevisionExhaustionIsSticky();
        TestNewestEventsRemainObservable();
        TestStorageFailurePreservesRevisionWindow();
        TestFullWindowStorageFailureDoesNotEvict();
        TestKernelEmissionFailureIsContained();
        TestFixedSubjectStorageRejectsOverflow();
        TestFixedTextAndCriticalFallback();
        TestDiagnosticBudgetAndReaderScratch();
        TestReaderStorageOwnsBudget();
        TestCriticalWindowCapacitiesAndMerge();
        TestIncrementalReaderChargesOnlyReturnedEvents();
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "event log test failed: " << exception.what() << '\n';
        return 1;
    }
}

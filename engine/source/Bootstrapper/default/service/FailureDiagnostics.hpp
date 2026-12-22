#pragma once

// Private default-Host formatter. Reader parameters make bounded observation
// testable without changing EventLog or installing any new module interface.
#include <algorithm>
#include <cstdio>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace tye::bootstrap::detail {

template<class Stats, class ReadPage>
void WriteFailureEvents(std::FILE* output, std::uint64_t firstRevision,
                        const SchedulerRunReport* run,
                        Stats&& stats, ReadPage&& readPage) noexcept {
    if (output == nullptr) return;
    // This fixed report precedes all fallible event collection. No issue or
    // mutable execution identity is needed on an operation-claim rejection.
    if (run != nullptr) {
        std::fprintf(output,
            "Host fatal run: epochs=%zu executed=%zu failed=%zu skipped=%zu reason=%s fatalEpoch=%llu\n",
            run->Epochs, run->Executed, run->Failed, run->Skipped,
            ExecutionStopReasonName(run->StopReason),
            static_cast<unsigned long long>(run->FatalEpoch));
    } else {
        std::fprintf(output, "Host startup events: from=%llu\n",
                     static_cast<unsigned long long>(firstRevision));
    }
    auto cursor = std::max<std::uint64_t>(firstRevision, 1);
    auto end = cursor;
    std::size_t pages = 0, read = 0, printed = 0;
    std::uint64_t dropped = 0, failedEmit = 0, budgetRejected = 0;
    bool complete = true, gap = false, stalled = false, snapshotFailed = false;
    bool truncated = false, outputLimited = false, windowKnown = false;
    try {
        const auto initial = stats();
        end = initial.NextRevision; // fixed exclusive upper bound; never chase new events
        windowKnown = true;
        dropped = initial.DroppedCount;
        failedEmit = initial.FailedEmitCount;
        budgetRejected = initial.BudgetRejectedCount;
        if (cursor > end) { gap = true; complete = false; }
        while (cursor < end && pages < 8) {
            const auto before = cursor;
            ++pages;
            // The page and its scratch reservation die before the next read.
            const auto page = readPage(cursor, 64);
            gap = gap || page.RevisionGap;
            complete = complete && page.Complete;
            dropped = std::max(dropped, page.DroppedCount);
            failedEmit = std::max(failedEmit, page.FailedEmitCount);
            budgetRejected = std::max(budgetRejected, page.BudgetRejectedCount);
            for (const auto& event : page.Events) {
                ++read;
                if (event.Revision < before || event.Revision >= end) continue;
                if (event.Level < Severity::RecoverableError) continue;
                if (printed == 64) { outputLimited = true; continue; }
                ++printed;
                truncated = truncated || event.MessageTruncated;
                const auto code = event.Code.View(), message = event.Message.View();
                std::fprintf(output, "event=%llu %.*s: %.*s owner=%u/%u/%llu truncated=%d",
                    static_cast<unsigned long long>(event.Revision),
                    static_cast<int>(code.size()), code.data(),
                    static_cast<int>(message.size()), message.data(),
                    event.Producer.Module.Module.Index, event.Producer.Module.Module.Generation,
                    static_cast<unsigned long long>(event.Producer.Module.CodeGeneration),
                    event.MessageTruncated);
                for (const auto& subject : event.Subjects) {
                    std::fprintf(output, " subject=%u", static_cast<unsigned>(subject.Kind));
                    for (const auto value : subject.Values)
                        std::fprintf(output, "/%llu", static_cast<unsigned long long>(value));
                }
                std::fputc('\n', output);
            }
            if (!page.Complete) { snapshotFailed = true; break; }
            if (page.ContinuationRevision <= before) { stalled = true; break; }
            cursor = std::min(page.ContinuationRevision, end);
        }
    } catch (...) {
        complete = false;
        snapshotFailed = true;
    }
    const bool more = !windowKnown || cursor < end;
    complete = complete && !gap && !more && !stalled && !snapshotFailed &&
               !truncated && !outputLimited && failedEmit == 0 && budgetRejected == 0;
    std::fprintf(output,
        "Host failure window: from=%llu end=%llu complete=%d gap=%d more=%d dropped=%llu failedEmit=%llu budgetRejected=%llu pages=%zu read=%zu printed=%zu remainingRevisions=%llu truncated=%d outputLimited=%d stalled=%d snapshotFailed=%d windowKnown=%d\n",
        static_cast<unsigned long long>(firstRevision), static_cast<unsigned long long>(end),
        complete, gap, more, static_cast<unsigned long long>(dropped),
        static_cast<unsigned long long>(failedEmit), static_cast<unsigned long long>(budgetRejected),
        pages, read, printed, static_cast<unsigned long long>(cursor < end ? end - cursor : 0),
        truncated, outputLimited, stalled, snapshotFailed, windowKnown);
    if (!printed || !complete)
        std::fputs("Host failure cause may be unavailable in bounded event snapshot; original failure status preserved.\n", output);
}

inline void ReportFailureEvents(const EventLog& events, std::uint64_t firstRevision,
                                const SchedulerRunReport* run = nullptr) noexcept {
    WriteFailureEvents(stderr, firstRevision, run,
        [&] { return events.Stats(); },
        [&](std::uint64_t cursor, std::size_t maximum) {
            return events.Reader().Snapshot(cursor, maximum);
        });
}

} // namespace tye::bootstrap::detail

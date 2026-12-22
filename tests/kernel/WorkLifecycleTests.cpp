#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <barrier>
#include <limits>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace tye;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}
void TestInvalidOutcomesPreserveState() {
    for (unsigned raw = 0; raw <= std::numeric_limits<std::uint8_t>::max(); ++raw) {
        const auto invalid = static_cast<WorkOutcome>(raw);
        if (invalid == WorkOutcome::Succeeded || invalid == WorkOutcome::Failed || invalid == WorkOutcome::Cancelled)
            continue;
        for (unsigned mode = 0; mode != 4; ++mode) {
            WorkLifecycle work;
            if (mode == 1 || mode == 2)
                Require(work.TryBeginExecution() && work.TryBeginExecution(), "invalid-outcome setup admission failed");
            if (mode == 2) work.RequestCancellation();
            if (mode == 3) Require(work.TryFinish(WorkOutcome::Succeeded), "invalid-outcome terminal setup failed");
            const auto active = work.ActiveExecutors();
            const auto outcome = work.Outcome();
            const auto cancelled = work.IsCancellationRequested();
            const auto settled = work.IsExecutionSettled();
            Require(!work.TryFinish(invalid) && work.ActiveExecutors() == active && work.Outcome() == outcome &&
                work.IsCancellationRequested() == cancelled && work.IsExecutionSettled() == settled,
                "invalid outcome mutated cancellation, terminal state or real executor accounting");
            if (mode == 0) Require(work.TryBeginExecution(), "invalid outcome sealed future admission");
            if (mode != 3) {
                Require(work.TryFinish(WorkOutcome::Succeeded) && work.Outcome() ==
                    (mode == 2 ? WorkOutcome::Cancelled : WorkOutcome::Succeeded),
                    "invalid outcome prevented a later valid finish");
                while (work.ActiveExecutors()) Require(work.ConfirmExecutionExited(), "invalid outcome lost a real exit");
                Require(work.IsExecutionSettled(), "invalid outcome left phantom execution after valid cleanup");
            }
        }
    }
}
int main() {
    try {
        TestInvalidOutcomesPreserveState();
        WorkLifecycle running;
        Require(running.TryBeginExecution(), "executor admission failed");
        running.RequestCancellation();
        Require(running.IsCancellationRequested(), "running cancellation not visible");
        Require(!running.TryBeginExecution(), "cancelled work accepted an executor");
        Require(running.TryFinish(WorkOutcome::Succeeded) &&
                running.Outcome() == WorkOutcome::Cancelled, "cancel-before-result lost");
        Require(!running.IsExecutionSettled(), "logical cancellation released active code");
        Require(running.ConfirmExecutionExited() && running.IsExecutionSettled(), "trusted exit did not settle");
        Require(!running.ConfirmExecutionExited(), "duplicate exit underflowed");
        Require(!running.TryFinish(WorkOutcome::Failed), "terminal outcome overwritten");
        WorkLifecycle complete;
        Require(complete.TryFinish(WorkOutcome::Succeeded), "completion failed");
        complete.RequestCancellation();
        Require(complete.Outcome() == WorkOutcome::Succeeded, "late cancel overwrote completion");
        Require(!complete.TryBeginExecution(), "terminal work admitted execution");
        for (int round = 0; round != 64; ++round) {
            WorkLifecycle work;
            Require(work.TryBeginExecution(), "race executor admission failed");
            std::barrier gate(3);
            bool completed = false, cancelled = false;
            std::thread a([&] { gate.arrive_and_wait(); completed = work.TryFinish(WorkOutcome::Succeeded); });
            std::thread b([&] { gate.arrive_and_wait(); cancelled = work.TryFinish(WorkOutcome::Cancelled); });
            gate.arrive_and_wait(); a.join(); b.join();
            Require(completed != cancelled, "terminal competition has no unique winner");
            Require(!work.IsExecutionSettled(), "result competition supplied exit proof");
            Require(work.ConfirmExecutionExited() && work.IsExecutionSettled(), "race exit failed");
        }
        std::cout << "Work lifecycle tests passed.\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

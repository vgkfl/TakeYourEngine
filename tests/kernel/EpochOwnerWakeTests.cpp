#include <Executor/include/coreOnly/tye/executor/EpochOwnerWake.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __LINE__ << ": " #condition "\n"; std::abort(); \
} } while (false)

namespace {

using tye::EpochOwnerWake;
using tye::EpochOwnerWakeIdentity;

constexpr TyeAbiOpaqueHandle Location{4, 7, 19};
constexpr EpochOwnerWakeIdentity Identity{31, 41, 53, 61};

void TestPumpWaitInterleavings() {
    for (unsigned phase = 0; phase != 3; ++phase) {
        std::mutex mutex;
        std::condition_variable condition;
        int directory = 0;
        EpochOwnerWake wake(mutex, condition, Identity.ExecutionSet,
            Identity.PlanGeneration, Identity.Epoch);
        wake.Bind({&directory, Location, Identity.Partition});
        wake.Freeze();
        const auto beforePump = wake.Snapshot();
        std::atomic<bool> notified{false};
        const auto notify = [&] {
            notified = wake.Notify(Identity, &directory, Location);
        };
        unsigned pumps = 0;
        if (phase != 2) {
            auto lock = wake.PumpAndWait([&] {
                if (phase == 0) {
                    std::thread producer(notify);
                    producer.join(); // notification after snapshot, before PumpOwners
                }
                ++pumps;
                if (phase == 1) {
                    std::thread producer(notify);
                    producer.join(); // notification after PumpOwners, before taking the lock
                }
            }, false, [] { return false; }, [] { return false; });
            lock.unlock();
        } else {
            const auto snapshot = wake.Snapshot();
            ++pumps;
            std::unique_lock lock(mutex);
            std::promise<void> attempting;
            auto started = attempting.get_future();
            std::thread producer([&] {
                attempting.set_value();
                notify(); // blocked on mutex until predicate check atomically sleeps
            });
            started.wait();
            wake.Wait(lock, snapshot, false, [] { return false; },
                [] { return false; });
            lock.unlock();
            producer.join();
        }
        CHECK(pumps == 1 && notified && wake.Snapshot() != beforePump);
    }
}

void TestExactOwnerAndEpochIdentity() {
    std::mutex mutex;
    std::condition_variable condition;
    int mainDirectory = 0, remoteDirectory = 0;
    EpochOwnerWake wake(mutex, condition, Identity.ExecutionSet,
        Identity.PlanGeneration, Identity.Epoch);
    wake.Bind({&mainDirectory, Location, Identity.Partition});
    wake.Freeze();
    const auto initial = wake.Snapshot();
    CHECK(!wake.Notify(Identity, &remoteDirectory, Location));
    CHECK(!wake.Notify(Identity, &mainDirectory, {Location.Index + 1, Location.Generation, Location.Provider}));
    CHECK(!wake.Notify(Identity, &mainDirectory, {Location.Index, Location.Generation + 1, Location.Provider}));
    CHECK(!wake.Notify(Identity, &mainDirectory, {Location.Index, Location.Generation, Location.Provider + 1}));
    CHECK(!wake.Notify({Identity.ExecutionSet + 1, Identity.PlanGeneration, Identity.Partition, Identity.Epoch},
        &mainDirectory, Location));
    CHECK(!wake.Notify({Identity.ExecutionSet, Identity.PlanGeneration + 1, Identity.Partition, Identity.Epoch},
        &mainDirectory, Location));
    CHECK(!wake.Notify({Identity.ExecutionSet, Identity.PlanGeneration, Identity.Partition + 1, Identity.Epoch},
        &mainDirectory, Location));
    CHECK(!wake.Notify({Identity.ExecutionSet, Identity.PlanGeneration, Identity.Partition, Identity.Epoch + 1},
        &mainDirectory, Location));
    CHECK(wake.Snapshot() == initial);
    CHECK(wake.Notify(Identity, &mainDirectory, Location));

    EpochOwnerWake reverse(mutex, condition, Identity.ExecutionSet,
        Identity.PlanGeneration, Identity.Epoch + 1);
    reverse.Bind({&remoteDirectory, Location, Identity.Partition});
    reverse.Freeze();
    const auto reversedIdentity = EpochOwnerWakeIdentity{
        Identity.ExecutionSet, Identity.PlanGeneration, Identity.Partition, Identity.Epoch + 1};
    CHECK(!reverse.Notify(reversedIdentity, &mainDirectory, Location));
    CHECK(reverse.Notify(reversedIdentity, &remoteDirectory, Location));
    wake.Close();
    CHECK(!wake.Notify(Identity, &mainDirectory, Location));
    CHECK(!reverse.Notify(Identity, &remoteDirectory, Location));
    reverse.Close();
    CHECK(!reverse.Notify(reversedIdentity, &remoteDirectory, Location));
}

void TestCloseWakesWaiter() {
    std::mutex mutex;
    std::condition_variable condition;
    int directory = 0;
    EpochOwnerWake wake(mutex, condition, Identity.ExecutionSet,
        Identity.PlanGeneration, Identity.Epoch);
    wake.Bind({&directory, Location, Identity.Partition});
    wake.Freeze();
    const auto beforePump = wake.Snapshot();
    std::promise<void> ready;
    auto started = ready.get_future();
    std::atomic<bool> observed{false};
    std::thread waiter([&] {
        std::unique_lock lock(mutex);
        ready.set_value();
        wake.Wait(lock, beforePump, false, [] { return false; },
            [] { return false; });
        lock.unlock();
        observed = wake.Snapshot() != beforePump;
    });
    started.wait();
    wake.Close();
    waiter.join();
    CHECK(observed);
    CHECK(!wake.Notify(Identity, &directory, Location));
}

void TestUnnotifiedPlatformFallbackAndTerminal() {
    std::mutex mutex;
    std::condition_variable condition;
    EpochOwnerWake wake(mutex, condition, Identity.ExecutionSet,
        Identity.PlanGeneration, Identity.Epoch);
    wake.Freeze();
    unsigned pumps = 0;
    const auto initial = wake.Snapshot();
    auto lock = wake.PumpAndWait([&] { ++pumps; }, true,
        [] { return false; }, [] { return false; });
    lock.unlock();
    CHECK(pumps == 1 && wake.Snapshot() == initial);
    bool terminal = true;
    lock = wake.PumpAndWait([&] { ++pumps; }, true,
        [&] { return terminal; }, [] { return false; });
    lock.unlock();
    CHECK(pumps == 2);
}

} // namespace

int main() {
    TestPumpWaitInterleavings();
    TestExactOwnerAndEpochIdentity();
    TestCloseWakesWaiter();
    TestUnnotifiedPlatformFallbackAndTerminal();
}

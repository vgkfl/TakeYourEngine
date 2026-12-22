#pragma once

#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <atomic>
#include <chrono>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace tye::test {

// Hold the actual state mutex once real Borrow reaches content admission.
// Earlier Runtime preparation/accounting reads must remain free to complete.
// A separate controller observes that entry and explicitly releases the holder;
// release never depends on Borrow returning or an observation timeout.
// The holder's safety deadline is never a pass.
// This fixture is serial and owns the existing hook only for its own lifetime.
class ResourceReadAdmissionBarrier final {
public:
    ResourceReadAdmissionBarrier(ResourceManager& resources, ResourceSlotHandle handle) {
        try {
            Holder = std::thread([this, &resources, handle] {
                if (!Arm.try_acquire_for(std::chrono::seconds(2)) || Aborted.load()) return;
                Acquired = resource_manager_test::TryWithPayloadAdmissionMutex(resources, handle,
                    [](void* value, std::size_t readers, bool writer) noexcept {
                        auto& self = *static_cast<ResourceReadAdmissionBarrier*>(value);
                        self.Readers = readers; self.Writer = writer; self.Entered.release();
                        self.HolderTimedOut = !self.Release.try_acquire_for(std::chrono::seconds(5));
                    }, this);
            });
            Controller = std::thread([this] {
                AttemptSeen = Attempt.try_acquire_for(std::chrono::seconds(4));
                ReleaseOnce();
            });
            Current.store(this, std::memory_order_release);
            resource_manager_test::SetPayloadLeaseHook(&Observe);
        } catch (...) {
            Aborted.store(true); Arm.release();
            ReleaseOnce();
            if (Controller.joinable()) Controller.join();
            if (Holder.joinable()) Holder.join();
            throw;
        }
    }
    ~ResourceReadAdmissionBarrier() {
        if (!Joined) Finish();
    }
    ResourceReadAdmissionBarrier(const ResourceReadAdmissionBarrier&) = delete;
    ResourceReadAdmissionBarrier& operator=(const ResourceReadAdmissionBarrier&) = delete;

    void Finish() noexcept {
        if (Joined) return;
        resource_manager_test::SetPayloadLeaseHook(nullptr); Current.store(nullptr, std::memory_order_release);
        // Controller owns normal release independently of Borrow returning.
        // On an exception before entry, release promptly as well.
        if (!AttemptSent.load()) { Aborted.store(true); Arm.release(); ReleaseOnce(); }
        if (Controller.joinable()) Controller.join();
        if (Holder.joinable()) Holder.join();
        Joined = true;
    }
    bool Passed() const noexcept {
        return Joined && Acquired && EntryObserved.load() && AttemptSeen && !HolderTimedOut;
    }
    std::size_t Readers = 0;
    bool Writer = false;

private:
    static void Observe(resource_manager_test::PayloadLeasePhase phase) noexcept {
        auto* self = Current.load(std::memory_order_acquire);
        if (!self || phase != resource_manager_test::PayloadLeasePhase::BeforeContentAdmission ||
            self->AttemptSent.exchange(true)) return;
        self->Arm.release();
        self->EntryObserved.store(self->Entered.try_acquire_for(std::chrono::seconds(2)));
        self->Attempt.release();
    }
    void ReleaseOnce() noexcept {
        if (!ReleaseSent.exchange(true)) Release.release();
    }
    inline static std::atomic<ResourceReadAdmissionBarrier*> Current{nullptr};
    std::binary_semaphore Arm{0}, Entered{0}, Release{0}, Attempt{0};
    std::thread Holder, Controller;
    std::atomic<bool> ReleaseSent{false};
    bool Acquired = false, HolderTimedOut = false, AttemptSeen = false;
    std::atomic<bool> AttemptSent{false}, EntryObserved{false}, Aborted{false};
    bool Joined = false;
};

} // namespace tye::test

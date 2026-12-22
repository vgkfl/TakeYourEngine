#ifndef TYE_TEST_RESOURCE_RELOAD_OBSERVATION_HPP
#define TYE_TEST_RESOURCE_RELOAD_OBSERVATION_HPP
#include <array>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <ostream>
#include <thread>
#include <semaphore>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>

namespace tye::test {
// Fixed process-lifetime storage: each claimed slot is written once and then
// published. The hook never waits, allocates, prints or enters the runtime.
class ReloadObservations final {
    using Value = resource_manager_test::ReloadPublicationObservation;
    struct Slot { Value ValueCopy{}; std::atomic<bool> Ready{false}; };
    static std::array<Slot, 1024> Slots;
    static inline std::atomic<std::size_t> Count{0};
    static void Capture(const Value& value) noexcept {
        const auto index = Count.fetch_add(1, std::memory_order_relaxed);
        if (index >= Slots.size()) return;
        Slots[index].ValueCopy = value;
        Slots[index].Ready.store(true, std::memory_order_release);
    }
public:
    // Must enclose all observed owners. Reset only after the previous observed
    // scope has fully ended; no callback may be active across this reset.
    ReloadObservations() {
        Count.store(0);
        for (auto& slot : Slots) slot.Ready.store(false);
        resource_manager_test::SetReloadPublicationHook(&Capture);
    }
    ~ReloadObservations() { resource_manager_test::SetReloadPublicationHook(nullptr); }
    ReloadObservations(const ReloadObservations&) = delete;
    ReloadObservations& operator=(const ReloadObservations&) = delete;
    template<class Visitor> void Visit(Visitor visitor) const {
        const auto count = std::min(Count.load(), Slots.size());
        for (std::size_t index = 0; index < count; ++index)
            if (Slots[index].Ready.load(std::memory_order_acquire)) visitor(Slots[index].ValueCopy);
    }
    bool Complete() const noexcept {
        const auto count = Count.load();
        if (count > Slots.size()) return false;
        for (std::size_t index = 0; index < count; ++index)
            if (!Slots[index].Ready.load(std::memory_order_acquire)) return false;
        return true;
    }
    void Print(std::ostream& output) const {
        Visit([&](const Value& value) {
            output << "reload-observation previous=" << value.PreviousOwner.Module.Index << '/'
                << value.PreviousOwner.Module.Generation << '/' << value.PreviousOwner.CodeGeneration
                << " candidate=" << value.CandidateOwner.Module.Index << '/'
                << value.CandidateOwner.Module.Generation << '/' << value.CandidateOwner.CodeGeneration
                << " phase=" << static_cast<unsigned>(value.Phase)
                << " busy-mutex=" << static_cast<unsigned>(value.BusyMutex)
                << " preflight-counts=" << value.HasPreflightCounts
                << " transfer=" << value.TransferCount << " candidate-handles=" << value.CandidateCount
                << " staged=" << value.StagedCount << " retained-previous=" << value.RetainedPreviousCount
                << " codec-mappings=" << value.CodecMappings << " codec-versions=" << value.CodecVersions
                << " previous-owned=" << value.PreviousOwnedResources
                << " classify-before=" << static_cast<unsigned>(value.ClassificationBefore)
                << " classify-after=" << static_cast<unsigned>(value.ClassificationAfter)
                << " no-action-predicate=" << value.NoActionPredicate
                << " codec-preparations=" << value.CodecPreparationsInFlight
                << " own-codec-reservation=" << value.OwnCodecReservation
                << " codec-upgrade=" << value.HasCodecUpgrade << " codec-authority=" << value.CodecAuthority
                << " current-no-action=" << static_cast<unsigned>(value.CurrentNoAction)
                << " first-disable-reason=" << static_cast<unsigned>(value.FirstDisableReason)
                << " first-disable-from=" << static_cast<unsigned>(value.FirstDisableFrom) << '\n';
        });
        output << "reload-observation complete=" << Complete() << " records=" << Count.load() << '\n';
    }
};
inline std::array<ReloadObservations::Slot, 1024> ReloadObservations::Slots{};

class ReloadPhaseBarrier final {
public:
    ReloadPhaseBarrier(resource_manager_test::ReloadLifecyclePhase phase, ModuleGenerationOwner owner)
        : Phase(phase), Owner(owner) {
        Active.store(this, std::memory_order_release);
        resource_manager_test::SetReloadLifecycleHook(&Hold);
    }
    ~ReloadPhaseBarrier() {
        Release();
        resource_manager_test::SetReloadLifecycleHook(nullptr);
        Active.store(nullptr, std::memory_order_release);
    }
    bool Wait() { return Entered.try_acquire_for(std::chrono::seconds(3)); }
    void Release() { if (!Released.exchange(true)) Continue.release(); }
    bool TimedOut() const { return Timeout.load(); }
private:
    static void Hold(resource_manager_test::ReloadLifecyclePhase phase, ModuleGenerationOwner owner) noexcept {
        auto* value = Active.load(std::memory_order_acquire);
        if (!value || value->Phase != phase || value->Owner != owner || value->Consumed.exchange(true)) return;
        value->Entered.release();
        if (!value->Continue.try_acquire_for(std::chrono::seconds(3))) value->Timeout = true;
    }
    static inline std::atomic<ReloadPhaseBarrier*> Active{nullptr};
    resource_manager_test::ReloadLifecyclePhase Phase;
    ModuleGenerationOwner Owner;
    std::binary_semaphore Entered{0}, Continue{0};
    std::atomic<bool> Consumed{false}, Released{false}, Timeout{false};
};

class ReloadMutexBarrier final {
public:
    ReloadMutexBarrier(ResourceManager& resources, resource_manager_test::CodecPublicationMutex target)
        : Worker([&, target] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!Released.load() && std::chrono::steady_clock::now() < deadline) {
                if (resource_manager_test::TryWithCodecPublicationMutex(resources, target, &Hold, this)) return;
                std::this_thread::yield();
            }
        }) {}
    ~ReloadMutexBarrier() { Release(); }
    bool Wait() {
        std::unique_lock lock(Mutex);
        return Changed.wait_for(lock, std::chrono::seconds(3), [&] { return Locked; });
    }
    void Release() noexcept {
        {
            std::lock_guard lock(Mutex);
            Released.store(true);
        }
        Changed.notify_all();
        if (Worker.joinable()) Worker.join();
    }
    bool TimedOut() const noexcept { return Timeout.load(); }
private:
    static void Hold(void* context) noexcept {
        auto& self = *static_cast<ReloadMutexBarrier*>(context);
        std::unique_lock lock(self.Mutex);
        self.Locked = true;
        self.Changed.notify_all();
        if (!self.Changed.wait_for(lock, std::chrono::seconds(3), [&] { return self.Released.load(); }))
            self.Timeout = true;
    }
    std::mutex Mutex;
    std::condition_variable Changed;
    bool Locked = false;
    std::atomic<bool> Released{false}, Timeout{false};
    std::thread Worker;
};
}
#endif

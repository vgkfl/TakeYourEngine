#ifndef TYE_COMMON_EVENT_LOG_HPP
#define TYE_COMMON_EVENT_LOG_HPP

// Internal kernel contract. This header is never installed for modules.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Severity.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Interface/tye/diagnostic/DiagnosticHostApi.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

namespace tye {

namespace event_log_test {

using EmitHook = void (*)() noexcept;
inline std::atomic<EmitHook> ActiveEmitHook{nullptr};
using StorageFailureHook = bool (*)() noexcept;
inline std::atomic<StorageFailureHook> ActiveStorageFailureHook{nullptr};
// Default null. Isolated Host facility injection at the original mutex entry,
// never a module callback or an invalid mutex object.
using LockHook = void (*)();
inline std::atomic<LockHook> ActiveLockHook{nullptr};
inline void SetLockHook(LockHook hook) noexcept {
    ActiveLockHook.store(hook, std::memory_order_release);
}

inline void SetEmitHook(EmitHook hook) noexcept {
    ActiveEmitHook.store(hook, std::memory_order_release);
}

inline void SetStorageFailureHook(StorageFailureHook hook) noexcept {
    ActiveStorageFailureHook.store(hook, std::memory_order_release);
}

}  // namespace event_log_test

enum class DiagnosticOrigin : std::uint8_t {
    Kernel,
    Module,
};

enum class DiagnosticSubjectTrust : std::uint8_t {
    HostVerified,
    ModuleClaimed,
};

enum class DiagnosticPhase : std::uint8_t {
    Load,
    Construct,
    Runtime,
    Execute,
    EpochBoundary,
    Quiesce,
    Destroy,
    Retire,
    Shutdown,
};

struct DiagnosticProducer final {
    DiagnosticOrigin Origin = DiagnosticOrigin::Kernel;
    TypeId Component = 0;
    ModuleGenerationOwner Module;
    WorldHandle World;
};

struct DiagnosticSubject final {
    abi::DiagnosticSubjectKind Kind = abi::DiagnosticSubjectKind::Module;
    DiagnosticSubjectTrust Trust = DiagnosticSubjectTrust::HostVerified;
    std::uint64_t Values[4]{};
};

template <std::size_t Capacity>
class FixedDiagnosticText final {
public:
    FixedDiagnosticText() noexcept = default;

    explicit FixedDiagnosticText(std::string_view value) {
        Assign(value);
    }

    void Assign(std::string_view value) {
        if (value.size() > Capacity) {
            throw std::length_error(
                "A diagnostic text field exceeds its fixed capacity.");
        }
        _size = value.size();
        std::copy(value.begin(), value.end(), _storage.begin());
        _storage[_size] = '\0';
    }

    [[nodiscard]] bool AssignTruncated(std::string_view value) noexcept {
        const auto truncated = value.size() > Capacity;
        _size = std::min(value.size(), Capacity);
        std::copy_n(value.begin(), _size, _storage.begin());
        _storage[_size] = '\0';
        return truncated;
    }

    [[nodiscard]] constexpr bool empty() const noexcept { return _size == 0; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return _size; }
    [[nodiscard]] constexpr const char* data() const noexcept {
        return _storage.data();
    }
    [[nodiscard]] constexpr std::string_view View() const noexcept {
        return {_storage.data(), _size};
    }
    [[nodiscard]] constexpr std::size_t find(
        std::string_view value,
        std::size_t position = 0) const noexcept {
        return View().find(value, position);
    }
    [[nodiscard]] constexpr operator std::string_view() const noexcept {
        return View();
    }

    friend constexpr bool operator==(
        const FixedDiagnosticText& left,
        std::string_view right) noexcept {
        return left.View() == right;
    }
    friend constexpr bool operator==(
        std::string_view left,
        const FixedDiagnosticText& right) noexcept {
        return left == right.View();
    }
    friend constexpr bool operator==(
        const FixedDiagnosticText&,
        const FixedDiagnosticText&) noexcept = default;

private:
    std::array<char, Capacity + 1> _storage{};
    std::size_t _size = 0;
};

// Subjects are part of the bounded kernel event record.  The temporary
// vector accepted by Event::Create is converted into this fixed representation
// before the event can enter the log window.
struct DiagnosticSubjects final {
    static constexpr std::size_t Capacity = abi::DiagnosticMaximumSubjects;

    std::array<DiagnosticSubject, Capacity> Values{};
    std::size_t Count = 0;

    [[nodiscard]] constexpr std::size_t size() const noexcept {
        return Count;
    }
    [[nodiscard]] constexpr bool empty() const noexcept {
        return Count == 0;
    }
    [[nodiscard]] constexpr DiagnosticSubject* begin() noexcept {
        return Values.data();
    }
    [[nodiscard]] constexpr const DiagnosticSubject* begin() const noexcept {
        return Values.data();
    }
    [[nodiscard]] constexpr DiagnosticSubject* end() noexcept {
        return Values.data() + Count;
    }
    [[nodiscard]] constexpr const DiagnosticSubject* end() const noexcept {
        return Values.data() + Count;
    }
    [[nodiscard]] constexpr DiagnosticSubject& operator[](
        std::size_t index) noexcept {
        return Values[index];
    }
    [[nodiscard]] constexpr const DiagnosticSubject& operator[](
        std::size_t index) const noexcept {
        return Values[index];
    }
    [[nodiscard]] constexpr DiagnosticSubject& front() noexcept {
        return Values[0];
    }
    [[nodiscard]] constexpr const DiagnosticSubject& front() const noexcept {
        return Values[0];
    }

    void Assign(std::span<const DiagnosticSubject> subjects) {
        if (subjects.size() > Capacity) {
            throw std::length_error(
                "A kernel diagnostic event exceeds the fixed subject capacity.");
        }
        Count = subjects.size();
        for (std::size_t index = 0; index < Count; ++index) {
            Values[index] = subjects[index];
        }
        for (std::size_t index = Count; index < Capacity; ++index) {
            Values[index] = DiagnosticSubject{};
        }
    }
};

static_assert(std::is_nothrow_move_constructible_v<DiagnosticSubjects>);
static_assert(std::is_nothrow_move_assignable_v<DiagnosticSubjects>);

[[nodiscard]] inline DiagnosticProducer KernelDiagnosticProducer(
    TypeId component,
    ModuleGenerationOwner module = {},
    WorldHandle world = {}) noexcept {
    return DiagnosticProducer{
        DiagnosticOrigin::Kernel,
        component,
        module,
        world,
    };
}

[[nodiscard]] inline DiagnosticSubject HostVerifiedDiagnosticSubject(
    const abi::DiagnosticSubjectView& source) noexcept {
    DiagnosticSubject result;
    result.Kind = source.Kind;
    result.Trust = DiagnosticSubjectTrust::HostVerified;
    for (std::size_t index = 0; index < 4; ++index) {
        result.Values[index] = source.Values[index];
    }
    return result;
}

struct Event final {
    Event() = default;

    std::uint64_t Revision = 0;
    Severity Level = Severity::Info;
    DiagnosticPhase Phase = DiagnosticPhase::Runtime;
    DiagnosticProducer Producer;
    TypeId CodeId = 0;
    FixedDiagnosticText<abi::DiagnosticCodeNameCapacity> Code;
    FixedDiagnosticText<abi::DiagnosticMessageCapacity> Message;
    DiagnosticSubjects Subjects;
    bool MessageTruncated = false;

    [[nodiscard]] static Event Create(
        Severity level,
        DiagnosticPhase phase,
        DiagnosticProducer producer,
        std::string_view code,
        std::string_view message,
        std::vector<DiagnosticSubject> subjects) {
        return CreateFixed(
            level, phase, producer, code, message, subjects);
    }

    [[nodiscard]] static Event CreateFixed(
        Severity level,
        DiagnosticPhase phase,
        DiagnosticProducer producer,
        std::string_view code,
        std::string_view message,
        std::span<const DiagnosticSubject> subjects) {
        Event result;
        result.Level = level;
        result.Phase = phase;
        result.Producer = producer;
        result.CodeId = MakeTypeId(code);
        result.Code.Assign(code);
        result.MessageTruncated = result.Message.AssignTruncated(message);
        result.Subjects.Assign(subjects);
        return result;
    }

    [[nodiscard]] static Event FromModule(
        Severity level,
        DiagnosticPhase phase,
        DiagnosticProducer producer,
        std::string_view code,
        std::string_view message,
        std::vector<DiagnosticSubject> subjects) {
        return FromModuleFixed(
            level, phase, producer, code, message, subjects);
    }

    [[nodiscard]] static Event FromModuleFixed(
        Severity level,
        DiagnosticPhase phase,
        DiagnosticProducer producer,
        std::string_view code,
        std::string_view message,
        std::span<const DiagnosticSubject> subjects) {
        producer.Origin = DiagnosticOrigin::Module;
        return CreateFixed(
            level,
            phase,
            producer,
            code,
            message,
            subjects);
    }

    [[nodiscard]] static DiagnosticSubject ToSubject(
        const abi::DiagnosticSubjectView& source,
        DiagnosticSubjectTrust trust) noexcept {
        DiagnosticSubject result;
        result.Kind = source.Kind;
        result.Trust = trust;
        for (std::size_t index = 0; index < 4; ++index) {
            result.Values[index] = source.Values[index];
        }
        return result;
    }

};

static_assert(std::is_nothrow_move_constructible_v<Event>);
static_assert(std::is_nothrow_move_assignable_v<Event>);
static_assert(std::is_nothrow_copy_constructible_v<Event>);
static_assert(std::is_nothrow_copy_assignable_v<Event>);

struct EventLogStats final {
    std::size_t Retained = 0;
    std::size_t Capacity = 0;
    std::uint64_t OldestRevision = 1;
    std::uint64_t NextRevision = 1;
    std::uint64_t DroppedCount = 0;
    std::uint64_t FailedEmitCount = 0;
    std::uint64_t BudgetRejectedCount = 0;
    std::size_t CriticalRetained = 0;
    std::size_t CriticalCapacity = 0;
    bool RevisionExhausted = false;
};

// Copies share immutable event storage and its exact charge. Neither extracting
// Events nor retaining a weak owner can separate the bytes from their lifetime.
class DiagnosticEventBuffer final {
public:
    using const_iterator = std::vector<Event>::const_iterator;
    using const_reverse_iterator = std::vector<Event>::const_reverse_iterator;
    [[nodiscard]] bool empty() const noexcept { return Values().empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return Values().size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return Values().capacity(); }
    [[nodiscard]] const Event* data() const noexcept { return Values().data(); }
    [[nodiscard]] const Event& front() const noexcept { return Values().front(); }
    [[nodiscard]] const Event& back() const noexcept { return Values().back(); }
    [[nodiscard]] const Event& operator[](std::size_t index) const noexcept { return Values()[index]; }
    [[nodiscard]] const_iterator begin() const noexcept { return Values().begin(); }
    [[nodiscard]] const_iterator end() const noexcept { return Values().end(); }
    [[nodiscard]] const_reverse_iterator rbegin() const noexcept { return Values().rbegin(); }
    [[nodiscard]] const_reverse_iterator rend() const noexcept { return Values().rend(); }
    [[nodiscard]] std::uint64_t BudgetBytes() const noexcept {
        return _storage ? _storage->Budget.Bytes() : 0;
    }

private:
    friend class EventLog;
    struct Storage final {
        // Members retire in reverse order: free event bytes before refunding.
        BudgetReservation Budget;
        std::vector<Event> Events;
    };
    [[nodiscard]] const std::vector<Event>& Values() const noexcept {
        static const std::vector<Event> empty;
        return _storage ? _storage->Events : empty;
    }
    std::shared_ptr<const Storage> _storage;
};

struct DiagnosticSnapshot final {
    DiagnosticEventBuffer Events;
    std::uint64_t OldestRevision = 1;
    std::uint64_t NextRevision = 1;
    std::uint64_t ContinuationRevision = 1;
    std::uint64_t DroppedCount = 0;
    std::uint64_t FailedEmitCount = 0;
    std::uint64_t BudgetRejectedCount = 0;
    bool RevisionGap = false;
    bool HasMore = false;
    bool RevisionExhausted = false;
    bool Complete = true;
};

class EventLog;

class DiagnosticReader final {
public:
    explicit DiagnosticReader(const EventLog& events) noexcept
        : _events(&events) {}

    [[nodiscard]] DiagnosticSnapshot Snapshot(
        std::uint64_t fromRevision = 1,
        std::size_t maximum = std::numeric_limits<std::size_t>::max()) const;

private:
    const EventLog* _events = nullptr;
};

class EventLog final {
public:
    static constexpr std::size_t DefaultCapacity = 4096;
    static constexpr std::size_t CriticalCapacity =
        BudgetMaximumCriticalDiagnosticSlots;

    explicit EventLog(std::uint64_t nextRevision = 1) noexcept
        : _nextRevision(nextRevision == 0 ? 1 : nextRevision) {}

    Result<void> BindBudget(BudgetLedger& budget) {
        auto lock = LockMutex(_mutex);
        if (_budget != nullptr || _size != 0 || _criticalSize != 0) {
            return Result<void>::Failure(
                "diagnostic.budget_bind_invalid",
                "Diagnostic budget binding must occur once before the first event.");
        }
        auto normal = budget.Reserve(BudgetReservationRequest{
            BudgetSubsystem::Diagnostic,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Known,
            sizeof(_events),
            0,
            BudgetScopeOwner{
                MakeTypeId("tye.diagnostic.window"), 1, 1},
        });
        if (!normal) {
            return Result<void>::Failure(normal.GetError());
        }
        auto normalToken = std::move(normal).Value();
        auto critical = budget.Reserve(BudgetReservationRequest{
            BudgetSubsystem::Diagnostic,
            BudgetAdmissionCategory::DiagnosticCritical,
            BudgetValueKind::Known,
            sizeof(_criticalEvents),
            0,
            BudgetScopeOwner{
                MakeTypeId("tye.diagnostic.critical_window"), 1, 1},
        });
        if (!critical) {
            return Result<void>::Failure(critical.GetError());
        }
        auto criticalToken = std::move(critical).Value();
        auto committedNormal = normalToken.Commit();
        if (!committedNormal) {
            return committedNormal;
        }
        auto committedCritical = criticalToken.Commit();
        if (!committedCritical) {
            return committedCritical;
        }
        _normalBudget = std::move(normalToken);
        _criticalBudget = std::move(criticalToken);
        _criticalLimit = budget.Config().CriticalDiagnosticSlots;
        _budget = &budget;
        return Result<void>::Success();
    }

    bool Emit(Event event) {
        auto lock = LockMutex(_mutex);
        return EmitLocked(std::move(event), false, true);
    }

    template <typename Factory>
    bool EmitKernel(Factory&& factory) noexcept {
        return EmitKernelImpl(std::forward<Factory>(factory), false);
    }

    template <typename Factory>
    bool EmitCriticalKernel(Factory&& factory) noexcept {
        return EmitKernelImpl(std::forward<Factory>(factory), true);
    }

private:
    static std::unique_lock<std::mutex> LockMutex(std::mutex& mutex) {
        try {
            if (const auto hook = event_log_test::ActiveLockHook.load(std::memory_order_acquire)) hook();
            return std::unique_lock<std::mutex>(mutex);
        } catch (const std::system_error&) {
            // Stop at the original facility before diagnostic/C ABI recovery
            // can reinterpret broken synchronization as missing evidence.
            std::fputs("TYE fatal: Host diagnostic synchronization failed.\n", stderr);
            std::abort();
        }
    }

    template <typename Factory>
    bool EmitKernelImpl(Factory&& factory, bool criticalFallback) noexcept {
        std::optional<Event> event;
        try {
            event.emplace(std::forward<Factory>(factory)());
            if (Emit(*event)) {
                return true;
            }
        } catch (...) {
            if (event.has_value() &&
                (criticalFallback || IsCritical(*event))) {
                try {
                    auto lock = LockMutex(_mutex);
                    if (EmitLocked(std::move(*event), true, false)) {
                        return true;
                    }
                } catch (...) {
                }
            }
        }
        RecordFailedEmission();
        return false;
    }

public:

    [[nodiscard]] DiagnosticReader Reader() const noexcept {
        return DiagnosticReader(*this);
    }

    [[nodiscard]] DiagnosticEventBuffer Snapshot() const {
        auto snapshot = Read(1, std::numeric_limits<std::size_t>::max());
        return std::move(snapshot.Events);
    }

    [[nodiscard]] std::size_t Count(std::string_view code) const noexcept {
        auto lock = LockMutex(_mutex);
        std::size_t count = 0;
        for (std::size_t offset = 0; offset < _size; ++offset) {
            if (_events[(_start + offset) % DefaultCapacity].Code == code) {
                ++count;
            }
        }
        for (std::size_t offset = 0; offset < _criticalSize; ++offset) {
            if (_criticalEvents[
                    (_criticalStart + offset) % _criticalLimit]
                    .Code == code) {
                ++count;
            }
        }
        return count;
    }

    [[nodiscard]] EventLogStats Stats() const noexcept {
        auto lock = LockMutex(_mutex);
        EventLogStats result;
        result.Retained = _size + _criticalSize;
        result.Capacity = DefaultCapacity + _criticalLimit;
        result.OldestRevision = OldestRevisionLocked();
        result.NextRevision = _nextRevision;
        result.DroppedCount = _droppedCount;
        result.FailedEmitCount =
            _failedEmitCount.load(std::memory_order_relaxed);
        result.BudgetRejectedCount =
            _budgetRejectedCount.load(std::memory_order_relaxed);
        result.CriticalRetained = _criticalSize;
        result.CriticalCapacity = _criticalLimit;
        result.RevisionExhausted = _revisionExhausted;
        return result;
    }

private:
    [[nodiscard]] static bool IsCritical(const Event& event) noexcept {
        const auto code = event.Code.View();
        return event.Level == Severity::CoreFatal ||
               event.Phase == DiagnosticPhase::Retire ||
               event.Phase == DiagnosticPhase::Shutdown ||
               code.starts_with("budget.");
    }

    static void SaturatingAdd(
        std::uint64_t& value,
        std::size_t increment) noexcept {
        const auto amount = static_cast<std::uint64_t>(increment);
        value = amount > std::numeric_limits<std::uint64_t>::max() - value
                    ? std::numeric_limits<std::uint64_t>::max()
                    : value + amount;
    }

    bool EmitLocked(
        Event event,
        bool critical,
        bool applyFailureHook) {
        const auto hook = event_log_test::ActiveEmitHook.load(
            std::memory_order_acquire);
        if (hook != nullptr) hook();
        if (_revisionExhausted ||
            _nextRevision == std::numeric_limits<std::uint64_t>::max()) {
            _revisionExhausted = true;
            return false;
        }
        if (applyFailureHook) {
            const auto storageFailureHook =
                event_log_test::ActiveStorageFailureHook.load(
                    std::memory_order_acquire);
            if (storageFailureHook != nullptr && storageFailureHook()) {
                throw std::bad_alloc{};
            }
        }

        const auto revision = _nextRevision;
        const auto nextRevision = revision + 1;
        event.Revision = revision;
        if (critical) {
            const auto retainedAfterTrim =
                _criticalLimit - std::max<std::size_t>(1, _criticalLimit / 4);
            const auto trim = _criticalSize >= _criticalLimit
                                  ? _criticalSize - retainedAfterTrim
                                  : 0;
            const auto writeIndex =
                (_criticalStart + _criticalSize) % _criticalLimit;
            _criticalEvents[writeIndex] = std::move(event);
            if (trim != 0) {
                _criticalStart =
                    (_criticalStart + trim) % _criticalLimit;
                _criticalSize -= trim;
                SaturatingAdd(_droppedCount, trim);
            }
            ++_criticalSize;
        } else {
            constexpr auto retainedAfterTrim =
                DefaultCapacity - DefaultCapacity / 4;
            const auto trim = _size >= DefaultCapacity
                                  ? _size - retainedAfterTrim
                                  : 0;
            const auto writeIndex = (_start + _size) % DefaultCapacity;
            _events[writeIndex] = std::move(event);
            if (trim != 0) {
                _start = (_start + trim) % DefaultCapacity;
                _size -= trim;
                SaturatingAdd(_droppedCount, trim);
            }
            ++_size;
        }
        _nextRevision = nextRevision;
        _revisionExhausted =
            nextRevision == std::numeric_limits<std::uint64_t>::max();
        return true;
    }

    void RecordFailedEmission() noexcept {
        auto observed = _failedEmitCount.load(std::memory_order_relaxed);
        while (observed != std::numeric_limits<std::uint64_t>::max() &&
               !_failedEmitCount.compare_exchange_weak(
                   observed,
                   observed + 1,
                   std::memory_order_relaxed,
                   std::memory_order_relaxed)) {
        }
    }

    void RecordBudgetRejection() const noexcept {
        auto observed = _budgetRejectedCount.load(std::memory_order_relaxed);
        while (observed != std::numeric_limits<std::uint64_t>::max() &&
               !_budgetRejectedCount.compare_exchange_weak(
                   observed,
                   observed + 1,
                   std::memory_order_relaxed,
                   std::memory_order_relaxed)) {
        }
    }

    friend class DiagnosticReader;

    [[nodiscard]] std::uint64_t OldestRevisionLocked() const noexcept {
        const auto normal =
            _size == 0 ? _nextRevision : _events[_start].Revision;
        const auto critical = _criticalSize == 0
                                  ? _nextRevision
                                  : _criticalEvents[_criticalStart].Revision;
        return std::min(normal, critical);
    }

    [[nodiscard]] DiagnosticSnapshot Read(
        std::uint64_t fromRevision,
        std::size_t maximum) const {
        auto lock = LockMutex(_mutex);
        DiagnosticSnapshot result;
        result.OldestRevision = OldestRevisionLocked();
        result.NextRevision = _nextRevision;
        result.DroppedCount = _droppedCount;
        result.FailedEmitCount =
            _failedEmitCount.load(std::memory_order_relaxed);
        result.BudgetRejectedCount =
            _budgetRejectedCount.load(std::memory_order_relaxed);
        result.RevisionExhausted = _revisionExhausted;

        const auto requested = fromRevision == 0 ? 1 : fromRevision;
        auto start = requested;
        if (requested < result.OldestRevision) {
            start = result.OldestRevision;
            result.RevisionGap = true;
        } else if (requested > result.NextRevision) {
            start = result.NextRevision;
            result.RevisionGap = true;
        }

        // Both rings are revision-sorted even when physically wrapped. Locate
        // this page before reserving reader memory; old evidence needs no copy.
        const auto seek = [start](const auto& ring, std::size_t begin,
                                  std::size_t size, std::size_t capacity) noexcept {
            std::size_t first = 0;
            auto last = size;
            while (first < last) {
                const auto middle = first + (last - first) / 2;
                if (ring[(begin + middle) % capacity].Revision < start) first = middle + 1;
                else last = middle;
            }
            return first;
        };
        auto normalOffset = seek(_events, _start, _size, DefaultCapacity);
        auto criticalOffset = seek(_criticalEvents, _criticalStart, _criticalSize, _criticalLimit);
        const auto count = std::min(maximum, _size - normalOffset + _criticalSize - criticalOffset);
        result.ContinuationRevision = start;
        result.HasMore = start < result.NextRevision;
        BudgetReservation scratchBudget;
        if (_budget != nullptr && count != 0) {
            if (count > std::numeric_limits<std::uint64_t>::max() /
                            sizeof(Event)) {
                result.Complete = false;
                RecordBudgetRejection();
                result.BudgetRejectedCount =
                    _budgetRejectedCount.load(std::memory_order_relaxed);
                return result;
            }
            const auto scratchBytes =
                static_cast<std::uint64_t>(count) * sizeof(Event);
            if (scratchBytes >
                _budget->Config().DiagnosticReaderScratchLimit) {
                result.Complete = false;
                RecordBudgetRejection();
                result.BudgetRejectedCount =
                    _budgetRejectedCount.load(std::memory_order_relaxed);
                return result;
            }
            auto reserved = _budget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Diagnostic,
                BudgetAdmissionCategory::Ordinary,
                BudgetValueKind::Known,
                scratchBytes,
                0,
                BudgetScopeOwner{
                    MakeTypeId("tye.diagnostic.reader"), start, count},
            });
            if (!reserved) {
                result.Complete = false;
                RecordBudgetRejection();
                result.BudgetRejectedCount =
                    _budgetRejectedCount.load(std::memory_order_relaxed);
                return result;
            }
            auto token = std::move(reserved).Value();
            auto committed = token.Commit();
            if (!committed) {
                result.Complete = false;
                RecordBudgetRejection();
                result.BudgetRejectedCount =
                    _budgetRejectedCount.load(std::memory_order_relaxed);
                return result;
            }
            scratchBudget = std::move(token);
        }
        std::shared_ptr<DiagnosticEventBuffer::Storage> storage;
        try {
            if (count != 0) {
                storage = std::make_shared<DiagnosticEventBuffer::Storage>();
                storage->Budget = std::move(scratchBudget);
                storage->Events.reserve(count);
                result.Events._storage = storage;
            }
        } catch (...) {
            storage.reset();
            result.Complete = false;
            RecordBudgetRejection();
            result.BudgetRejectedCount =
                _budgetRejectedCount.load(std::memory_order_relaxed);
            return result;
        }
        std::uint64_t expected = start;
        while (result.Events.size() < maximum &&
               (normalOffset < _size || criticalOffset < _criticalSize)) {
            const Event* next = nullptr;
            const auto* normal = normalOffset < _size
                                     ? &_events[(_start + normalOffset) %
                                                DefaultCapacity]
                                     : nullptr;
            const auto* critical = criticalOffset < _criticalSize
                                       ? &_criticalEvents[
                                             (_criticalStart + criticalOffset) %
                                             _criticalLimit]
                                       : nullptr;
            if (critical == nullptr ||
                (normal != nullptr && normal->Revision < critical->Revision)) {
                next = normal;
                ++normalOffset;
            } else {
                next = critical;
                ++criticalOffset;
            }
            if (next == nullptr) break;
            if (next->Revision != expected) result.RevisionGap = true;
            try {
                storage->Events.push_back(*next);
            } catch (...) {
                result.Complete = false;
                RecordBudgetRejection();
                result.BudgetRejectedCount =
                    _budgetRejectedCount.load(std::memory_order_relaxed);
                break;
            }
            expected = next->Revision + 1;
        }
        result.ContinuationRevision = result.Events.empty()
                                          ? start
                                          : result.Events.back().Revision + 1;
        result.HasMore = result.ContinuationRevision < result.NextRevision;
        return result;
    }

    mutable std::mutex _mutex;
    std::array<Event, DefaultCapacity> _events{};
    std::array<Event, CriticalCapacity> _criticalEvents{};
    std::size_t _start = 0;
    std::size_t _size = 0;
    std::size_t _criticalStart = 0;
    std::size_t _criticalSize = 0;
    std::size_t _criticalLimit = CriticalCapacity;
    std::uint64_t _nextRevision = 1;
    std::uint64_t _droppedCount = 0;
    std::atomic<std::uint64_t> _failedEmitCount{0};
    mutable std::atomic<std::uint64_t> _budgetRejectedCount{0};
    bool _revisionExhausted = false;
    BudgetLedger* _budget = nullptr;
    BudgetReservation _normalBudget;
    BudgetReservation _criticalBudget;
};

inline DiagnosticSnapshot DiagnosticReader::Snapshot(
    std::uint64_t fromRevision,
    std::size_t maximum) const {
    return _events == nullptr
               ? DiagnosticSnapshot{}
               : _events->Read(fromRevision, maximum);
}

}  // namespace tye

#endif  // TYE_COMMON_EVENT_LOG_HPP

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <common/include/coreOnly/tye/common/HostCodeOwnerFactory.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/DiagnosticBridge.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleBinaryApi.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>
#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include "../service/SharedLibrary.hpp"
#include "../service/ModuleShadowCache.hpp"
#include <ResourceManager/include/coreOnly/tye/resource/ResourceHostApiProvider.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif
#include "../service/ModuleLoadHostBridge.hpp"

namespace tye {

TyeAbiHostExtensionQueryApi MakeCAbiHostExtensionQuery(
    std::uint32_t scope,
    void* context,
    bool asyncAvailable) noexcept;

namespace {

std::atomic<module_manager_test::ModuleMutexHook> ModuleMutexHookForTesting{nullptr};
std::unique_lock<std::mutex> LockModuleMutex(std::mutex& mutex,
    module_manager_test::ModuleMutex kind, bool tryOnly = false) {
    try {
        if (const auto hook = ModuleMutexHookForTesting.load(std::memory_order_acquire)) hook(kind, &mutex, tryOnly);
        if (tryOnly) return std::unique_lock<std::mutex>(mutex, std::try_to_lock);
        return std::unique_lock<std::mutex>(mutex);
    } catch (const std::system_error&) {
        // Ordinary metadata allocation may recover; failure of the original
        // lifecycle/cleanup synchronization must stop before those catches.
        std::fputs("TYE fatal: Host module synchronization failed.\n", stderr);
        std::abort();
    }
}

using detail::ModuleLoadHostServices;
using detail::SetUnsupportedLoadTables;

std::uint64_t TakeLifecycleIdentity(std::uint64_t& next) noexcept {
    const auto issued = next;
    if (next != 0) {
        next = next == std::numeric_limits<std::uint64_t>::max() ? 0 : next + 1;
    }
    return issued;
}

std::atomic<std::uint64_t> GlobalShadowSerial{0};
std::atomic<module_manager_test::SourceObservationHook> SourceObservationHook{nullptr};
void ObserveSourceForTest(ModuleHandle module, module_manager_test::SourceObservationStage stage) noexcept {
    if (const auto hook = SourceObservationHook.load(std::memory_order_acquire)) hook(module, stage);
}

struct ModuleStartupTiming final {
    const char* Path = std::getenv("TYE_STARTUP_PHASE_TRACE");
    const char* Phase;
    const char* Name;
    std::chrono::steady_clock::time_point Begin;
    ModuleStartupTiming(const char* phase, const char* name) noexcept
        : Phase(phase), Name(name), Begin(Path ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    ~ModuleStartupTiming() {
        if (!Path) return;
        const auto end = std::chrono::steady_clock::now();
        if (auto* trace = std::fopen(Path, "a")) {
            std::fprintf(trace, "module.%s\t%s\t%lld\t%lld\n", Phase, Name,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(Begin.time_since_epoch()).count()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - Begin).count()));
            std::fclose(trace);
        }
    }
};
std::atomic<module_manager_test::RetirementClaimHook>
    RetirementClaimHookForTesting{nullptr};
std::atomic<module_manager_test::RetainedCleanupClaimHook>
    RetainedCleanupClaimHookForTesting{nullptr};
std::atomic<module_manager_test::ModuleDestroyHook>
    ModuleDestroyHookForTesting{nullptr};
std::atomic<module_manager_test::ServicesLifetimeHook> ServicesLifetimeHookForTesting{nullptr};
std::atomic<module_manager_test::LifecycleWakeRebindWaitHook>
    LifecycleWakeRebindWaitHookForTesting{nullptr};

bool ShouldFailCandidateRegistration(const char* kind) noexcept {
    const auto* requested =
        std::getenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE");
    if (requested == nullptr || kind == nullptr || *kind == '\0') return false;
    const auto length = std::strlen(kind);
    for (auto* cursor = requested; *cursor != '\0';) {
        while (*cursor == ',') ++cursor;
        const auto* end = std::strchr(cursor, ',');
        const auto tokenLength = end == nullptr
                                     ? std::strlen(cursor)
                                     : static_cast<std::size_t>(end - cursor);
        if (tokenLength == length && std::strncmp(cursor, kind, length) == 0) {
            return true;
        }
        if (end == nullptr) break;
        cursor = end + 1;
    }
    return false;
}

void NotifyRetirementClaimedForTest(
    module_manager_test::RetirementKind kind) noexcept {
    if (const auto hook = RetirementClaimHookForTesting.load(
            std::memory_order_acquire);
        hook != nullptr) {
        hook(kind);
    }
}

void NotifyRetainedCleanupClaimedForTest(
    std::size_t slot,
    std::uint64_t generation) noexcept {
    if (const auto hook = RetainedCleanupClaimHookForTesting.load(
            std::memory_order_acquire);
        hook != nullptr) {
        hook(slot, generation);
    }
}

void NotifyModuleDestroyForTest(ModuleGenerationOwner owner) noexcept {
    if (const auto hook = ModuleDestroyHookForTesting.load(
            std::memory_order_acquire);
        hook != nullptr) {
        hook(owner);
    }
}

void NotifyLifecycleWakeRebindWaitForTest() noexcept {
    if (const auto hook = LifecycleWakeRebindWaitHookForTesting.load(
            std::memory_order_acquire);
        hook != nullptr) {
        hook();
    }
}

template <typename Callback>
class ScopeExit final {
public:
    explicit ScopeExit(Callback callback) noexcept(
        std::is_nothrow_move_constructible_v<Callback>)
        : _callback(std::move(callback)) {}
    ~ScopeExit() noexcept {
        if (_active) {
            _callback();
        }
    }

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

    void Release() noexcept { _active = false; }

private:
    Callback _callback;
    bool _active = true;
};

class RetainedModuleCleanupRegistry final {
public:
    static constexpr std::size_t Capacity = 256;
    using ReapCallback = bool (*)(const std::shared_ptr<void>&) noexcept;

    struct Token final {
        std::size_t Index = Capacity;
        std::uint64_t Generation = 0;

        [[nodiscard]] bool IsValid() const noexcept {
            return Index < Capacity && Generation != 0;
        }
    };

    void Describe(Token token, ModuleCleanupDiagnosticRecord record) noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        if (!token.IsValid()) return;
        auto& slot = _slots[token.Index];
        if (slot.Generation != token.Generation ||
            (!slot.Reserved && slot.State == nullptr)) return;
        record.Slot = token.Index;
        record.SlotGeneration = token.Generation;
        slot.Diagnostic = record;
    }

    void SetPhase(Token token, ModuleCleanupPhase phase, std::uint32_t blocker) noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        if (!token.IsValid()) return;
        auto& slot = _slots[token.Index];
        if (slot.Generation != token.Generation ||
            (!slot.Reserved && slot.State == nullptr)) return;
        slot.Diagnostic.LastPhase = phase;
        slot.Diagnostic.ResourceBlocker = blocker;
    }

    [[nodiscard]] ModuleCleanupDiagnosticSnapshot DiagnosticSnapshot() const {
        ModuleCleanupDiagnosticSnapshot result;
        // Allocate before taking the registry lock; never inspect the mutable
        // LoadedGeneration or execute a DSO callback while collecting evidence.
        result.Entries.reserve(Capacity);
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        result.Capacity = Capacity;
        result.Reserved = _reserved;
        result.Retained = _resident;
        result.CapacityFailures = _capacityFailures;
        for (const auto& slot : _slots) {
            result.Burned += static_cast<std::size_t>(slot.Burned);
            if (!slot.Reserved && slot.State == nullptr) continue;
            auto record = slot.Diagnostic;
            record.Retained = slot.State != nullptr;
            record.Claimed = slot.Claimed;
            result.Entries.push_back(record);
        }
        return result;
    }

    [[nodiscard]] Token Reserve() noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        for (std::size_t index = 0; index < _slots.size(); ++index) {
            auto& slot = _slots[index];
            if (slot.Burned || slot.Reserved || slot.State != nullptr) {
                continue;
            }
            slot.Reserved = true;
            slot.Diagnostic = {};
            slot.Diagnostic.Slot = index;
            slot.Diagnostic.SlotGeneration = slot.Generation;
            ++_reserved;
            return Token{index, slot.Generation};
        }
        ++_capacityFailures;
        return {};
    }

    bool SetFreeGenerationForTesting(std::size_t index, std::uint64_t generation) noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        if (index >= Capacity || generation == 0) return false;
        auto& slot = _slots[index];
        if (slot.Reserved || slot.State != nullptr || slot.Claimed || slot.Burned || generation < slot.Generation) return false;
        slot.Generation = generation;
        return true;
    }

    void Release(Token token) noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        if (!MatchesReservationLocked(token)) return;
        auto& slot = _slots[token.Index];
        slot.Reserved = false;
        --_reserved;
        slot.Burned = !AdvanceGeneration(slot.Generation);
    }

    [[nodiscard]] bool Retain(
        Token token,
        const std::shared_ptr<void>& state,
        ReapCallback reap) noexcept {
        if (state == nullptr || reap == nullptr) return false;
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        if (!MatchesReservationLocked(token)) return false;
        auto& slot = _slots[token.Index];
        slot.State = state;
        slot.Reap = reap;
        slot.Reserved = false;
        --_reserved;
        ++_resident;
        ++_retained;
        return true;
    }

    void Pump() noexcept {
        struct Candidate final {
            std::size_t Index = Capacity;
            std::uint64_t Generation = 0;
            std::shared_ptr<void> State;
            ReapCallback Reap = nullptr;
        };
        std::array<Candidate, Capacity> candidates;
        std::size_t count = 0;
        {
            auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
            ++_pumpPasses;
            for (std::size_t index = 0; index < _slots.size(); ++index) {
                auto& slot = _slots[index];
                if (slot.State == nullptr || slot.Reap == nullptr ||
                    slot.Claimed) {
                    continue;
                }
                slot.Claimed = true;
                candidates[count++] = Candidate{
                    index, slot.Generation, slot.State, slot.Reap};
            }
        }

        std::array<std::shared_ptr<void>, Capacity> retired;
        std::size_t retiredCount = 0;
        for (std::size_t index = 0; index < count; ++index) {
            auto& candidate = candidates[index];
            NotifyRetainedCleanupClaimedForTest(
                candidate.Index, candidate.Generation);
            const bool reaped = candidate.Reap(candidate.State);
            auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
            auto& slot = _slots[candidate.Index];
            if (slot.Generation != candidate.Generation ||
                slot.State != candidate.State || !slot.Claimed) {
                continue;
            }
            if (!reaped) {
                slot.Claimed = false;
                continue;
            }
            retired[retiredCount++] = std::move(slot.State);
            slot.Reap = nullptr;
            slot.Claimed = false;
            slot.Burned = !AdvanceGeneration(slot.Generation);
            --_resident;
            ++_reaped;
        }
        for (std::size_t index = 0; index < retiredCount; ++index) {
            retired[index].reset();
        }
    }

    void Notify() noexcept {
        Pump();
    }

    [[nodiscard]] module_manager_test::RetainedModuleCleanupSnapshot
    Snapshot() const noexcept {
        auto lock = LockModuleMutex(_mutex, module_manager_test::ModuleMutex::CleanupRegistry);
        std::size_t claimed = 0;
        for (const auto& slot : _slots) {
            claimed += static_cast<std::size_t>(slot.Claimed);
        }
        return module_manager_test::RetainedModuleCleanupSnapshot{
            Capacity,
            _reserved,
            _resident,
            _retained,
            _reaped,
            _capacityFailures,
            0,
            _pumpPasses,
            claimed,
            false,
            false,
        };
    }

private:
    struct Slot final {
        std::uint64_t Generation = 1;
        bool Reserved = false;
        bool Burned = false;
        bool Claimed = false;
        std::shared_ptr<void> State;
        ReapCallback Reap = nullptr;
        ModuleCleanupDiagnosticRecord Diagnostic;
    };

    [[nodiscard]] bool MatchesReservationLocked(Token token) const noexcept {
        return token.IsValid() && token.Index < _slots.size() &&
               _slots[token.Index].Generation == token.Generation &&
               _slots[token.Index].Reserved &&
               _slots[token.Index].State == nullptr;
    }

    static bool AdvanceGeneration(std::uint64_t& generation) noexcept {
        if (generation == std::numeric_limits<std::uint64_t>::max()) {
            return false;
        }
        ++generation;
        return true;
    }

    mutable std::mutex _mutex;
    std::array<Slot, Capacity> _slots;
    std::size_t _reserved = 0;
    std::size_t _resident = 0;
    std::size_t _retained = 0;
    std::size_t _reaped = 0;
    std::size_t _capacityFailures = 0;
    std::size_t _pumpPasses = 0;
};

RetainedModuleCleanupRegistry* ProcessRetainedModuleCleanupRegistry()
    noexcept {
    static RetainedModuleCleanupRegistry* registry = []() noexcept {
        return new (std::nothrow) RetainedModuleCleanupRegistry();
    }();
    return registry;
}

class RetainedModuleCleanupReservation final {
public:
    RetainedModuleCleanupReservation() noexcept = default;
    ~RetainedModuleCleanupReservation() { Release(); }

    RetainedModuleCleanupReservation(
        const RetainedModuleCleanupReservation&) = delete;
    RetainedModuleCleanupReservation& operator=(
        const RetainedModuleCleanupReservation&) = delete;

    RetainedModuleCleanupReservation(
        RetainedModuleCleanupReservation&& other) noexcept
        : _registry(std::exchange(other._registry, nullptr)),
          _token(std::exchange(
              other._token, RetainedModuleCleanupRegistry::Token{})) {}

    RetainedModuleCleanupReservation& operator=(
        RetainedModuleCleanupReservation&& other) noexcept {
        if (this == &other) return *this;
        Release();
        _registry = std::exchange(other._registry, nullptr);
        _token = std::exchange(
            other._token, RetainedModuleCleanupRegistry::Token{});
        return *this;
    }

    [[nodiscard]] static RetainedModuleCleanupReservation Reserve() noexcept {
        RetainedModuleCleanupReservation result;
        result._registry = ProcessRetainedModuleCleanupRegistry();
        if (result._registry != nullptr) {
            result._token = result._registry->Reserve();
        }
        if (!result._token.IsValid()) result._registry = nullptr;
        return result;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return _registry != nullptr && _token.IsValid();
    }

    void Release() noexcept {
        if (*this) _registry->Release(_token);
        _registry = nullptr;
        _token = {};
    }

    void Describe(ModuleCleanupDiagnosticRecord record) noexcept {
        if (*this) _registry->Describe(_token, record);
    }

    void SetPhase(ModuleCleanupPhase phase, std::uint32_t blocker = 0) noexcept {
        if (*this) _registry->SetPhase(_token, phase, blocker);
    }

    [[nodiscard]] bool Retain(
        const std::shared_ptr<void>& state,
        RetainedModuleCleanupRegistry::ReapCallback reap) noexcept {
        auto* registry = _registry;
        const auto token = _token;
        if (!*this || !registry->Retain(token, state, reap)) return false;
        // Keep a generation-checked diagnostic observer after ownership transfer.
        // Release ignores resident slots; only the registry pump releases them.
        return true;
    }

private:
    RetainedModuleCleanupRegistry* _registry = nullptr;
    RetainedModuleCleanupRegistry::Token _token;
};

struct FileStamp {
    std::filesystem::file_time_type LastWrite;
    std::uintmax_t Size = 0;
    std::uint64_t Device = 0, File = 0;
    std::int64_t ChangeSeconds = 0, ChangeNanoseconds = 0;
    service::ResourceDigest Content{};

    bool SameMetadata(const FileStamp& other) const noexcept {
        return LastWrite == other.LastWrite && Size == other.Size && Device == other.Device &&
            File == other.File && ChangeSeconds == other.ChangeSeconds && ChangeNanoseconds == other.ChangeNanoseconds;
    }

    friend bool operator==(const FileStamp&, const FileStamp&) = default;
};

std::string ReadFixedText(const char* text, std::size_t capacity) {
    std::size_t length = 0;
    while (length < capacity && text[length] != '\0') {
        ++length;
    }
    return std::string(text, length);
}

enum class StateWriterFailure : std::uint8_t {
    None,
    InvalidInput,
    SizeOverflow,
    BudgetExceeded,
    TotalBudgetExceeded,
    AllocationFailed,
};

struct StateWriterContext final {
    std::vector<std::uint8_t> Bytes;
    std::size_t MaximumBytes = 0;
    std::size_t MaximumTotalBytes = std::numeric_limits<std::size_t>::max();
    StateWriterFailure Failure = StateWriterFailure::None;
};

Result<std::vector<std::uint8_t>> CaptureModuleInstanceState(
    const TyeModuleRootV15& api,
    std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    StateWriterContext context;
    context.MaximumBytes = maximumBytes;
    context.MaximumTotalBytes = maximumTotalBytes;
    if (api.CaptureInstance == nullptr) {
        return Result<std::vector<std::uint8_t>>::Success({});
    }
    TyeAbiStateWriter writer{
        &context,
        [](void* userData, const void* data, std::uint64_t size) {
            if (userData == nullptr) {
                return 0u;
            }
            auto& state = *static_cast<StateWriterContext*>(userData);
            if (state.Failure != StateWriterFailure::None) return 0u;
            if (data == nullptr && size != 0) {
                state.Failure = StateWriterFailure::InvalidInput;
                return 0u;
            }
            if (size > std::numeric_limits<std::size_t>::max()) {
                state.Failure = StateWriterFailure::SizeOverflow;
                return 0u;
            }
            const auto bytes = static_cast<std::size_t>(size);
            if (state.Bytes.size() > state.MaximumBytes ||
                bytes > state.MaximumBytes - state.Bytes.size()) {
                state.Failure = StateWriterFailure::BudgetExceeded;
                return 0u;
            }
            if (state.Bytes.size() > state.MaximumTotalBytes ||
                bytes > state.MaximumTotalBytes - state.Bytes.size()) {
                state.Failure = StateWriterFailure::TotalBudgetExceeded;
                return 0u;
            }
            if (bytes == 0) return 1u;
            try {
                if (ShouldFailCandidateRegistration("state_writer")) {
                    throw std::bad_alloc{};
                }
                const auto* begin = static_cast<const std::uint8_t*>(data);
                state.Bytes.insert(state.Bytes.end(), begin, begin + bytes);
                return 1u;
            } catch (...) {
                state.Failure = StateWriterFailure::AllocationFailed;
                return 0u;
            }
        },
    };
    TyeAbiModuleError error{};
    const auto captured = api.CaptureInstance(api.Instance, &writer, &error);
    if (context.Failure != StateWriterFailure::None) {
        switch (context.Failure) {
            case StateWriterFailure::InvalidInput:
                return Result<std::vector<std::uint8_t>>::Failure(
                    "module.instance_state_writer_invalid",
                    "The module supplied an invalid instance-state write.");
            case StateWriterFailure::SizeOverflow:
                return Result<std::vector<std::uint8_t>>::Failure(
                    "module.instance_state_size_overflow",
                    "The module instance-state size cannot be represented by the Host.");
            case StateWriterFailure::BudgetExceeded:
                return Result<std::vector<std::uint8_t>>::Failure(
                    "module.instance_state_budget_exceeded",
                    "The module instance state exceeds the Host transaction byte budget.");
            case StateWriterFailure::AllocationFailed:
                return Result<std::vector<std::uint8_t>>::Failure(
                    "module.instance_state_allocation_failed",
                    "The Host could not allocate the bounded module instance-state buffer.");
            case StateWriterFailure::TotalBudgetExceeded:
                return Result<std::vector<std::uint8_t>>::Failure(
                    "module.instance_state_total_budget_exceeded",
                    "The module instance state exceeds the remaining Host total transaction byte budget.");
            case StateWriterFailure::None:
                break;
        }
    }
    if (captured == 0) {
        auto code = ReadFixedText(
            error.Code, abi::ModuleErrorCodeCapacity);
        auto message = ReadFixedText(
            error.Message, abi::ModuleErrorMessageCapacity);
        return Result<std::vector<std::uint8_t>>::Failure(
            code.empty()
                ? "module.instance_state_capture_failed"
                : std::move(code),
            message.empty()
                ? "The current module generation rejected instance-state capture."
                : std::move(message));
    }
    return Result<std::vector<std::uint8_t>>::Success(
        std::move(context.Bytes));
}

Result<void> RestoreModuleInstanceState(
    TyeModuleRootV15& api,
    const std::vector<std::uint8_t>& state) {
    if (api.RestoreInstance == nullptr) {
        return state.empty()
                   ? Result<void>::Success()
                   : Result<void>::Failure(
                         "module.instance_state_restore_missing",
                         "The replacement generation cannot restore captured module-instance state.");
    }
    const TyeAbiStateReader reader{
        state.empty() ? nullptr : state.data(),
        static_cast<std::uint64_t>(state.size())};
    TyeAbiModuleError error{};
    if (api.RestoreInstance(api.Instance, &reader, &error) == 0) {
        auto code = ReadFixedText(
            error.Code, abi::ModuleErrorCodeCapacity);
        auto message = ReadFixedText(
            error.Message, abi::ModuleErrorMessageCapacity);
        return Result<void>::Failure(
            code.empty()
                ? "module.instance_state_restore_failed"
                : std::move(code),
            message.empty()
                ? "The replacement generation rejected module-instance state."
                : std::move(message));
    }
    return Result<void>::Success();
}

Result<FileStamp> ReadFileStamp(const std::filesystem::path& path, bool withContent = true) {
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) {
        return Result<FileStamp>::Failure(
            "module.source_missing",
            "The reload source library does not exist.");
    }
    if (!std::filesystem::is_regular_file(path, error) || error) {
        return Result<FileStamp>::Failure(
            "module.source_not_file",
            "The reload source path is not a regular file.");
    }

    const auto lastWrite = std::filesystem::last_write_time(path, error);
    if (error) {
        return Result<FileStamp>::Failure(
            "module.source_timestamp_failed",
            "The reload source timestamp could not be read.");
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error) {
        return Result<FileStamp>::Failure(
            "module.source_size_failed",
            "The reload source size could not be read.");
    }
    FileStamp stamp{lastWrite, size};
#if defined(_WIN32)
    const auto file = ::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return Result<FileStamp>::Failure("module.source_identity_failed", "Could not open module file identity.");
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    const bool read = ::GetFileInformationByHandle(file, &info) &&
        ::GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic));
    ::CloseHandle(file);
    if (!read) return Result<FileStamp>::Failure("module.source_identity_failed", "Could not read module file identity.");
    stamp.Device = info.dwVolumeSerialNumber;
    stamp.File = (std::uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    stamp.ChangeSeconds = basic.ChangeTime.QuadPart;
#else
    struct stat identity{};
    if (::stat(path.c_str(), &identity) != 0)
        return Result<FileStamp>::Failure("module.source_identity_failed", "Could not read module file identity.");
    stamp.Device = static_cast<std::uint64_t>(identity.st_dev);
    stamp.File = static_cast<std::uint64_t>(identity.st_ino);
#if defined(__APPLE__)
    stamp.ChangeSeconds = identity.st_ctimespec.tv_sec;
    stamp.ChangeNanoseconds = identity.st_ctimespec.tv_nsec;
#else
    stamp.ChangeSeconds = identity.st_ctim.tv_sec;
    stamp.ChangeNanoseconds = identity.st_ctim.tv_nsec;
#endif
#endif
    if (withContent) {
        auto digest = service::Sha256File(path);
        if (!digest) return Result<FileStamp>::Failure("module.source_hash_failed", "Could not hash module source contents.");
        auto after = ReadFileStamp(path, false);
        if (!after || !stamp.SameMetadata(after.Value())) return Result<FileStamp>::Failure(
            "module.source_changed_during_observation", "The module changed while collecting source evidence; retry the observation.");
        stamp.Content = digest.Value();
    }
    return Result<FileStamp>::Success(stamp);
}

Result<std::filesystem::path> ResolveSourceLibrary(
    const std::filesystem::path& requested) {
    if (requested.empty()) {
        return Result<std::filesystem::path>::Failure(
            "module.empty_source",
            "A module requires a source library path.");
    }

    if (requested.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
        return Result<std::filesystem::path>::Failure(
            "module.canonical_path_failed", "The source library path contains an embedded NUL.");
    }
    std::error_code error;
    auto absolute = std::filesystem::absolute(requested, error);
    if (error) {
        return Result<std::filesystem::path>::Failure(
            "module.absolute_path_failed",
            "The reload source path could not be made absolute.");
    }
    auto canonical = std::filesystem::weakly_canonical(absolute, error);
    if (error) {
        return Result<std::filesystem::path>::Failure(
            "module.canonical_path_failed",
            "The reload source path could not be canonicalized.");
    }
    auto stamp = ReadFileStamp(canonical);
    if (!stamp) {
        return Result<std::filesystem::path>::Failure(stamp.GetError());
    }
    return Result<std::filesystem::path>::Success(std::move(canonical));
}

std::string SanitizeFileName(std::string name) {
    for (char& character : name) {
        const auto value = static_cast<unsigned char>(character);
        if (!std::isalnum(value) && character != '-' && character != '_') {
            character = '_';
        }
    }
    return name.empty() ? "Module" : name;
}

std::filesystem::path DefaultShadowDirectory(
    const std::filesystem::path& source,
    const std::string& moduleName) {
    const auto buildDirectory = source.parent_path();
    if (buildDirectory.filename() == "Build") {
        return buildDirectory.parent_path() / "HotReload" /
               SanitizeFileName(moduleName);
    }
    return buildDirectory / ".tye_hot_reload" /
           SanitizeFileName(moduleName);
}

Result<std::filesystem::path> ResolveManifestLibrary(
    const ModuleManifest& manifest) {
    auto resolved = project::ResolveExistingPathWithinRoot(
        manifest.ManifestPath.parent_path(), manifest.Binary);
    if (!resolved) {
        return Result<std::filesystem::path>::Failure(
            "module.manifest_binary_invalid",
            resolved.GetError().Message());
    }
    return resolved;
}

void EmitFailure(
    EventLog& events,
    std::string_view code, std::string_view message,
    ModuleGenerationOwner owner = {}) {
    events.EmitKernel([&] {
        return Event::Create(
            Severity::RecoverableError,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), owner),
            std::move(code),
            std::move(message),
            owner.IsValid()
                ? std::vector<DiagnosticSubject>{HostVerifiedDiagnosticSubject(
                      abi::MakeModuleSubject(owner))}
                : std::vector<DiagnosticSubject>{});
    });
}

void EmitGenerationRetirementBlocked(
    EventLog& events,
    ModuleGenerationOwner owner,
    bool invariantFailure) noexcept {
    events.EmitKernel([&] {
        return Event::Create(
            invariantFailure ? Severity::RecoverableError : Severity::Warning,
            DiagnosticPhase::Retire,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), owner),
            invariantFailure
                ? "module.generation_retirement_invariant_failed"
                : "module.generation_retirement_busy",
            invariantFailure
                ? "A committed retired generation is missing from the resident registry; physical retirement remains fail-closed."
                : "A retired module generation remains resident while existing code references drain.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
}

void EmitGenerationRetired(
    EventLog& events,
    ModuleGenerationOwner owner) noexcept {
    events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Retire,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), owner),
            "module.generation_retired",
            "A retired module generation was physically released outside EpochBoundary.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
}

void EmitPhysicalRetirementBlocked(
    EventLog& events,
    ModuleGenerationOwner owner) noexcept {
    events.EmitKernel([&] {
        return Event::Create(
            Severity::RecoverableError,
            DiagnosticPhase::Retire,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), owner),
            "module.generation_physical_retirement_blocked",
            "The generation remains resident because its library or shadow copy could not be released.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
}

}  // namespace

ModuleCleanupDiagnosticSnapshot ModuleManager::ProcessCleanupDiagnosticSnapshot() {
    const auto* registry = ProcessRetainedModuleCleanupRegistry();
    return registry == nullptr ? ModuleCleanupDiagnosticSnapshot{}
                               : registry->DiagnosticSnapshot();
}

namespace module_manager_test {

void SetModuleMutexHook(ModuleMutexHook hook) noexcept {
    ModuleMutexHookForTesting.store(hook, std::memory_order_release);
}

void SetRetirementClaimHook(RetirementClaimHook hook) noexcept {
    RetirementClaimHookForTesting.store(hook, std::memory_order_release);
}

void SetRetainedCleanupClaimHook(RetainedCleanupClaimHook hook) noexcept {
    RetainedCleanupClaimHookForTesting.store(hook, std::memory_order_release);
}

void SetModuleDestroyHook(ModuleDestroyHook hook) noexcept {
    ModuleDestroyHookForTesting.store(hook, std::memory_order_release);
}
void SetServicesLifetimeHook(ServicesLifetimeHook hook) noexcept {
    ServicesLifetimeHookForTesting.store(hook, std::memory_order_release);
}

void SetLifecycleWakeRebindWaitHook(
    LifecycleWakeRebindWaitHook hook) noexcept {
    LifecycleWakeRebindWaitHookForTesting.store(
        hook, std::memory_order_release);
}

void SetSourceObservationHook(SourceObservationHook hook) noexcept {
    ::tye::SourceObservationHook.store(hook, std::memory_order_release);
}

ModuleReloadCommitStatus LastReloadCommitStatus(
    const ModuleChangeCandidate& candidate) noexcept {
    return candidate._lastCommitStatus;
}

RetainedModuleCleanupSnapshot
RetainedModuleCleanupSnapshotForTesting() noexcept {
    const auto* registry = ProcessRetainedModuleCleanupRegistry();
    return registry == nullptr ? RetainedModuleCleanupSnapshot{}
                               : registry->Snapshot();
}

void NotifyRetainedModuleCleanupForTesting() noexcept {
    if (auto* registry = ProcessRetainedModuleCleanupRegistry();
        registry != nullptr) {
        registry->Notify();
    }
}

std::shared_ptr<void> ReserveCleanupSlotForTesting() {
    auto reservation = RetainedModuleCleanupReservation::Reserve();
    if (!reservation) return {};
    return std::make_shared<RetainedModuleCleanupReservation>(std::move(reservation));
}

bool SetFreeCleanupSlotGenerationForTesting(std::size_t slot, std::uint64_t generation) noexcept {
    auto* registry = ProcessRetainedModuleCleanupRegistry();
    return registry != nullptr && registry->SetFreeGenerationForTesting(slot, generation);
}

bool TransferCleanupSlotForTesting(const std::shared_ptr<void>& reservation,
                                  const std::shared_ptr<void>& state,
                                  bool (*reap)(const std::shared_ptr<void>&) noexcept) noexcept {
    return reservation != nullptr &&
        static_cast<RetainedModuleCleanupReservation*>(reservation.get())->Retain(state, reap);
}

std::shared_ptr<const void> RetainInstalledGenerationForTesting(
    const ModuleManager& manager,
    ModuleHandle module) {
    auto retained = manager.RetainInstalledGeneration(module);
    return retained ? std::move(retained).Value()
                    : std::shared_ptr<const void>{};
}

}  // namespace module_manager_test

struct ModuleManagerLifetimeGate final {
    explicit ModuleManagerLifetimeGate(ModuleManager& owner) noexcept
        : Owner(&owner), OwnerThread(std::this_thread::get_id()) {}

    void RequestLifecycleWork() noexcept {
        WorkReady.store(true, std::memory_order_release);
        auto revision = WorkRevision.load(std::memory_order_relaxed);
        while (revision != std::numeric_limits<std::uint64_t>::max() &&
               !WorkRevision.compare_exchange_weak(
                   revision, revision + 1, std::memory_order_release,
                   std::memory_order_relaxed)) {}
        void* context = nullptr;
        void (*notify)(void*) noexcept = nullptr;
        {
            std::lock_guard lock(Mutex);
            if (Owner != nullptr) {
                context = WakeContext;
                notify = Wake;
                if (context != nullptr && notify != nullptr) {
                    ++ActiveWakeCalls;
                }
            }
        }
        if (context == nullptr || notify == nullptr) return;
        notify(context);
        {
            std::lock_guard lock(Mutex);
            --ActiveWakeCalls;
        }
        WakeDrained.notify_all();
    }

    void BindWake(
        void* context,
        void (*notify)(void*) noexcept) noexcept {
        std::unique_lock lock(Mutex);
        WakeContext = nullptr;
        Wake = nullptr;
        if (ActiveWakeCalls != 0) {
            NotifyLifecycleWakeRebindWaitForTest();
        }
        WakeDrained.wait(lock, [&] { return ActiveWakeCalls == 0; });
        if (Owner != nullptr) {
            WakeContext = context;
            Wake = notify;
        }
        const bool notifyPending = Owner != nullptr && context != nullptr &&
                                   notify != nullptr &&
                                   WorkReady.load(std::memory_order_acquire);
        if (notifyPending) ++ActiveWakeCalls;
        lock.unlock();
        if (!notifyPending) return;
        notify(context);
        lock.lock();
        --ActiveWakeCalls;
        lock.unlock();
        WakeDrained.notify_all();
    }

    std::mutex Mutex;
    std::condition_variable WakeDrained;
    ModuleManager* Owner = nullptr;
    std::thread::id OwnerThread;
    void* WakeContext = nullptr;
    void (*Wake)(void*) noexcept = nullptr;
    std::size_t ActiveWakeCalls = 0;
    std::size_t ActiveOwnerCalls = 0;
    std::atomic<bool> WorkReady{false};
    std::atomic<std::uint64_t> WorkRevision{0};
};

ModuleUnloadCandidate::~ModuleUnloadCandidate() {
    if (State() != ModuleUnloadState::Prepared) return;
    const auto lifetimeGate = _lifetimeGate;
    if (lifetimeGate == nullptr) return;
    std::lock_guard lock(lifetimeGate->Mutex);
    if (lifetimeGate->Owner != nullptr) {
        lifetimeGate->Owner->CancelUnload(*this);
    }
}

ModuleUnloadCandidate::ModuleUnloadCandidate(
    ModuleUnloadCandidate&& other) noexcept
    : _lifetimeGate(std::move(other._lifetimeGate)),
      _retirementToken(std::exchange(other._retirementToken, 0)),
      _owner(std::exchange(other._owner, {})),
      _preflightGeneration(std::exchange(other._preflightGeneration, 0)),
      _capabilityRevision(std::exchange(other._capabilityRevision, 0)),
      _status(std::move(other._status)),
      _state(std::move(other._state)) {}

ModuleUnloadCandidate& ModuleUnloadCandidate::operator=(
    ModuleUnloadCandidate&& other) noexcept {
    if (this == &other) return *this;
    this->~ModuleUnloadCandidate();
    new (this) ModuleUnloadCandidate(std::move(other));
    return *this;
}

ModuleChangeCandidate::~ModuleChangeCandidate() {
    if (State() != ModuleChangeState::Prepared) return;
    const auto lifetimeGate = _lifetimeGate;
    ModuleManager* owner = nullptr;
    if (lifetimeGate != nullptr) {
        std::lock_guard lock(lifetimeGate->Mutex);
        if (lifetimeGate->Owner != nullptr &&
            lifetimeGate->OwnerThread == std::this_thread::get_id()) {
            owner = lifetimeGate->Owner;
            ++lifetimeGate->ActiveOwnerCalls;
        }
    }
    if (owner != nullptr) {
        owner->CancelReload(*this);
        {
            std::lock_guard lock(lifetimeGate->Mutex);
            --lifetimeGate->ActiveOwnerCalls;
        }
        lifetimeGate->WakeDrained.notify_all();
        return;
    }
    ModuleChangeState expected = ModuleChangeState::Prepared;
    if (_status != nullptr && _status->compare_exchange_strong(
                                  expected,
                                  ModuleChangeState::Cancelled,
                                  std::memory_order_acq_rel)) {
        if (lifetimeGate != nullptr) {
            lifetimeGate->RequestLifecycleWork();
        }
    }
}

ModuleChangeCandidate::ModuleChangeCandidate(
    ModuleChangeCandidate&& other) noexcept
    : _lifetimeGate(std::move(other._lifetimeGate)),
      _retirementToken(std::exchange(other._retirementToken, 0)),
      _module(std::exchange(other._module, {})),
      _previous(std::exchange(other._previous, {})),
      _candidate(std::exchange(other._candidate, {})),
      _requestGeneration(std::exchange(other._requestGeneration, 0)),
      _capabilityRevision(std::exchange(other._capabilityRevision, 0)),
      _resources(other._resources),
      _codeLifetime(std::move(other._codeLifetime)),
      _source(std::move(other._source)),
      _descriptor(std::move(other._descriptor)),
      _status(std::move(other._status)),
      _state(std::move(other._state)),
      _requiresInstanceStateMigration(std::exchange(
          other._requiresInstanceStateMigration, false)),
      _lastCommitStatus(std::exchange(
          other._lastCommitStatus, ModuleReloadCommitStatus::Invalid)) {
    other._resources = {};
}

ModuleChangeCandidate& ModuleChangeCandidate::operator=(
    ModuleChangeCandidate&& other) noexcept {
    if (this == &other) return *this;
    this->~ModuleChangeCandidate();
    new (this) ModuleChangeCandidate(std::move(other));
    return *this;
}

const ModuleDescriptorSnapshot& ModuleChangeCandidate::Descriptor() const noexcept {
    return _source ? _source->Descriptor() : *_descriptor;
}

const ModuleDescriptorSnapshot& ModuleDefinitionLease::Descriptor() const noexcept {
    return _source ? _source->Descriptor() : *_descriptor;
}

struct ModuleManager::Lifecycle {
    struct LoadedGeneration {
        LoadedGeneration(
            ModuleHandle loadedModule,
            std::uint64_t loadedCodeGeneration,
            FileStamp loadedSourceStamp,
            RetainedModuleCleanupReservation cleanupReservation,
            BudgetReservation hostBudget,
            BudgetReservation opaqueBudget)
            : HostBudget(std::move(hostBudget)),
              Module(loadedModule),
              CodeGeneration(loadedCodeGeneration),
              SourceStamp(loadedSourceStamp),
              CleanupReservation(std::move(cleanupReservation)),
              OpaqueBudget(std::move(opaqueBudget)),
              ResourceHostSealed(true),
              ResourceCleanupComplete(true),
              ResourceHostClosed(true) {
            constexpr std::uint64_t metadataEstimate =
                sizeof(LoadedGeneration) + sizeof(ModuleLoadHostServices) + sizeof(DiagnosticBridge);
            const auto estimated = static_cast<std::uint64_t>(SourceStamp.Size) + metadataEstimate;
            const auto covered = HostBudget.Bytes();
            CleanupReservation.Describe(ModuleCleanupDiagnosticRecord{
                .Owner = ModuleGenerationOwner{Module, CodeGeneration},
                .EstimatedBytes = estimated,
                .CoveredEstimatedBytes = covered,
                .UncoveredEstimatedBytes = estimated > covered ? estimated - covered : 0,
                .OpaqueAdmissionBytes = OpaqueBudget.Bytes(),
            });
        }

        ~LoadedGeneration() {
            // Module Destroy belongs to a lifecycle/control owner. A final
            // shared_ptr release on an arbitrary thread may continue only the
            // physical phases after owner-side Destroy has completed.
            if (DestroyFinished && RetirePhysical()) return;
            Library.Abandon();
        }

        void DestroyInstance() noexcept {
            if (DestroyStarted) return;
            // A table snapshot can have no ExternalLease while still referring
            // to instance-owned codec Context. Do not destroy that Context.
            if (ResourceCodePins.load(std::memory_order_acquire) != 0) return;
            CleanupReservation.SetPhase(ModuleCleanupPhase::Destroy);
            DestroyStarted = true;
            ResourceHost.BeginOwnerCleanup();
            if (Diagnostics != nullptr) {
                Diagnostics->BeginQuiesce();
                Diagnostics->SetPhase(DiagnosticPhase::Destroy);
            }
            const auto destroy = std::exchange(Api.Destroy, nullptr);
            const auto instance = std::exchange(Api.Instance, nullptr);
            if (destroy != nullptr) {
                NotifyModuleDestroyForTest(
                    ModuleGenerationOwner{Module, CodeGeneration});
                destroy(instance);
            }
            if (Diagnostics != nullptr) {
                Diagnostics->CloseCallbacksAndWait();
            }
            DestroyFinished = true;
        }

        void InstallResourceHost(ResourceHostApiBinding resourceHost) noexcept {
            ResourceHost = std::move(resourceHost);
            ResourceHostSealed = false;
            ResourceCleanupComplete = false;
            ResourceHostClosed = false;
        }

        [[nodiscard]] bool SealResourceHostForCleanup() noexcept {
            if (ResourceHostSealed) return true;
            if (!ResourceHost.TrySealOwnerCleanup()) {
                LastCleanup = ResourceOwnerCleanupReport{
                    .RemainingResources = 1,
                    .Blocker =
                        ResourceOwnerCleanupBlocker::ActiveHostCalls};
                CleanupReservation.SetPhase(ModuleCleanupPhase::Resources,
                    static_cast<std::uint32_t>(LastCleanup.Blocker));
                return false;
            }
            ResourceHostSealed = true;
            return true;
        }

        [[nodiscard]] bool CleanupOwnerResources() noexcept {
            if (ResourceCleanupComplete) return true;
            if (!SealResourceHostForCleanup()) return false;
            const auto report = ResourceHost.ReleaseOwnerResources(
                ModuleGenerationOwner{Module, CodeGeneration});
            LastCleanup = report;
            CleanupReservation.SetPhase(ModuleCleanupPhase::Resources,
                static_cast<std::uint32_t>(report.Blocker));
            if (!report.Complete()) return false;
            ResourceHost.CloseOwnerHost();
            ResourceHostClosed = true;
            ResourceCleanupComplete = true;
            return true;
        }

        [[nodiscard]] bool RetirePhysical() noexcept {
            if (PhysicallyRetired) return true;
            DestroyInstance();
            if (!DestroyFinished || !CleanupOwnerResources() ||
                !ResourceHostClosed) {
                return false;
            }
            CleanupReservation.SetPhase(ModuleCleanupPhase::LibraryClose);
            if (ShouldFailCandidateRegistration("retire_close")) {
                return false;
            }
            if (!Library.Close()) {
                return false;
            }
            if (ShadowCreated) {
                CleanupReservation.SetPhase(ModuleCleanupPhase::ShadowRemoval);
                if (ShouldFailCandidateRegistration("retire_shadow")) {
                    return false;
                }
                std::error_code error;
                static_cast<void>(std::filesystem::remove(ShadowPath, error));
                if (error) return false;
                ShadowCreated = false;
                ShadowPath.clear();
            }
            if (CachedImage) {
                CleanupReservation.SetPhase(ModuleCleanupPhase::ShadowRemoval);
                std::error_code error;
                if (!CachedImage->RemoveCachedImage(error)) return false;
            }
            CachedImage.reset();
            PhysicallyRetired = true;
            CleanupReservation.Release();
            return true;
        }

        [[nodiscard]] bool TransferCleanupReservation(
            const std::shared_ptr<void>& state,
            RetainedModuleCleanupRegistry::ReapCallback reap) noexcept {
            return CleanupReservation.Retain(state, reap);
        }

        [[nodiscard]] static bool ReapRetained(
            const std::shared_ptr<void>& state) noexcept {
            if (state == nullptr || state.use_count() > 2) return false;
            auto* generation = static_cast<LoadedGeneration*>(state.get());
            return generation->DestroyFinished &&
                   generation->RetirePhysical();
        }

        [[nodiscard]] static bool PreserveUntilProcessExit(
            const std::shared_ptr<void>&) noexcept {
            return false;
        }

        // Every value, metadata owner and reservation returns before this ledger.
        std::shared_ptr<BudgetLedger> BudgetOwner;
        // Covers Library/HostServices/Diagnostics and the generation shell:
        // all charged values retire before this original Host estimate refunds.
        BudgetReservation HostBudget;
        std::shared_ptr<const void> ImmutableSourceLease;
        service::SharedLibrary Library;
        TyeModuleRootV15 Api{};
        const TyeRuntimeMetadataV2* Metadata = nullptr;
        TyeObjectPlanProtocolV1 Plan{};
        TyePlanDeclarationV1 PlanDeclaration{};
        std::shared_ptr<ModulePlanBudgetState> PlanBudget;
        BudgetReservation ProtocolBudget;
        std::shared_ptr<BudgetReservation> MetadataBudget;
        std::vector<TyeModuleProtocolEntryV1> Protocols;
        std::filesystem::path ShadowPath;
        std::optional<service::ModuleShadowCacheLease> CachedImage;
        bool ShadowCreated = false;
        ModuleHandle Module;
        std::uint64_t CodeGeneration = 0;
        FileStamp SourceStamp;
        ResourceHostApiBinding ResourceHost;
        std::shared_ptr<DiagnosticBridge> Diagnostics;
        std::shared_ptr<ModuleLoadHostServices> HostServices;
        RetainedModuleCleanupReservation CleanupReservation;
        BudgetReservation OpaqueBudget;
        std::atomic_bool DestroyStarted{false};
        bool DestroyFinished = false;
        bool ResourceHostSealed = false;
        bool ResourceCleanupComplete = false;
        bool ResourceHostClosed = false;
        bool PhysicallyRetired = false;
        ResourceOwnerCleanupReport LastCleanup;
        std::atomic_size_t ResourceCodePins{0};
    };

    struct LeaseAnchor final {
        LeaseAnchor(
            std::shared_ptr<LoadedGeneration> generation,
            std::shared_ptr<CodeGenerationLifetime> lifetime,
            std::shared_ptr<ModuleManagerLifetimeGate> lifetimeGate,
            bool countsAsExternal = true,
            bool countsAsResource = false)
            : Generation(std::move(generation)),
              Lifetime(std::move(lifetime)),
              LifetimeGate(std::move(lifetimeGate)),
              CountsAsExternal(countsAsExternal),
              CountsAsResource(countsAsResource) {
            if (Lifetime == nullptr || LifetimeGate == nullptr) {
                throw std::bad_alloc();
            }
            if (CountsAsExternal) {
                Lifetime->ExternalLeases.fetch_add(
                    1, std::memory_order_acq_rel);
            }
            if (CountsAsResource) {
                Generation->ResourceCodePins.fetch_add(1, std::memory_order_acq_rel);
            }
        }

        LeaseAnchor(const LeaseAnchor&) = delete;
        LeaseAnchor& operator=(const LeaseAnchor&) = delete;

        ~LeaseAnchor() noexcept {
            std::size_t previous = 0;
            if (CountsAsResource) {
                const auto pins = Generation->ResourceCodePins.fetch_sub(1, std::memory_order_acq_rel);
                if (pins == 0) std::terminate();
            }
            if (CountsAsExternal) {
                previous = Lifetime->ExternalLeases.fetch_sub(
                    1, std::memory_order_acq_rel);
                if (previous == 0) std::terminate();
            }
            auto lifetimeGate = LifetimeGate;
            Generation.reset();
            if ((!CountsAsExternal || previous == 1) &&
                lifetimeGate != nullptr) {
                lifetimeGate->RequestLifecycleWork();
            }
        }

        std::shared_ptr<LoadedGeneration> Generation;
        std::shared_ptr<CodeGenerationLifetime> Lifetime;
        std::shared_ptr<ModuleManagerLifetimeGate> LifetimeGate;
        bool CountsAsExternal = true;
        bool CountsAsResource = false;
    };

    struct PreparedChange final {
        ~PreparedChange() = default;

        [[nodiscard]] bool Rollback(Lifecycle* lifecycle, bool claimAlreadyHeld) noexcept {
            bool inFlight = false;
            if (lifecycle != nullptr) {
                auto lock = LockModuleMutex(lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
                if (claimAlreadyHeld) {
                    if (!RetirementClaimed) return false;
                } else {
                    if (RetirementClaimed) return false;
                    RetirementClaimed = true;
                }
                inFlight = MigrationInProgress || ResourcePreparationInProgress;
            } else {
                inFlight = MigrationInProgress || ResourcePreparationInProgress;
            }
            ScopeExit releaseClaim([&]() noexcept {
                if (lifecycle == nullptr) return;
                auto lock = LockModuleMutex(lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
                RetirementClaimed = false;
            });
            if (inFlight) return false;
            // Actual preparation/migration has returned. Remaining rollback
            // owns the candidate and its resource transaction, not the old
            // module instance. A retained candidate pin must not strand that
            // unrelated original generation behind a bookkeeping reference.
            Previous.reset();
            SourceTemplate.reset();
            if (Resources != nullptr && !Resources->DiscardPreparedCodecs()) return false;
            if (Candidate != nullptr && GenerationLifetime != nullptr &&
                GenerationLifetime->ExternalLeases.load(
                    std::memory_order_acquire) != 0) {
                return false;
            }
            if (Candidate != nullptr &&
                (lifecycle != nullptr
                     ? !lifecycle->SealRollbackCandidate(*this)
                     : Candidate.use_count() != 1)) {
                return false;
            }
            if (Candidate != nullptr) {
                Candidate->DestroyInstance();
                if (!Candidate->SealResourceHostForCleanup()) return false;
            }
            if (Resources != nullptr) {
                const auto rollback = Resources->Rollback();
                if (!rollback.Complete()) return false;
            }
            Resources.reset();
            if (Candidate != nullptr && !Candidate->RetirePhysical()) {
                return false;
            }
            Candidate.reset();
            return true;
        }

        [[nodiscard]] static bool ReapRetainedRollback(
            const std::shared_ptr<void>& state) noexcept {
            if (state == nullptr) return false;
            auto* prepared = static_cast<PreparedChange*>(state.get());
            if (prepared->Candidate != nullptr &&
                prepared->Candidate.use_count() > 1) {
                return false;
            }
            if (prepared->Candidate != nullptr &&
                !prepared->Candidate->DestroyFinished) {
                return false;
            }
            return prepared->Rollback(nullptr, false);
        }

        [[nodiscard]] static bool RetainBlockedRollback(
            std::shared_ptr<PreparedChange>& prepared) noexcept {
            if (prepared == nullptr || prepared->Candidate == nullptr) {
                return false;
            }
            prepared->Previous.reset();
            auto state = std::static_pointer_cast<void>(prepared);
            if (!prepared->Candidate->TransferCleanupReservation(
                    state, &ReapRetainedRollback)) {
                return false;
            }
            prepared.reset();
            return true;
        }

        [[nodiscard]] static bool ReapRetainedCommitted(
            const std::shared_ptr<void>& state) noexcept {
            if (state == nullptr) return false;
            auto* prepared = static_cast<PreparedChange*>(state.get());
            if (prepared->Previous != nullptr &&
                !prepared->Previous->DestroyFinished) {
                return false;
            }
            if (prepared->Previous != nullptr &&
                prepared->Previous.use_count() > 1) {
                return false;
            }
            if (prepared->Previous != nullptr &&
                !prepared->Previous->RetirePhysical()) {
                return false;
            }
            prepared->Previous.reset();
            if (prepared->Status != nullptr) {
                prepared->Status->store(
                    ModuleChangeState::Retired,
                    std::memory_order_release);
            }
            return true;
        }

        [[nodiscard]] static bool RetainBlockedCommitted(
            std::shared_ptr<PreparedChange>& prepared) noexcept {
            if (prepared == nullptr || prepared->Previous == nullptr) {
                return false;
            }
            prepared->Candidate.reset();
            prepared->Resources.reset();
            prepared->RetiredCapabilities.reset();
            auto state = std::static_pointer_cast<void>(prepared);
            if (!prepared->Previous->TransferCleanupReservation(
                    state, &ReapRetainedCommitted)) {
                return false;
            }
            prepared.reset();
            return true;
        }

        ModuleHandle Module;
        std::uint64_t RetirementToken = 0;
        ModuleGenerationOwner PreviousOwner;
        ModuleGenerationOwner CandidateOwner;
        std::uint64_t RequestGeneration = 0;
        std::uint64_t SourceChangeRevisionAtPrepare = 0;
        std::shared_ptr<LoadedGeneration> Previous;
        std::shared_ptr<LoadedGeneration> Candidate;
        std::shared_ptr<ResourceReloadHostTransaction> Resources;
        std::shared_ptr<ModuleDescriptorSnapshot> Descriptor;
        std::shared_ptr<const service::ModuleSourcePreparation> SourceTemplate;
        // Prepared before publication; commit moves this copy, never the
        // immutable resident snapshot shared by candidates/definition leases.
        ModuleDescriptorSnapshot PublicationDescriptor;
        std::shared_ptr<const CapabilityRegistrySnapshot> Capabilities;
        std::shared_ptr<const CapabilityRegistrySnapshot> RetiredCapabilities;
        std::shared_ptr<CodeGenerationLifetime> GenerationLifetime;
        std::shared_ptr<std::atomic<ModuleChangeState>> Status;
        bool Preflighted = false;
        bool PreflightStarted = false;
        bool MigrationInProgress = false;
        bool ResourcePreparationInProgress = false;
        bool CodecRetirementDrained = false;
        bool MigrationComplete = false;
        bool MigrationRollbackDeferred = false;
        std::size_t MigratedStateBytes = 0;
        bool RetirementClaimed = false;
        bool RetirementBusyReported = false;
        bool RetirementInvariantReported = false;
        bool ResourcesReleased = false;
        bool PhysicalRetirementBlockedReported = false;
    };

    [[nodiscard]] static bool RetainBlockedGeneration(
        std::shared_ptr<LoadedGeneration>& generation) noexcept {
        if (generation == nullptr || !generation->DestroyFinished) {
            return false;
        }
        auto state = std::static_pointer_cast<void>(generation);
        if (!generation->TransferCleanupReservation(
                state, &LoadedGeneration::ReapRetained)) {
            return false;
        }
        generation.reset();
        return true;
    }

    [[nodiscard]] static bool PreserveUndestroyedGeneration(
        std::shared_ptr<LoadedGeneration>& generation) noexcept {
        if (generation == nullptr || generation->DestroyFinished) {
            return false;
        }
        generation->CleanupReservation.SetPhase(ModuleCleanupPhase::Quarantined);
        auto state = std::static_pointer_cast<void>(generation);
        if (!generation->TransferCleanupReservation(
                state, &LoadedGeneration::PreserveUntilProcessExit)) {
            return false;
        }
        generation.reset();
        return true;
    }

    struct ResidentGeneration final {
        std::shared_ptr<LoadedGeneration> Generation;
        std::shared_ptr<CodeGenerationLifetime> Lifetime;
        std::shared_ptr<const ModuleDescriptorSnapshot> Descriptor;
        std::shared_ptr<const service::ModuleSourcePreparation> SourceTemplate;
        std::shared_ptr<const CapabilityRegistrySnapshot> Capabilities;
        ModuleGenerationPolicy Policy =
            ModuleGenerationPolicy::MultiGeneration;
        ModuleGenerationResidenceState State =
            ModuleGenerationResidenceState::Candidate;
    };

    using ResidentMap =
        std::unordered_map<std::uint64_t, ResidentGeneration>;

    struct LifecycleRecord {
        ModuleLoadRequest Registration;
        std::optional<ModuleManifest> Manifest;
        std::shared_ptr<LoadedGeneration> Current;
        ResidentMap Residents;
        FileStamp LoadedStamp;
        FileStamp ObservedStamp;
        std::size_t StableObservations = 2;
        bool ReloadRequested = false;
        std::chrono::steady_clock::time_point LastSourceAudit = std::chrono::steady_clock::now();
        std::uint64_t SourceObservation = 0;
        std::uint64_t SourceChangeRevision = 0;
        std::uint64_t NextChangeGeneration = 1;
        std::uint64_t NextCodeGeneration = 2;
        std::shared_ptr<PreparedChange> Pending;
    };

    using RecordMap = std::unordered_map<
        ModuleHandle,
        LifecycleRecord,
        HandleHash<ModuleHandle>>;

    struct PreparedUnload final {
        std::uint64_t RetirementToken = 0;
        ModuleGenerationOwner Owner;
        std::uint64_t PreflightGeneration = 0;
        std::uint64_t BaseCapabilityRevision = 0;
        std::shared_ptr<const CapabilityRegistrySnapshot> Capabilities;
        std::shared_ptr<const CapabilityRegistrySnapshot> RetiredCapabilities;
        std::shared_ptr<std::atomic<ModuleUnloadState>> Status;
        RecordMap::node_type RetiredRecord;
        std::optional<Module> RetiredModule;
        bool PreflightStarted = false;
        bool RetirementClaimed = false;
        bool ResourcesReleased = false;
        bool PhysicalRetirementBlockedReported = false;

        [[nodiscard]] static bool ReapRetained(
            const std::shared_ptr<void>& state) noexcept {
            if (state == nullptr) return false;
            auto* prepared = static_cast<PreparedUnload*>(state.get());
            if (prepared->RetiredRecord.empty()) return true;
            auto& record = prepared->RetiredRecord.mapped();
            if (record.Current != nullptr &&
                !record.Current->DestroyFinished) {
                return false;
            }
            if (record.Current != nullptr && record.Current.use_count() > 1) {
                return false;
            }
            if (record.Current != nullptr &&
                !record.Current->RetirePhysical()) {
                return false;
            }
            record.Current.reset();
            prepared->RetiredCapabilities.reset();
            prepared->RetiredRecord = {};
            prepared->RetiredModule.reset();
            if (prepared->Status != nullptr) {
                prepared->Status->store(
                    ModuleUnloadState::Retired,
                    std::memory_order_release);
            }
            return true;
        }

        [[nodiscard]] static bool RetainBlocked(
            std::shared_ptr<PreparedUnload>& prepared) noexcept {
            if (prepared == nullptr || prepared->RetiredRecord.empty()) {
                return false;
            }
            auto& record = prepared->RetiredRecord.mapped();
            record.Residents.clear();
            if (record.Current == nullptr) return false;
            auto state = std::static_pointer_cast<void>(prepared);
            if (!record.Current->TransferCleanupReservation(
                    state, &ReapRetained)) {
                return false;
            }
            prepared.reset();
            return true;
        }
    };

    Lifecycle(
        ModuleManager& manager,
        EventLog& eventLog,
        BudgetLedger* budget)
        : Manager(manager), Events(eventLog), Budget(budget) {}

    [[nodiscard]] std::uint64_t AllocateRetirementToken() noexcept {
        return TakeLifecycleIdentity(NextRetirementToken);
    }

    [[nodiscard]] LifecycleRecord* GetRecord(ModuleHandle handle) noexcept {
        const auto iterator = Records.find(handle);
        return iterator == Records.end() ? nullptr : &iterator->second;
    }

    [[nodiscard]] const LifecycleRecord* GetRecord(
        ModuleHandle handle) const noexcept {
        const auto iterator = Records.find(handle);
        return iterator == Records.end() ? nullptr : &iterator->second;
    }

    [[nodiscard]] bool HasCommittedRetirement(
        ModuleHandle handle) const noexcept {
        const auto reload = std::find_if(
            ReloadCandidates.begin(),
            ReloadCandidates.end(),
            [handle](const auto& entry) {
                const auto& prepared = entry.second;
                if (prepared == nullptr || prepared->Module != handle ||
                    prepared->Status == nullptr) {
                    return false;
                }
                const auto state = prepared->Status->load(
                    std::memory_order_acquire);
                return prepared->RetirementClaimed ||
                       state == ModuleChangeState::Committed ||
                       state == ModuleChangeState::Retired;
            });
        if (reload != ReloadCandidates.end()) return true;
        return std::any_of(
            UnloadCandidates.begin(),
            UnloadCandidates.end(),
            [handle](const auto& entry) {
                const auto& prepared = entry.second;
                if (prepared == nullptr ||
                    prepared->Owner.Module != handle ||
                    prepared->Status == nullptr) {
                    return false;
                }
                const auto state = prepared->Status->load(
                    std::memory_order_acquire);
                return prepared->RetirementClaimed ||
                       state == ModuleUnloadState::Committed ||
                       state == ModuleUnloadState::Retired;
            });
    }

    Result<std::shared_ptr<LoadedGeneration>> LoadCandidate(
        LifecycleRecord& record,
        ModuleHandle module,
        std::uint64_t codeGeneration,
        ResourceReloadHostTransaction* reload = nullptr,
        std::shared_ptr<LoadedGeneration>* rejectedGeneration = nullptr,
        std::shared_ptr<const service::ModuleSourcePreparation>* sourceTemplate = nullptr) {
        auto beforeResult = ReadFileStamp(record.Registration.SourceLibrary);
        if (!beforeResult) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(beforeResult.GetError());
        }
        const auto before = beforeResult.Value();

        constexpr std::uint64_t HostMetadataEstimate =
            sizeof(LoadedGeneration) + sizeof(ModuleLoadHostServices) + sizeof(DiagnosticBridge);
        if (before.Size > std::numeric_limits<std::uint64_t>::max() - HostMetadataEstimate) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "budget.measurement_unavailable", "Module size exceeds the representable Host estimate.");
        }

        BudgetReservation hostBudget;
        BudgetReservation opaqueBudget;
        if (Budget == nullptr) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.protocol_budget_required",
                "Module protocol admission requires the Host shared budget before loading module code.");
        }
        if (Budget != nullptr) {
            std::error_code sizeError;
            const auto fileBytes = std::filesystem::file_size(
                record.Registration.SourceLibrary, sizeError);
            if (sizeError ||
                fileBytes > std::numeric_limits<std::uint64_t>::max() -
                                HostMetadataEstimate) {
                return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                    "budget.measurement_unavailable",
                    "The module generation file size could not be represented for budget admission.");
            }
            const BudgetScopeOwner owner{
                MakeTypeId("tye.module.generation"),
                (static_cast<std::uint64_t>(module.Generation) << 32u) |
                    module.Index,
                codeGeneration,
            };
            auto host = Budget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Module,
                BudgetAdmissionCategory::Ordinary,
                BudgetValueKind::Estimated,
                static_cast<std::uint64_t>(fileBytes) +
                    HostMetadataEstimate,
                1,
                owner,
            });
            if (!host) {
                return Result<std::shared_ptr<LoadedGeneration>>::Failure(host.GetError());
            }
            hostBudget = std::move(host).Value();
            auto opaque = Budget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Module,
                BudgetAdmissionCategory::Ordinary,
                BudgetValueKind::ExternalUnknown,
                Budget->Config().OpaqueModuleAdmissionCharge,
                0,
                owner,
            });
            if (!opaque) {
                return Result<std::shared_ptr<LoadedGeneration>>::Failure(opaque.GetError());
            }
            opaqueBudget = std::move(opaque).Value();
            auto committedHost = hostBudget.Commit();
            if (!committedHost) {
                return Result<std::shared_ptr<LoadedGeneration>>::Failure(committedHost.GetError());
            }
            auto committedOpaque = opaqueBudget.Commit();
            if (!committedOpaque) {
                return Result<std::shared_ptr<LoadedGeneration>>::Failure(committedOpaque.GetError());
            }
        }

        auto cleanupReservation =
            RetainedModuleCleanupReservation::Reserve();
        if (!cleanupReservation) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.retained_cleanup_capacity_exhausted",
                "The bounded Host module cleanup ledger has no free generation slot.");
        }

        std::shared_ptr<LoadedGeneration> generation;
        try {
            if (ShouldFailCandidateRegistration("load_wrapper")) {
                throw std::bad_alloc{};
            }
            BudgetReservation implementationBudget;
            if (Manager._implementationOwners) {
                const auto bytes = Manager._implementationOwners->StorageBytes;
                if (bytes > std::numeric_limits<std::uint64_t>::max() - 128)
                    return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                        "budget.measurement_unavailable", "Module implementation owner storage overflowed.");
                auto reserved = Budget->Reserve(BudgetReservationRequest{
                    BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary,
                    BudgetValueKind::Estimated, static_cast<std::uint64_t>(bytes) + 128, 1,
                    BudgetScopeOwner{MakeTypeId("tye.module.implementation_owner"),
                        (static_cast<std::uint64_t>(module.Generation) << 32u) | module.Index, codeGeneration}});
                if (!reserved) return Result<std::shared_ptr<LoadedGeneration>>::Failure(reserved.GetError());
                implementationBudget = std::move(reserved).Value();
                auto committed = implementationBudget.Commit();
                if (!committed) return Result<std::shared_ptr<LoadedGeneration>>::Failure(committed.GetError());
            }
            auto storage = std::make_shared<LoadedGeneration>(
                module,
                codeGeneration,
                before,
                std::move(cleanupReservation),
                std::move(hostBudget),
                std::move(opaqueBudget));
            storage->BudgetOwner = Manager._sourceBudgetOwner;
            if (Manager._implementationOwners) {
                if (ShouldFailCandidateRegistration("implementation_owner")) throw std::bad_alloc{};
                // The resident outer owner destroys storage and its original
                // control block before releasing this implementation image.
                auto owner = Manager._implementationOwners->Create(storage,
                    Manager._implementationCode, std::move(implementationBudget));
                if (!owner) throw std::bad_alloc{};
                generation = std::shared_ptr<LoadedGeneration>(std::move(owner), storage.get());
            } else {
                generation = std::move(storage);
            }
        } catch (...) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.generation_wrapper_allocation_failed",
                "ModuleManager could not allocate the provisional generation wrapper before creating its shadow copy.");
        }
        const auto cleanupRejectedGeneration = [&]() noexcept {
            generation->DestroyInstance();
            bool retired = false;
            if (reload != nullptr) {
                const auto rollback = reload->Rollback();
                retired = rollback.Complete() && generation->RetirePhysical();
            } else {
                retired = generation->RetirePhysical();
            }
            if (retired) {
                generation.reset();
            } else if (rejectedGeneration != nullptr) {
                *rejectedGeneration = std::move(generation);
            } else {
                static_cast<void>(RetainBlockedGeneration(generation));
            }
        };
        ScopeExit generationRollback(cleanupRejectedGeneration);

        generation->ImmutableSourceLease = record.Registration.ImmutableSourceLease;
        if (!generation->ImmutableSourceLease) {
        std::error_code fileError;
        std::filesystem::create_directories(
            record.Registration.ShadowDirectory, fileError);
        if (fileError) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.shadow_directory_failed",
                "The module reload shadow directory could not be created.");
        }

        const auto extension = record.Registration.SourceLibrary.extension();
        const auto timeNonce = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        bool shadowCopied = false;
        {
        ModuleStartupTiming timing("copy", record.Registration.Name.c_str());
        if (reload == nullptr && codeGeneration == 1) {
            generation->CachedImage = service::ModuleShadowCacheLease::TryAcquire(
                record.Registration.SourceLibrary, record.Registration.ShadowDirectory, record.Registration.Name);
        }
        for (std::size_t attempt = 0; attempt < 16; ++attempt) {
            const auto serial = ++GlobalShadowSerial;
            const auto shadowName =
                SanitizeFileName(record.Registration.Name) + ".g" +
                std::to_string(codeGeneration) + "." +
                std::to_string(timeNonce) + "." +
                std::to_string(serial) + extension.string();
            // Prepare the owning path before either filesystem operation.
            generation->ShadowPath = record.Registration.ShadowDirectory / shadowName;
            fileError.clear();
            if (generation->CachedImage) {
                std::filesystem::create_hard_link(generation->CachedImage->Path(), generation->ShadowPath, fileError);
                if (!fileError) { generation->ShadowCreated = shadowCopied = true; break; }
                if (fileError == std::errc::file_exists) continue;
                generation->CachedImage.reset();
                fileError.clear();
            }
            if (service::CopyModuleShadowFile(
                    record.Registration.SourceLibrary,
                    generation->ShadowPath,
                    generation->ShadowCreated,
                    fileError)) {
                shadowCopied = true;
                break;
            }
            if (fileError != std::errc::file_exists) {
                break;
            }
        }
        }
        if (fileError || !shadowCopied) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.shadow_copy_failed",
                "The reload source library could not be copied to a unique shadow path.");
        }
        }
        auto afterResult = ReadFileStamp(record.Registration.SourceLibrary);
        if (!afterResult || afterResult.Value() != before) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.source_changed_during_copy",
                "The source library changed while it was being copied; reload was deferred.");
        }

        if (!Resources) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.runtime_services_unbound",
                "ModuleManager must bind ResourceManager before loading runtime code.");
        }
        Result<ResourceHostApiBinding> resourceHost =
            reload == nullptr
                ? Resources.Create(
                      Resources.ContextLifetime.get(),
                      {module, codeGeneration})
                : Result<ResourceHostApiBinding>::Success(reload->HostApi());
        if (!resourceHost) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(resourceHost.GetError());
        }
        generation->InstallResourceHost(resourceHost.Value());
        std::shared_ptr<DiagnosticBridge> diagnosticBridge;
        std::shared_ptr<ModuleLoadHostServices> hostServices;
        try {
            if (ShouldFailCandidateRegistration("load_services")) {
                throw std::bad_alloc{};
            }
            diagnosticBridge = std::make_shared<DiagnosticBridge>(
                Events,
                ModuleGenerationOwner{module, codeGeneration},
                WorldHandle{},
                MakeTypeId(record.Registration.Name),
                DiagnosticPhase::Load);
            hostServices = std::make_shared<ModuleLoadHostServices>();
        } catch (...) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.generation_services_allocation_failed",
                "ModuleManager could not allocate the provisional generation Host services.");
        }
        hostServices->Resources.Source = resourceHost.Value().Api;
        hostServices->Host.StructSize = sizeof(hostServices->Host);
        hostServices->Host.AbiVersion = TYE_MODULE_ABI_VERSION;
        hostServices->Host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        hostServices->Host.Owner.Module = {module.Index, module.Generation};
        hostServices->Host.Owner.CodeGeneration = codeGeneration;
        hostServices->Host.Resources = hostServices->Resources.Api();
        SetUnsupportedLoadTables(hostServices->Host, hostServices.get());
        hostServices->Host.Extensions = MakeCAbiHostExtensionQuery(
            TYE_ABI_HOST_SCOPE_MODULE_LOAD, hostServices.get(), false);
        hostServices->Codecs.TrustedResources = resourceHost.Value().Api;
        hostServices->Codecs.Owner = Manager.ResourceCodeOwner({module, codeGeneration});
        hostServices->Codecs.ModuleId = record.Manifest ? record.Manifest->Id : std::string{};
        hostServices->Codecs.Fallback = hostServices->Host.Extensions;
        hostServices->Host.Diagnostics = MakeCAbiDiagnosticHostApi(
            diagnosticBridge.get());
        generation->Diagnostics = diagnosticBridge;
        generation->HostServices = hostServices;
        if (const auto hook = ServicesLifetimeHookForTesting.load(std::memory_order_acquire))
            hook({module, codeGeneration}, generation->HostBudget.Id(),
                std::weak_ptr<const void>(hostServices));

        hostServices->Protocol = {{sizeof(TyeModuleLoadServicesV1), 1,
            TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH,
            TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION,
            hostServices.get()}, &hostServices->Host};
        const TyeModuleBootstrapV1 host{
            {sizeof(TyeModuleBootstrapV1), 1, TYE_MODULE_BOOTSTRAP_ID,
             TYE_MODULE_BOOTSTRAP_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
             TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, hostServices.get()},
            TYE_MODULE_ROOT_VERSION, sizeof(TyeModuleRootV15), TYE_MODULE_ROOT_HASH,
            &ModuleLoadHostServices::QueryProtocol};
        TyeModuleRootV15 api{};
        TyeAbiModuleError moduleError{};

        auto libraryResult = [&] {
            ModuleStartupTiming timing("open", record.Registration.Name.c_str());
            if (generation->ImmutableSourceLease)
                return service::SharedLibrary::Open(record.Registration.SourceLibrary);
            return service::SharedLibrary::Open(generation->CachedImage ? generation->CachedImage->Path() : generation->ShadowPath);
        }();
        if (!libraryResult) {
            const auto error = libraryResult.GetError();
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(error);
        }
        generation->Library = std::move(libraryResult).Value();

        auto symbolResult = generation->Library.FindSymbol(
            TYE_MODULE_BOOTSTRAP_ENTRY);
        if (!symbolResult) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.module_abi_mismatch",
                "The shared library does not export the stable module bootstrap entry point.");
        }

        TyeModuleBootstrapFunctionV1 loadFunction = nullptr;
        void* symbol = symbolResult.Value();
        static_assert(sizeof(loadFunction) == sizeof(symbol));
        std::memcpy(&loadFunction, &symbol, sizeof(loadFunction));
        if (loadFunction == nullptr) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                "module.invalid_entry_point",
                "The reload entry point resolved to a null function.");
        }

        const auto loaded = [&]() {
            const auto identity = AllocateHostInvocationIdentity();
            HostCallbackContext<ModuleLoadHostServices> servicesCallback(*hostServices, identity);
            HostCallbackContext<ResourceCodecRegistrationInvocation> codecCallback(hostServices->Codecs, identity);
            hostServices->Host.Extensions = MakeResourceCodecRegistrationQuery(hostServices->Codecs);
            auto callbackHost = host;
            callbackHost.Header.Context = servicesCallback.Context();
            return loadFunction(&callbackHost, &api, sizeof(api), &moduleError);
        }();
        if (loaded == 0) {
            auto code = ReadFixedText(
                moduleError.Code, abi::ModuleErrorCodeCapacity);
            auto message = ReadFixedText(
                moduleError.Message, abi::ModuleErrorMessageCapacity);
            if (code == "runtime_module.host_abi_mismatch") {
                code = "module.module_abi_mismatch";
            }
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                code.empty() ? "module.module_rejected" : std::move(code),
                message.empty()
                    ? "The shared library rejected the host ABI."
                    : std::move(message));
        }

        auto rejectApi = [&](std::string_view code, std::string_view message) {
            return Result<std::shared_ptr<LoadedGeneration>>::Failure(
                std::move(code), std::move(message));
        };

        if (!TyeValidateModuleRootV15(&api)) {
            return rejectApi(
                "module.module_abi_mismatch",
                "The shared library returned an incompatible module ABI.");
        }
        // Only a successful, compatible root transfers ownership. Every later
        // rejection is unwound once by the original generation rollback.
        generation->Api = api;
        const auto admittedRecords = Budget->Config().ModuleProtocolRecords;
        if (!api.ProtocolCount || api.ProtocolCount > admittedRecords || !api.Protocols)
            return rejectApi("module.protocol_directory_capacity",
                "The module protocol directory exceeds the Host record admission.");
        auto reserved = Budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known,
            static_cast<std::uint64_t>(api.ProtocolCount) * sizeof(TyeModuleProtocolEntryV1), 0,
            {MakeTypeId("tye.module.protocols"),
             (static_cast<std::uint64_t>(module.Generation) << 32u) | module.Index,
             codeGeneration}});
        if (!reserved) return rejectApi(reserved.GetError().Code(), reserved.GetError().Message());
        generation->ProtocolBudget = std::move(reserved).Value();
        const bool hasLocationRequirements = std::any_of(api.Protocols, api.Protocols + api.ProtocolCount,
            [](const auto& entry) { return entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID; });
        TyeModuleProtocolSelectionV1 selected{};
        std::vector<TyeModuleProtocolEntryV1> ordinaryProtocols;
        auto ordinaryRoot = api;
        if (hasLocationRequirements) {
            try {
                if (ShouldFailCandidateRegistration("load_location_protocol_filter"))
                    throw std::bad_alloc{};
                ordinaryProtocols.reserve(api.ProtocolCount);
                for (std::uint32_t index = 0; index < api.ProtocolCount; ++index)
                    if (api.Protocols[index].InterfaceId != TYE_LOCATION_REQUIREMENTS_ID)
                        ordinaryProtocols.push_back(api.Protocols[index]);
            } catch (...) {
                return rejectApi("module.protocol_copy_allocation_failed",
                    "ModuleManager could not copy the location protocol directory.");
            }
            ordinaryRoot.Protocols = ordinaryProtocols.data();
            ordinaryRoot.ProtocolCount = static_cast<std::uint32_t>(ordinaryProtocols.size());
        }
        if (!TyeSelectModuleProtocolsV1(&ordinaryRoot, admittedRecords, &selected))
            return rejectApi("module.protocol_directory_invalid",
                "The module directory has an unsupported required protocol or invalid shape.");
        if (hasLocationRequirements) {
            if (!record.Manifest || !sourceTemplate || !Manager._sourceBudgetOwner ||
                Manager._sourceBudgetOwner.get() != Budget)
                return rejectApi("module.source_budget_owner_missing",
                    "Location Source admission requires the original shared Host ledger and Manifest.");
            auto proof = service::ModuleSourcePreparation::Create(api, *record.Manifest,
                {module, codeGeneration}, Manager._sourceBudgetOwner,
                std::static_pointer_cast<const void>(generation), Manager._hostInterfaces);
            if (!proof) return rejectApi(proof.GetError().Code(), proof.GetError().Message());
            try {
                if (ShouldFailCandidateRegistration("load_location_protocol_copy"))
                    throw std::bad_alloc{};
                generation->Protocols.assign(api.Protocols, api.Protocols + api.ProtocolCount);
            } catch (...) {
                return rejectApi("module.protocol_copy_allocation_failed",
                    "ModuleManager could not retain the location protocol directory.");
            }
            generation->Metadata = selected.Metadata->Descriptor;
            generation->PlanBudget = proof.Value()->Budget();
            if (selected.Plan) {
                generation->Plan = *selected.Plan;
                generation->PlanDeclaration = *selected.Plan->Declaration;
                generation->Plan.Declaration = &generation->PlanDeclaration;
            }
            auto committedProtocols = generation->ProtocolBudget.Commit();
            if (!committedProtocols)
                return rejectApi(committedProtocols.GetError().Code(), committedProtocols.GetError().Message());
            *sourceTemplate = std::move(proof).Value();
            diagnosticBridge->SetPhase(DiagnosticPhase::Runtime);
            generationRollback.Release();
            return Result<std::shared_ptr<LoadedGeneration>>::Success(std::move(generation));
        }
        try {
            generation->Protocols.assign(api.Protocols, api.Protocols + api.ProtocolCount);
        } catch (...) {
            return rejectApi("module.protocol_copy_allocation_failed",
                "ModuleManager could not retain the module protocol directory.");
        }
        generation->Metadata = selected.Metadata->Descriptor;
        auto measured = service::MeasureRuntimeModuleMetadata(*generation->Metadata,
            Budget->Config().ModuleMetadataBytes, Budget->Config().ModuleMetadataRecords);
        if (!measured) return rejectApi(measured.GetError().Code(), measured.GetError().Message());
        // The directory reservation above covers the generation's original
        // copied table. These are separate normalized descriptor tuple copies,
        // plus the generation's Plan accounting owner and the exact requested
        // canonical index bytes. The general conversion estimate excludes this
        // index; it is not charged again at allocation. Leases share resident data.
        std::size_t identityScratchBytes = 0;
        if (!TyeModuleDeclarationScratchBytesV2(generation->Metadata, api.ProtocolCount, &identityScratchBytes))
            return rejectApi("module.metadata_capacity", "Canonical declaration index size overflows.");
        const std::uint64_t descriptorExtras = std::uint64_t(api.ProtocolCount) *
            sizeof(TyeModuleProtocolEntryV1) * 2 + sizeof(ModulePlanBudgetState) + identityScratchBytes;
        if (descriptorExtras > Budget->Config().ModuleMetadataBytes ||
            measured.Value() > Budget->Config().ModuleMetadataBytes - descriptorExtras)
            return rejectApi("module.metadata_capacity", "Host metadata copy estimate exceeds configured capacity.");
        auto metadataBudget = Budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
            measured.Value() + descriptorExtras, 2,
            {MakeTypeId("tye.module.metadata"),
             (static_cast<std::uint64_t>(module.Generation) << 32u) | module.Index,
             codeGeneration}});
        if (!metadataBudget)
            return rejectApi(metadataBudget.GetError().Code(), metadataBudget.GetError().Message());
        auto committedMetadata = metadataBudget.Value().Commit();
        if (!committedMetadata)
            return rejectApi(committedMetadata.GetError().Code(), committedMetadata.GetError().Message());
        generation->MetadataBudget = std::make_shared<BudgetReservation>(std::move(metadataBudget).Value());
        if (selected.Plan) {
            generation->PlanBudget = std::make_shared<ModulePlanBudgetState>();
            generation->PlanBudget->Ledger = Budget;
            generation->PlanBudget->Policy = Budget->Config();
            generation->PlanBudget->Owner = {MakeTypeId("tye.module.plan"),
                (static_cast<std::uint64_t>(module.Generation) << 32u) | module.Index, codeGeneration};
            if (!generation->PlanBudget->Supports(*selected.Plan->Declaration))
                return rejectApi("module.plan_minimum_unsupported", "Host Plan capacity is below the declared minimum.");
            generation->Plan = *selected.Plan;
            generation->PlanDeclaration = *selected.Plan->Declaration;
            generation->Plan.Declaration = &generation->PlanDeclaration;
        }
        auto committedProtocols = generation->ProtocolBudget.Commit();
        if (!committedProtocols)
            return rejectApi(committedProtocols.GetError().Code(), committedProtocols.GetError().Message());

        diagnosticBridge->SetPhase(DiagnosticPhase::Runtime);
        generationRollback.Release();
        return Result<std::shared_ptr<LoadedGeneration>>::Success(
            std::move(generation));
    }

    bool SealRollbackCandidate(PreparedChange& prepared) noexcept {
        // Count the references actually owned by this transaction/registry.
        // Eligibility and removal share the lookup lock with exact capability
        // acquisition; a new credential cannot slip past the last-pin check.
        std::lock_guard lock(Mutex);
        long ownedReferences = 1; // PreparedChange::Candidate.
        if (auto* record = GetRecord(prepared.Module); record != nullptr) {
            const auto resident = record->Residents.find(
                prepared.CandidateOwner.CodeGeneration);
            if (resident != record->Residents.end()) {
                if (resident->second.Generation != prepared.Candidate ||
                    resident->second.State != ModuleGenerationResidenceState::Candidate) {
                    return false;
                }
                ++ownedReferences;
                if (prepared.Candidate.use_count() != ownedReferences) return false;
                record->Residents.erase(resident);
                return true;
            }
        }
        return prepared.Candidate.use_count() == ownedReferences;
    }

    bool TryAcquirePreparedAdmission(bool& preflightStarted) noexcept {
        bool expected = true;
        if (!Manager._leaseGateOpen.compare_exchange_strong(
                expected, false, std::memory_order_acq_rel)) return false;
        preflightStarted = true;
        return true;
    }

    void ReleasePreparedAdmission(
        bool& preflightStarted, ModuleGenerationOwner owner) noexcept {
        // The original transaction records acquisition and consumes it once;
        // failed contenders and completed candidates cannot release a successor.
        if (!std::exchange(preflightStarted, false)) return;
        if (auto* module = Manager.Get(owner.Module);
            module != nullptr && module->CodeGeneration == owner.CodeGeneration &&
            module->State == ModuleState::Draining) {
            module->State = ModuleState::Active;
        }
        Manager._leaseGateOpen.store(true, std::memory_order_release);
    }

    void ReleasePreparedAdmission(PreparedChange& prepared) noexcept {
        // Cancellation is logical; Capture/Restore still owns the consistent
        // instance cut until that original invocation has physically returned.
        if (prepared.MigrationInProgress) return;
        ReleasePreparedAdmission(prepared.PreflightStarted, prepared.PreviousOwner);
    }

    void ReleasePreparedAdmission(PreparedUnload& prepared) noexcept {
        ReleasePreparedAdmission(prepared.PreflightStarted, prepared.Owner);
    }

    bool DetachPrepared(
        std::shared_ptr<PreparedChange> prepared,
        ModuleChangeState terminal) noexcept {
        if (prepared == nullptr || prepared->Status == nullptr) {
            return false;
        }
        ModuleChangeState expected = ModuleChangeState::Prepared;
        if (!prepared->Status->compare_exchange_strong(
                expected, terminal, std::memory_order_acq_rel)) {
            return false;
        }
        if (auto* record = GetRecord(prepared->Module); record != nullptr) {
            if (record->Pending == prepared) {
                record->Pending.reset();
            }
        }
        ReleasePreparedAdmission(*prepared);
        return true;
    }

    void FinalizeRolledBack(
        const std::shared_ptr<PreparedChange>& prepared) noexcept {
        if (prepared == nullptr) return;
        std::lock_guard lock(Mutex);
        if (auto* record = GetRecord(prepared->Module); record != nullptr) {
            record->Residents.erase(
                prepared->CandidateOwner.CodeGeneration);
        }
        const auto found = ReloadCandidates.find(prepared->RetirementToken);
        if (found != ReloadCandidates.end() && found->second == prepared) {
            ReloadCandidates.erase(found);
        }
    }

    void CancelPreparedUnload(
        const std::shared_ptr<PreparedUnload>& prepared) noexcept {
        if (prepared == nullptr || prepared->Status == nullptr) return;
        ModuleUnloadState expected = ModuleUnloadState::Prepared;
        if (!prepared->Status->compare_exchange_strong(
                expected,
                ModuleUnloadState::Cancelled,
                std::memory_order_acq_rel)) {
            return;
        }
        ReleasePreparedAdmission(*prepared);
        if (prepared->RetirementToken != 0) {
            UnloadCandidates.erase(prepared->RetirementToken);
        }
    }

    bool RetireCommittedReload(
        const std::shared_ptr<PreparedChange>& prepared) noexcept {
        if (prepared == nullptr || prepared->Status == nullptr ||
            prepared->Status->load(std::memory_order_acquire) !=
                ModuleChangeState::Committed) {
            return false;
        }
        NotifyRetirementClaimedForTest(
            module_manager_test::RetirementKind::Reload);
        if (prepared->Previous != nullptr) {
            prepared->Previous->DestroyInstance();
            prepared->ResourcesReleased = true;
        }
        if (prepared->Previous != nullptr &&
            !prepared->Previous->RetirePhysical()) {
            return false;
        }
        prepared->Previous.reset();
        prepared->RetiredCapabilities.reset();
        prepared->Resources.reset();
        prepared->Status->store(
            ModuleChangeState::Retired, std::memory_order_release);
        return true;
    }

    bool RetireCommittedUnload(
        const std::shared_ptr<PreparedUnload>& prepared) noexcept {
        if (prepared == nullptr || prepared->Status == nullptr ||
            prepared->Status->load(std::memory_order_acquire) !=
                ModuleUnloadState::Committed ||
            prepared->RetiredRecord.empty()) {
            return false;
        }
        NotifyRetirementClaimedForTest(
            module_manager_test::RetirementKind::Unload);
        const auto owner = prepared->Owner;
        auto& record = prepared->RetiredRecord.mapped();
        for (auto& [generation, resident] : record.Residents) {
            static_cast<void>(generation);
            resident.SourceTemplate.reset();
        }
        // Current and its resident entry are the two registry references.
        // Definition/exact-capability/installed code holders may keep another
        // strong reference without contributing to ExternalLeases. They still
        // protect the instance and image until their original consumer returns.
        if (record.Current != nullptr && record.Current.use_count() > 2) {
            return false;
        }
        if (record.Current != nullptr) {
            record.Current->DestroyInstance();
            prepared->ResourcesReleased = true;
        }
        if (record.Current != nullptr && !record.Current->RetirePhysical()) {
            return false;
        }
        prepared->RetiredCapabilities.reset();
        prepared->RetiredRecord = {};
        prepared->RetiredModule.reset();
        prepared->Status->store(
            ModuleUnloadState::Retired, std::memory_order_release);
        Events.EmitKernel([&] {
            return Event::Create(
                Severity::Info,
                DiagnosticPhase::Retire,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.module.lifecycle"), owner),
                "module.module_unloaded",
                "A retired module generation was released outside EpochBoundary.",
                {HostVerifiedDiagnosticSubject(
                    abi::MakeModuleSubject(owner))});
        });
        return true;
    }

    Result<std::shared_ptr<PreparedChange>> PrepareChangeUnlocked(
        ModuleHandle handle) {
        auto* record = GetRecord(handle);
        auto* module = Manager.Get(handle);
        if (record == nullptr || record->Current == nullptr ||
            module == nullptr) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.reload_invalid_handle",
                "Only an active loaded module generation can prepare a replacement.");
        }
        if (record->Registration.ImmutableSourceLease) {
            return Result<std::shared_ptr<PreparedChange>>::Failure("module.shared_release_pinned",
                "Reopen the project to change its shared engine release.");
        }
        if (HasCommittedRetirement(handle)) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.retirement_pending",
                "A module cannot start another change until its committed generation has retired.");
        }
        if (record->Pending != nullptr) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.reload_publication_locked",
                "A prepared module generation must be cancelled or superseded before another reload can start.");
        }
        if (module->State != ModuleState::Active) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.reload_invalid_state",
                "A replacement can be prepared only from an active module generation.");
        }
        if (record->NextCodeGeneration == 0) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.generation_exhausted",
                "The module code generation counter is exhausted.");
        }
        auto prepared = std::make_shared<PreparedChange>();
        ScopeExit rollbackPrepared([&]() noexcept {
            if (prepared == nullptr) return;
            if (prepared->Status != nullptr) {
                prepared->Status->store(
                    ModuleChangeState::Cancelled,
                    std::memory_order_release);
            }
            if (!prepared->Rollback(nullptr, false)) {
                static_cast<void>(
                    PreparedChange::RetainBlockedRollback(prepared));
            }
        });
        prepared->Module = handle;
        prepared->Previous = record->Current;
        prepared->PreviousOwner = ModuleGenerationOwner{
            handle, prepared->Previous->CodeGeneration};
        prepared->CandidateOwner = ModuleGenerationOwner{
            handle, record->NextCodeGeneration};
        prepared->SourceChangeRevisionAtPrepare = record->SourceChangeRevision;
        record->NextCodeGeneration =
            record->NextCodeGeneration ==
                    std::numeric_limits<std::uint64_t>::max()
                ? 0
                : record->NextCodeGeneration + 1;
        prepared->RequestGeneration = TakeLifecycleIdentity(record->NextChangeGeneration);
        prepared->Status =
            std::make_shared<std::atomic<ModuleChangeState>>(
                ModuleChangeState::Prepared);
        prepared->GenerationLifetime =
            std::make_shared<CodeGenerationLifetime>();

        if (Resources) {
            auto transaction = Resources.BeginReload(
                Resources.ContextLifetime.get(),
                prepared->PreviousOwner, prepared->CandidateOwner);
            if (!transaction) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(transaction.GetError());
            }
            prepared->Resources = std::move(transaction).Value();
        }
        auto candidate = LoadCandidate(
            *record,
            handle,
            prepared->CandidateOwner.CodeGeneration,
            prepared->Resources.get(),
            &prepared->Candidate,
            &prepared->SourceTemplate);
        if (!candidate) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(candidate.GetError());
        }
        prepared->Candidate = std::move(candidate).Value();

        auto descriptor = std::make_shared<ModuleDescriptorSnapshot>();
        if (module->Descriptor.has_value()) {
            if (prepared->Candidate->Metadata == nullptr) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(
                    "module.reload_descriptor_missing",
                    "A runtime module replacement did not expose its module descriptor.");
            }
            const auto* runtimeDescriptor =
                prepared->Candidate->Metadata;
            auto copied = prepared->SourceTemplate
                ? Result<ModuleDescriptorSnapshot>::Success(prepared->SourceTemplate->Descriptor())
                : service::CopyRuntimeModuleDescriptor(
                    *runtimeDescriptor, prepared->Candidate->Protocols,
                    prepared->Candidate->Plan.GetSource ? &prepared->Candidate->Plan : nullptr);
            if (!copied) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(copied.GetError());
            }
            *descriptor = std::move(copied).Value();
            if (!prepared->SourceTemplate)
                descriptor->MetadataBudgetLifetime = prepared->Candidate->MetadataBudget;
            descriptor->PlanPolicyFingerprint = prepared->Candidate->PlanBudget
                ? prepared->Candidate->PlanBudget->PolicyFingerprint() : 0;
            const auto bindBudget = [&](auto& objects) {
                for (auto& object : objects) object.Plan.Budget = prepared->Candidate->PlanBudget;
            };
            bindBudget(descriptor->Controls); bindBudget(descriptor->Systems); bindBudget(descriptor->Launchers);
            if (descriptor->Id != module->Descriptor->Id ||
                descriptor->Kind != module->Descriptor->Kind) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(
                    "module.reload_identity_mismatch",
                    "A replacement descriptor must preserve module id and kind.");
            }
            if (record->Manifest.has_value()) {
                auto matched =
                    service::ValidateRuntimeDescriptorMatchesManifest(
                        *descriptor, *record->Manifest);
                if (!matched) {
                    return Result<std::shared_ptr<PreparedChange>>::Failure(matched.GetError());
                }
                descriptor->Async.ManifestFingerprint =
                    record->Manifest->Async.ManifestFingerprint;
                descriptor->Async.Grant = record->Manifest->Async.Grant;
                descriptor->GenerationPolicy =
                    record->Manifest->GenerationPolicy;
            }
            auto validated = Manager.ValidateReplacementDescriptor(
                handle, *descriptor);
            if (!validated) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(validated.GetError());
            }
            auto supported = Manager.ApplyHostAsyncSupport(*descriptor);
            if (!supported) return Result<std::shared_ptr<PreparedChange>>::Failure(supported.GetError());
            auto capabilities = Manager.BuildCapabilitySnapshot(
                handle,
                prepared->CandidateOwner.CodeGeneration,
                *descriptor);
            if (!capabilities) {
                return Result<std::shared_ptr<PreparedChange>>::Failure(capabilities.GetError());
            }
            prepared->Capabilities = std::move(capabilities).Value();
        }
        prepared->Descriptor = std::move(descriptor);
        prepared->PublicationDescriptor = *prepared->Descriptor;

        const bool previousStateful =
            prepared->Previous->Api.CaptureInstance != nullptr;
        const bool candidateStateful =
            prepared->Candidate->Api.CaptureInstance != nullptr;
        if (previousStateful != candidateStateful) {
            return Result<std::shared_ptr<PreparedChange>>::Failure(
                "module.instance_state_contract_mismatch",
                "A replacement must preserve module-instance state migration support.");
        }
        prepared->MigrationComplete = !previousStateful;
        record->Pending = prepared;
        rollbackPrepared.Release();
        return Result<std::shared_ptr<PreparedChange>>::Success(
            std::move(prepared));
    }

    void RollBackCandidate(
        std::shared_ptr<LoadedGeneration>& candidate,
        ResourceReloadHostTransaction* reload = nullptr) {
        if (candidate) {
            const ModuleGenerationOwner owner{
                candidate->Module, candidate->CodeGeneration};
            candidate->DestroyInstance();
            if (reload != nullptr) {
                static_cast<void>(reload->Rollback());
            }
            if (Resources) {
                static_cast<void>(Resources.CleanupOwner(
                    Resources.ContextLifetime.get(), owner));
            }
            candidate.reset();
        }
    }

    Result<bool> ApplySourceObservation(ModuleHandle handle, const FileStamp& stamp) {
        auto* record = GetRecord(handle);
        if (record == nullptr) {
            return Result<bool>::Failure(
                "module.invalid_handle",
                "Cannot poll an inactive module.");
        }
        if (!record->Registration.WatchSource) {
            return Result<bool>::Success(false);
        }

        if (stamp != record->ObservedStamp) {
            if (!TryAdvanceIdentity(record->SourceChangeRevision)) {
                return Result<bool>::Failure("module.source_change_exhausted",
                    "Module source change identities are exhausted.");
            }
            record->ObservedStamp = stamp;
            record->StableObservations = 1;
            const ModuleGenerationOwner owner{
                record->Current->Module,
                record->Current->CodeGeneration};
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::Info,
                    DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.module.lifecycle"), owner),
                    "module.source_change_detected",
                    "A module source changed; waiting for a stable file observation.",
                    {HostVerifiedDiagnosticSubject(
                        abi::MakeModuleSubject(owner))});
            });
            return Result<bool>::Success(false);
        }

        if (stamp == record->LoadedStamp || record->ReloadRequested) {
            return Result<bool>::Success(record->ReloadRequested);
        }

        if (record->StableObservations < 2) {
            ++record->StableObservations;
        }
        if (record->StableObservations >= 2) {
            record->ReloadRequested = true;
            const ModuleGenerationOwner owner{
                record->Current->Module,
                record->Current->CodeGeneration};
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::Info,
                    DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.module.lifecycle"), owner),
                    "module.reload_requested",
                    "A stable code change requested a module reload at the next CheckPoint.",
                    {HostVerifiedDiagnosticSubject(
                        abi::MakeModuleSubject(owner))});
            });
            return Result<bool>::Success(true);
        }
        return Result<bool>::Success(false);
    }

    ModuleManager& Manager;
    ResourceHostProviderBinding Resources;
    EventLog& Events;
    BudgetLedger* Budget = nullptr;
    mutable std::mutex Mutex;
    RecordMap Records;
    std::unordered_map<std::uint64_t, std::shared_ptr<PreparedChange>>
        ReloadCandidates;
    std::unordered_map<std::uint64_t, std::shared_ptr<PreparedUnload>>
        UnloadCandidates;
    std::uint64_t NextRetirementToken = 1;
};

ModuleManager::ModuleManager(EventLog& events, BudgetLedger* budget, std::span<const HostInterfaceContract> interfaces)
    : _events(events),
      _hostInterfaces(interfaces.begin(), interfaces.end()),
      _lifecycle(std::make_unique<Lifecycle>(*this, events, budget)),
      _lifetimeGate(std::make_shared<ModuleManagerLifetimeGate>(*this)),
      _capabilitySnapshot(
          std::make_shared<const CapabilityRegistrySnapshot>()),
      _capabilityLifetime(std::make_shared<std::uint8_t>(0)),
      _capabilityContext(CapabilityResolver{
          this,
          [](void* context, const CapabilityRequirement& requirement) {
              return static_cast<ModuleManager*>(context)
                  ->AcquireCapabilityData(requirement);
          },
          _capabilityLifetime,
          [](void* context,
             const CapabilityRequirement& requirement,
             ModuleGenerationOwner owner) {
              return static_cast<ModuleManager*>(context)
                  ->AcquireCapabilityDataForOwner(requirement, owner);
          },
      }) {}

ModuleManager::~ModuleManager() {
    _lifetimeGate->BindWake(nullptr, nullptr);
    {
        std::unique_lock lock(_lifetimeGate->Mutex);
        _lifetimeGate->Owner = nullptr;
        _lifetimeGate->WakeContext = nullptr;
        _lifetimeGate->Wake = nullptr;
        _lifetimeGate->WakeDrained.wait(
            lock, [&] { return _lifetimeGate->ActiveOwnerCalls == 0; });
    }
    while (true) {
        std::shared_ptr<Lifecycle::PreparedChange> prepared;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            const auto found = std::find_if(
                _lifecycle->ReloadCandidates.begin(),
                _lifecycle->ReloadCandidates.end(),
                [](const auto& entry) {
                    return entry.second != nullptr &&
                           entry.second->Status != nullptr &&
                           entry.second->Status->load(
                               std::memory_order_acquire) ==
                               ModuleChangeState::Prepared;
                });
            if (found == _lifecycle->ReloadCandidates.end()) break;
            prepared = found->second;
            _lifecycle->DetachPrepared(prepared, ModuleChangeState::Cancelled);
        }
        if (prepared->Rollback(_lifecycle.get(), false)) {
            _lifecycle->FinalizeRolledBack(prepared);
        }
    }
    while (true) {
        std::shared_ptr<Lifecycle::PreparedUnload> prepared;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            const auto found = std::find_if(
                _lifecycle->UnloadCandidates.begin(),
                _lifecycle->UnloadCandidates.end(),
                [](const auto& entry) {
                    return entry.second != nullptr &&
                           entry.second->Status != nullptr &&
                           entry.second->Status->load(
                               std::memory_order_acquire) ==
                               ModuleUnloadState::Prepared;
                });
            if (found == _lifecycle->UnloadCandidates.end()) break;
            prepared = found->second;
            _lifecycle->CancelPreparedUnload(prepared);
        }
    }
    DrainCommittedRetirements();

    while (true) {
        std::shared_ptr<Lifecycle::PreparedChange> prepared;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            if (_lifecycle->ReloadCandidates.empty()) break;
            const auto found = _lifecycle->ReloadCandidates.begin();
            prepared = std::move(found->second);
            _lifecycle->ReloadCandidates.erase(found);
            if (prepared != nullptr) {
                if (auto* record = _lifecycle->GetRecord(prepared->Module);
                    record != nullptr) {
                    if (record->Pending == prepared) record->Pending.reset();
                    const auto generation =
                        prepared->Status != nullptr &&
                                prepared->Status->load(
                                    std::memory_order_acquire) ==
                                    ModuleChangeState::Committed
                            ? prepared->PreviousOwner.CodeGeneration
                            : prepared->CandidateOwner.CodeGeneration;
                    record->Residents.erase(generation);
                }
            }
        }
        if (prepared == nullptr || prepared->Status == nullptr) continue;
        const auto state = prepared->Status->load(std::memory_order_acquire);
        if (state == ModuleChangeState::Committed) {
            if (!Lifecycle::PreparedChange::ReapRetainedCommitted(
                    std::static_pointer_cast<void>(prepared))) {
                static_cast<void>(
                    Lifecycle::PreparedChange::RetainBlockedCommitted(
                        prepared));
            }
        } else {
            if (!prepared->Rollback(nullptr, false)) {
                static_cast<void>(
                    Lifecycle::PreparedChange::RetainBlockedRollback(
                        prepared));
            }
        }
    }

    while (true) {
        std::shared_ptr<Lifecycle::PreparedUnload> prepared;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            if (_lifecycle->UnloadCandidates.empty()) break;
            const auto found = _lifecycle->UnloadCandidates.begin();
            prepared = std::move(found->second);
            _lifecycle->UnloadCandidates.erase(found);
        }
        if (prepared == nullptr || prepared->RetiredRecord.empty()) continue;
        prepared->RetiredRecord.mapped().Residents.clear();
        if (!Lifecycle::PreparedUnload::ReapRetained(
                std::static_pointer_cast<void>(prepared))) {
            static_cast<void>(
                Lifecycle::PreparedUnload::RetainBlocked(prepared));
        }
    }

    while (true) {
        std::shared_ptr<Lifecycle::LoadedGeneration> generation;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            if (_lifecycle->Records.empty()) break;
            auto node = _lifecycle->Records.extract(
                _lifecycle->Records.begin());
            auto& record = node.mapped();
            generation = std::move(record.Current);
            record.Residents.clear();
            record.Pending.reset();
        }
        if (generation == nullptr) continue;
        if (generation.use_count() == 1 && generation->RetirePhysical()) {
            generation.reset();
        } else if (!generation->DestroyFinished) {
            static_cast<void>(
                Lifecycle::PreserveUndestroyedGeneration(generation));
        } else {
            static_cast<void>(
                Lifecycle::RetainBlockedGeneration(generation));
        }
    }

    if (auto* registry = ProcessRetainedModuleCleanupRegistry();
        registry != nullptr) {
        registry->Notify();
    }
}

void ModuleManager::BindResourceManager(
    ResourceHostApiProvider& resources) noexcept {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    _lifecycle->Resources = resources.BindProvider();
}

Result<void> ModuleManager::BindSourceBudgetOwner(std::shared_ptr<BudgetLedger> budget) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!budget || budget.get() != _lifecycle->Budget || !_lifecycle->Records.empty())
        return Result<void>::Failure("module.source_budget_owner_invalid",
            "Source admission requires the original shared ledger before module loading.");
    _sourceBudgetOwner = std::move(budget);
    return Result<void>::Success();
}

Result<void> ModuleManager::BindImplementationOwner(
    std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory& owners) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!implementationCode || !owners.Create || !owners.StorageBytes || _implementationOwners ||
        !_sourceBudgetOwner || _sourceBudgetOwner.get() != _lifecycle->Budget || !_lifecycle->Records.empty())
        return Result<void>::Failure("module.implementation_owner_invalid",
            "Implementation custody requires the original shared ledger and resident owner factory before loading.");
    _implementationCode = std::move(implementationCode);
    _implementationOwners = &owners;
    return Result<void>::Success();
}

void ModuleManager::BindLifecycleRetirementWake(
    void* context,
    void (*notify)(void*) noexcept) noexcept {
    _lifetimeGate->BindWake(context, notify);
}

Result<ModuleHandle> ModuleManager::LoadDefinitions(
    ModuleLoadRequest registration) {
    const bool runtimeModule =
        registration.InterfaceId == abi::RuntimeModuleInterfaceId;
    std::optional<ModuleManifest> manifest;
    if (runtimeModule) {
        if (registration.ManifestPath.empty()) {
            return Result<ModuleHandle>::Failure(
                "module.manifest_required",
                "A runtime module must be loaded through its manifest transaction.");
        }
        if (registration.ManifestPath.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
            return Result<ModuleHandle>::Failure(
                "module.manifest_path_invalid", "The manifest path contains an embedded NUL.");
        }
        std::error_code manifestPathError;
        auto manifestPath = std::filesystem::canonical(
            registration.ManifestPath, manifestPathError);
        if (manifestPathError) {
            return Result<ModuleHandle>::Failure(
                "module.manifest_path_invalid",
                "The runtime module manifest path could not be canonicalized.");
        }
        registration.ManifestPath = std::move(manifestPath);
        auto manifestResult =
            service::LoadModuleManifest(registration.ManifestPath);
        if (!manifestResult) {
            return Result<ModuleHandle>::Failure(manifestResult.GetError());
        }
        manifest = std::move(manifestResult).Value();
        if (manifest->Kind == ModuleKind::Infrastructure) {
            return Result<ModuleHandle>::Failure(
                "module.infrastructure_module_forbidden",
                "Infrastructure packages use dedicated hosts and cannot enter the runtime module transaction.");
        }
        if (!registration.Name.empty() && registration.Name != manifest->Id) {
            return Result<ModuleHandle>::Failure(
                "module.manifest_identity_mismatch",
                "The load request name must match the runtime module manifest id.");
        }
        registration.Name = manifest->Id;
        auto manifestLibrary = ResolveManifestLibrary(*manifest);
        if (!manifestLibrary) {
            return Result<ModuleHandle>::Failure(manifestLibrary.GetError());
        }
        registration.SourceLibrary = std::move(manifestLibrary).Value();
    }
    if (registration.Name.empty()) {
        return Result<ModuleHandle>::Failure(
            "module.empty_name",
            "A module must have a non-empty name.");
    }
    if (registration.InterfaceId == 0 ||
        registration.InterfaceVersion == 0 ||
        registration.MinimumInterfaceSize == 0) {
        return Result<ModuleHandle>::Failure(
            "module.invalid_interface_contract",
            "A module requires a complete interface contract.");
    }

    auto sourceResult = ResolveSourceLibrary(registration.SourceLibrary);
    if (!sourceResult) {
        return Result<ModuleHandle>::Failure(sourceResult.GetError());
    }
    registration.SourceLibrary = std::move(sourceResult).Value();
    if (registration.ShadowDirectory.empty()) {
        registration.ShadowDirectory = DefaultShadowDirectory(
            registration.SourceLibrary, registration.Name);
    } else {
        if (registration.ShadowDirectory.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
            return Result<ModuleHandle>::Failure(
                "module.shadow_absolute_failed", "The shadow directory contains an embedded NUL.");
        }
        std::error_code error;
        registration.ShadowDirectory = std::filesystem::absolute(
            registration.ShadowDirectory, error);
        if (error) {
            return Result<ModuleHandle>::Failure(
                "module.shadow_absolute_failed",
                "The module reload shadow directory could not be made absolute.");
        }
    }

    Lifecycle::LifecycleRecord record;
    record.Registration = std::move(registration);
    record.Manifest = manifest;
    auto moduleResult = runtimeModule
                            ? RegisterModule(record.Registration.Name, 1)
                            : RegisterHostGeneration(
                                  record.Registration.Name, 1);
    if (!moduleResult) {
        return Result<ModuleHandle>::Failure(moduleResult.GetError());
    }
    const auto handle = moduleResult.Value();
    if (runtimeModule) {
        Get(handle)->State = ModuleState::Loading;
    }
    std::shared_ptr<Lifecycle::LoadedGeneration> pendingGeneration;
    ScopeExit loadRollback([&]() {
        const ModuleGenerationOwner owner{handle, 1};
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            _lifecycle->Records.erase(handle);
        }
        record.Residents.clear();
        record.Current.reset();
        _modules.Erase(handle);
        if (pendingGeneration) {
            pendingGeneration->DestroyInstance();
            if (pendingGeneration->RetirePhysical()) {
                pendingGeneration.reset();
            } else {
                static_cast<void>(Lifecycle::RetainBlockedGeneration(
                    pendingGeneration));
            }
        } else if (_lifecycle->Resources) {
            static_cast<void>(
                _lifecycle->Resources.CleanupOwner(
                    _lifecycle->Resources.ContextLifetime.get(), owner));
        }
    });
    Result<std::shared_ptr<Lifecycle::LoadedGeneration>> candidateResult =
        Result<std::shared_ptr<Lifecycle::LoadedGeneration>>::Failure(
            "module.load_not_started", "Module loading was not started.");
    std::shared_ptr<const service::ModuleSourcePreparation> sourceTemplate;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        candidateResult = _lifecycle->LoadCandidate(record, handle, 1, nullptr, nullptr, &sourceTemplate);
    }
    if (!candidateResult) {
        return Result<ModuleHandle>::Failure(candidateResult.GetError());
    }
    record.Current = std::move(candidateResult).Value();
    pendingGeneration = record.Current;
    record.LoadedStamp = record.Current->SourceStamp;
    record.ObservedStamp = record.Current->SourceStamp;

    std::optional<ModuleDescriptorSnapshot> descriptor;
    if (runtimeModule) {
        try {
            const auto* runtimeDescriptor = record.Current->Metadata;
            if (sourceTemplate && ShouldFailCandidateRegistration("load_source_descriptor"))
                throw std::bad_alloc{};
            auto copied = sourceTemplate
                ? Result<ModuleDescriptorSnapshot>::Success(sourceTemplate->Descriptor())
                : service::CopyRuntimeModuleDescriptor(*runtimeDescriptor,
                    record.Current->Protocols,
                    record.Current->Plan.GetSource ? &record.Current->Plan : nullptr);
            if (!copied) {
                return Result<ModuleHandle>::Failure(copied.GetError());
            }
            if (sourceTemplate && ShouldFailCandidateRegistration("load_source_manifest_validation"))
                throw std::bad_alloc{};
            auto matched = service::ValidateRuntimeDescriptorMatchesManifest(
                copied.Value(), *manifest);
            if (!matched) {
                return Result<ModuleHandle>::Failure(matched.GetError());
            }
            descriptor = std::move(copied).Value();
            if (!sourceTemplate)
                descriptor->MetadataBudgetLifetime = record.Current->MetadataBudget;
            descriptor->PlanPolicyFingerprint = record.Current->PlanBudget ? record.Current->PlanBudget->PolicyFingerprint() : 0;
            const auto bindBudget = [&](auto& objects) {
                for (auto& object : objects) object.Plan.Budget = record.Current->PlanBudget;
            };
            bindBudget(descriptor->Controls); bindBudget(descriptor->Systems); bindBudget(descriptor->Launchers);
            descriptor->Async.ManifestFingerprint =
                manifest->Async.ManifestFingerprint;
            descriptor->Async.Grant = manifest->Async.Grant;
            descriptor->GenerationPolicy = manifest->GenerationPolicy;
            if (sourceTemplate && ShouldFailCandidateRegistration("load_source_support"))
                throw std::bad_alloc{};
            auto supported = ApplyHostAsyncSupport(*descriptor);
            if (!supported) return Result<ModuleHandle>::Failure(supported.GetError());
        } catch (...) {
            return Result<ModuleHandle>::Failure(
                sourceTemplate ? "module.source_descriptor_allocation_failed" :
                    "module.descriptor_admission_allocation_failed",
                "ModuleManager could not admit the loaded runtime descriptor.");
        }
    }
    try {
        const auto residentDescriptor = descriptor.has_value()
                                            ? std::make_shared<const ModuleDescriptorSnapshot>(
                                                  *descriptor)
                                            : std::shared_ptr<const ModuleDescriptorSnapshot>{};
        if (ShouldFailCandidateRegistration("load_resident")) {
            throw std::bad_alloc{};
        }
        record.Residents.emplace(
            record.Current->CodeGeneration,
            Lifecycle::ResidentGeneration{
                record.Current,
                Get(handle)->Lifetime,
                residentDescriptor,
                std::move(sourceTemplate),
                std::atomic_load_explicit(
                    &_capabilitySnapshot, std::memory_order_acquire),
                manifest.has_value()
                    ? manifest->GenerationPolicy
                    : ModuleGenerationPolicy::MultiGeneration,
                ModuleGenerationResidenceState::Preferred,
            });
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        if (ShouldFailCandidateRegistration("load_record")) {
            throw std::bad_alloc{};
        }
        const auto [iterator, inserted] =
            _lifecycle->Records.emplace(handle, std::move(record));
        static_cast<void>(iterator);
        if (!inserted) {
            return Result<ModuleHandle>::Failure(
                "module.lifecycle_record_duplicate",
                "ModuleManager already contains a lifecycle record for the new handle.");
        }
    } catch (...) {
        return Result<ModuleHandle>::Failure(
            "module.lifecycle_registration_allocation_failed",
            "ModuleManager could not publish the provisional generation registry.");
    }

    if (runtimeModule) {
        auto installed = InstallDescriptor(handle, *descriptor);
        if (!installed) {
            return Result<ModuleHandle>::Failure(installed.GetError());
        }
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        auto* registered = _lifecycle->GetRecord(handle);
        if (registered == nullptr) {
            return Result<ModuleHandle>::Failure(
                "module.lifecycle_record_missing",
                "ModuleManager lost the provisional lifecycle record during publication.");
        }
        const auto resident = registered->Residents.find(
            registered->Current->CodeGeneration);
        if (resident == registered->Residents.end()) {
            return Result<ModuleHandle>::Failure(
                "module.resident_generation_missing",
                "ModuleManager lost the provisional resident generation during publication.");
        }
        resident->second.Capabilities = std::atomic_load_explicit(
            &_capabilitySnapshot, std::memory_order_acquire);
    }

    if (runtimeModule) {
        Get(handle)->State = ModuleState::Active;
    }
    loadRollback.Release();
    pendingGeneration.reset();
    const ModuleGenerationOwner loadedOwner{handle, 1};
    _lifecycle->Events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Load,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), loadedOwner),
            "module.module_loaded",
            "A module was loaded from a shadow copy.",
            {HostVerifiedDiagnosticSubject(
                abi::MakeModuleSubject(loadedOwner))});
    });
    return Result<ModuleHandle>::Success(handle);
}

Result<void> ModuleManager::UnloadAtEpochBoundary(
    ModuleHandle handle) {
    auto prepared = PrepareUnload(handle);
    if (!prepared) {
        return Result<void>::Failure(prepared.GetError());
    }
    auto candidate = std::move(prepared).Value();
    if (!CommitUnloadAtEpochBoundary(candidate)) {
        CancelUnload(candidate);
        return Result<void>::Failure(
            "module.unload_candidate_superseded",
            "The prepared unload candidate no longer matches the active generation.");
    }
    RetireUnload(candidate);
    return Result<void>::Success();
}

Result<void> ModuleManager::ShutdownModuleAtEpochBoundary(ModuleHandle handle) {
    DrainCommittedRetirements(handle);
    if (IsLoaded(handle)) {
        auto unloaded = UnloadAtEpochBoundary(handle);
        if (!unloaded) return unloaded;
    }
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (_lifecycle->HasCommittedRetirement(handle) ||
        std::any_of(_lifecycle->ReloadCandidates.begin(), _lifecycle->ReloadCandidates.end(),
            [&](const auto& entry) { return entry.second != nullptr && entry.second->Module == handle; }) ||
        _lifecycle->GetRecord(handle) != nullptr) {
        const auto* record = _lifecycle->GetRecord(handle);
        if (record == nullptr) {
            for (const auto& [token, candidate] : _lifecycle->UnloadCandidates) {
                static_cast<void>(token);
                if (candidate && candidate->Owner.Module == handle &&
                    !candidate->RetiredRecord.empty()) {
                    record = &candidate->RetiredRecord.mapped();
                    break;
                }
            }
        }
        std::string_view blocker = "owner resource cleanup";
        if (record && record->Current) {
            if (record->Current->ResourceCodePins.load(std::memory_order_acquire))
                blocker = "resource table code pins";
            else if (record->Current.use_count() > 2)
                blocker = "definition, capability or installed code holders";
            else if (!record->Current->DestroyFinished)
                blocker = "the module Destroy callback";
        }
        return Result<void>::Failure(Error::Compose(
            "module.shutdown_retirement_blocked",
            {"Root shutdown is waiting for module ",
             record ? std::string_view(record->Registration.Name) : std::string_view("(retiring)"),
             " to complete physical retirement: ", blocker, "."}));
    }
    return Result<void>::Success();
}

Result<std::size_t> ModuleManager::ShutdownAtEpochBoundary() {
    std::size_t unloaded = 0;
    while (true) {
        std::vector<ModuleHandle> candidates;
        std::size_t recordCount = 0;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            for (const auto& [handle, record] : _lifecycle->Records) {
                ++recordCount;
                const auto* loadedModule = Get(record.Current->Module);
                if (loadedModule != nullptr &&
                    (loadedModule->Lifetime == nullptr ||
                     loadedModule->Lifetime->ExternalLeases.load(
                         std::memory_order_acquire) == 0) &&
                    GetDependents(record.Current->Module).empty()) {
                    candidates.push_back(handle);
                }
            }
        }
        if (recordCount == 0) {
            return Result<std::size_t>::Success(unloaded);
        }
        if (candidates.empty()) {
            return Result<std::size_t>::Failure(
                "module.shutdown_blocked",
                "Runtime shutdown could not find a lease-free module generation without active dependents.");
        }
        std::size_t progress = 0;
        for (const auto handle : candidates) {
            const auto result = UnloadAtEpochBoundary(handle);
            if (result) {
                ++unloaded;
                ++progress;
            }
        }
        if (progress == 0) {
            return Result<std::size_t>::Failure(
                "module.shutdown_no_progress",
                "Runtime shutdown could not release any remaining dynamic module generation.");
        }
    }
}

Result<void> ModuleManager::RequestReload(
    ModuleHandle handle) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr) {
        return Result<void>::Failure(
            "module.invalid_handle",
            "Cannot request reload for an inactive module.");
    }
    record->ReloadRequested = true;
    const ModuleGenerationOwner owner{
        record->Current->Module,
        record->Current->CodeGeneration};
    _lifecycle->Events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.lifecycle"), owner),
            "module.reload_requested",
            "A module reload was explicitly requested for the next CheckPoint.",
            {HostVerifiedDiagnosticSubject(
                abi::MakeModuleSubject(owner))});
    });
    return Result<void>::Success();
}

Result<void> ModuleManager::PreflightUnload(ModuleHandle handle) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = _lifecycle->GetRecord(handle);
    const auto* module = Get(handle);
    if (record == nullptr || module == nullptr ||
        module->State != ModuleState::Active) {
        return Result<void>::Failure(
            "module.invalid_handle",
            "Only an active module can be prepared for unload.");
    }
    if (record->Pending != nullptr) {
        return Result<void>::Failure(
            "module.change_pending",
            "A module with a pending generation change cannot be unloaded.");
    }
    if (!GetDependents(handle).empty()) {
        return Result<void>::Failure(
            "module.dependents_active",
            "A module cannot unload while loaded modules depend on it.");
    }
    if (module->Lifetime != nullptr &&
        module->Lifetime->ExternalLeases.load(
            std::memory_order_acquire) != 0) {
        return Result<void>::Failure(
            "module.generation_busy",
            "A module cannot unload while generation or capability leases remain active.");
    }
    return Result<void>::Success();
}

Result<void> ModuleManager::PreflightShutdown(
    std::span<const ModuleHandle> modules) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    for (const auto handle : modules) {
        const auto* module = Get(handle);
        if (module != nullptr && module->Lifetime != nullptr &&
            module->Lifetime->ExternalLeases.load(
                std::memory_order_acquire) != 0) {
            return Result<void>::Failure(Error::Compose("module.shutdown_generation_busy",{
                "Runtime shutdown is waiting for external module generation leases: ",module->Name}));
        }
    }
    return Result<void>::Success();
}

Result<ModuleUnloadCandidate> ModuleManager::PrepareUnload(
    ModuleHandle handle) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = _lifecycle->GetRecord(handle);
    auto* module = Get(handle);
    if (record == nullptr || record->Current == nullptr || module == nullptr ||
        module->State != ModuleState::Active) {
        return Result<ModuleUnloadCandidate>::Failure(
            "module.invalid_handle",
            "Only an active module generation can be prepared for unload.");
    }
    if (_lifecycle->HasCommittedRetirement(handle)) {
        return Result<ModuleUnloadCandidate>::Failure(
            "module.retirement_pending",
            "A module cannot start another change until its committed generation has retired.");
    }
    if (record->Pending != nullptr) {
        return Result<ModuleUnloadCandidate>::Failure(
            "module.change_pending",
            "A module with a pending generation change cannot be unloaded.");
    }
    if (!GetDependents(handle).empty()) {
        return Result<ModuleUnloadCandidate>::Failure(
            "module.dependents_active",
            "A module cannot unload while loaded modules depend on it.");
    }
    if (_nextUnloadPreflightGeneration == 0 || _lifecycle->NextRetirementToken == 0) {
        return Result<ModuleUnloadCandidate>::Failure(
            "module.lifecycle_identity_exhausted",
            "Module unload identity space is exhausted.");
    }
    auto capabilities = BuildCapabilityRemovalSnapshot(handle);
    if (!capabilities) {
        return Result<ModuleUnloadCandidate>::Failure(capabilities.GetError());
    }

    std::shared_ptr<Lifecycle::PreparedUnload> prepared;
    try {
        _modules.ReserveErases(1);
        prepared = std::make_shared<Lifecycle::PreparedUnload>();
        prepared->Owner = ModuleGenerationOwner{
            handle, record->Current->CodeGeneration};
        prepared->PreflightGeneration = TakeLifecycleIdentity(_nextUnloadPreflightGeneration);
        prepared->BaseCapabilityRevision = CapabilityRevision();
        prepared->Capabilities = std::move(capabilities).Value();
        prepared->Status =
            std::make_shared<std::atomic<ModuleUnloadState>>(
                ModuleUnloadState::Prepared);
        prepared->RetirementToken =
            _lifecycle->AllocateRetirementToken();
        if (ShouldFailCandidateRegistration("unload") ||
            !_lifecycle->UnloadCandidates.emplace(
                prepared->RetirementToken, prepared).second) {
            throw std::bad_alloc();
        }
    } catch (...) {
        if (prepared != nullptr) {
            if (prepared->Status != nullptr) {
                prepared->Status->store(
                    ModuleUnloadState::Cancelled,
                    std::memory_order_release);
            }
            if (prepared->RetirementToken != 0) {
                _lifecycle->UnloadCandidates.erase(
                    prepared->RetirementToken);
            }
        }
        return Result<ModuleUnloadCandidate>::Failure(
            "module.unload_candidate_allocation_failed",
            "ModuleManager could not allocate the unload transaction.");
    }

    if (!_lifecycle->TryAcquirePreparedAdmission(prepared->PreflightStarted)) {
        _lifecycle->CancelPreparedUnload(prepared);
        return Result<ModuleUnloadCandidate>::Failure(
            "module.publication_gate_busy",
            "Another module publication already owns the lease gate.");
    }
    if (module->Lifetime != nullptr &&
        module->Lifetime->ExternalLeases.load(
            std::memory_order_acquire) != 0) {
        _lifecycle->CancelPreparedUnload(prepared);
        return Result<ModuleUnloadCandidate>::Failure(
            "module.generation_busy",
            "A module cannot unload while generation or capability leases remain active.");
    }
    module->State = ModuleState::Draining;

    ModuleUnloadCandidate result;
    result._lifetimeGate = _lifetimeGate;
    result._retirementToken = prepared->RetirementToken;
    result._owner = prepared->Owner;
    result._preflightGeneration = prepared->PreflightGeneration;
    result._capabilityRevision = prepared->BaseCapabilityRevision;
    result._status = prepared->Status;
    result._state = prepared;
    return Result<ModuleUnloadCandidate>::Success(std::move(result));
}

bool ModuleManager::CommitUnloadAtEpochBoundary(
    ModuleUnloadCandidate& candidate) noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility, std::try_to_lock);
    if (!visibility.OwnsLock()) return false;
    const auto prepared = std::static_pointer_cast<Lifecycle::PreparedUnload>(
        candidate._state);
    const auto registered = _lifecycle->UnloadCandidates.find(
        candidate._retirementToken);
    if (prepared == nullptr || !candidate.IsValid() ||
        registered == _lifecycle->UnloadCandidates.end() ||
        registered->second != prepared ||
        prepared->RetirementToken != candidate._retirementToken ||
        prepared->Owner != candidate._owner ||
        prepared->PreflightGeneration != candidate._preflightGeneration ||
        CapabilityRevision() != prepared->BaseCapabilityRevision) {
        return false;
    }
    auto* module = Get(prepared->Owner.Module);
    auto* record = _lifecycle->GetRecord(prepared->Owner.Module);
    if (module == nullptr || record == nullptr || record->Current == nullptr ||
        module->State != ModuleState::Draining ||
        module->CodeGeneration != prepared->Owner.CodeGeneration ||
        record->Current->CodeGeneration != prepared->Owner.CodeGeneration ||
        (module->Lifetime != nullptr &&
         module->Lifetime->ExternalLeases.load(
             std::memory_order_acquire) != 0)) {
        return false;
    }

    prepared->RetiredRecord =
        _lifecycle->Records.extract(prepared->Owner.Module);
    prepared->RetiredModule = _modules.Extract(prepared->Owner.Module);
    if (prepared->RetiredRecord.empty() ||
        !prepared->RetiredModule.has_value()) {
        if (!prepared->RetiredRecord.empty()) {
            _lifecycle->Records.insert(std::move(prepared->RetiredRecord));
        }
        return false;
    }
    prepared->RetiredCapabilities =
        ExchangeCapabilitySnapshot(prepared->Capabilities);
    prepared->Status->store(
        ModuleUnloadState::Committed, std::memory_order_release);
    _lifecycle->ReleasePreparedAdmission(*prepared);
    return true;
}

void ModuleManager::RetireUnload(ModuleUnloadCandidate& candidate) noexcept {
    std::shared_ptr<Lifecycle::PreparedUnload> prepared;
    const auto retirementToken = candidate._retirementToken;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto state =
            std::static_pointer_cast<Lifecycle::PreparedUnload>(
                candidate._state);
        const auto found = _lifecycle->UnloadCandidates.find(
            candidate._retirementToken);
        if (state == nullptr || found == _lifecycle->UnloadCandidates.end() ||
            found->second != state ||
            candidate.State() != ModuleUnloadState::Committed ||
            state->RetirementClaimed) {
            return;
        }
        state->RetirementClaimed = true;
        prepared = state;
    }
    if (!_lifecycle->RetireCommittedUnload(prepared)) {
        bool reportBlocked = false;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            prepared->RetirementClaimed = false;
            reportBlocked = !prepared->PhysicalRetirementBlockedReported;
            prepared->PhysicalRetirementBlockedReported = true;
        }
        if (reportBlocked) {
            EmitPhysicalRetirementBlocked(_events, prepared->Owner);
        }
        return;
    }
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto found =
            _lifecycle->UnloadCandidates.find(retirementToken);
        if (prepared->Status->load(std::memory_order_acquire) !=
            ModuleUnloadState::Retired) {
            prepared->RetirementClaimed = false;
            return;
        }
        if (found != _lifecycle->UnloadCandidates.end() &&
            found->second == prepared) {
            _lifecycle->UnloadCandidates.erase(found);
        }
    }
    candidate._state.reset();
    candidate._lifetimeGate.reset();
    candidate._retirementToken = 0;
}

void ModuleManager::CancelUnload(ModuleUnloadCandidate& candidate) noexcept {
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto prepared =
            std::static_pointer_cast<Lifecycle::PreparedUnload>(
                candidate._state);
        const auto found = _lifecycle->UnloadCandidates.find(
            candidate._retirementToken);
        if (prepared == nullptr ||
            found == _lifecycle->UnloadCandidates.end() ||
            found->second != prepared ||
            candidate.State() != ModuleUnloadState::Prepared) {
            return;
        }
        _lifecycle->CancelPreparedUnload(prepared);
    }
    candidate._state.reset();
    candidate._status.reset();
    candidate._lifetimeGate.reset();
    candidate._retirementToken = 0;
}

Result<ModuleChangeCandidate> ModuleManager::PrepareReload(
    ModuleHandle handle) {
    // On exception the mutex must leave scope before a live result can cancel.
    ModuleChangeCandidate result;
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (_lifecycle->NextRetirementToken == 0 ||
        (_lifecycle->GetRecord(handle) != nullptr &&
         _lifecycle->GetRecord(handle)->NextChangeGeneration == 0)) {
        return Result<ModuleChangeCandidate>::Failure(
            "module.lifecycle_identity_exhausted",
            "Module reload identity space is exhausted.");
    }
    std::shared_ptr<Lifecycle::PreparedChange> superseded;
    if (auto* record = _lifecycle->GetRecord(handle);
        record != nullptr && record->Pending != nullptr) {
        if (record->Pending->Preflighted || record->Pending->ResourcePreparationInProgress ||
            (Get(handle) != nullptr &&
             Get(handle)->State == ModuleState::Draining)) {
            return Result<ModuleChangeCandidate>::Failure(
                "module.reload_publication_locked",
                "A preflighted module generation cannot be superseded before publication or cancellation.");
        }
        superseded = record->Pending;
        if (_lifecycle->DetachPrepared(
                superseded, ModuleChangeState::Superseded)) {
            lock.unlock();
            if (superseded->Rollback(_lifecycle.get(), false)) {
                _lifecycle->FinalizeRolledBack(superseded);
            }
            lock.lock();
        }
    }
    std::shared_ptr<Lifecycle::PreparedChange> state;
    bool residentRegistered = false;
    bool reloadRegistered = false;
    try {
        auto prepared = _lifecycle->PrepareChangeUnlocked(handle);
        if (!prepared) {
            return Result<ModuleChangeCandidate>::Failure(prepared.GetError());
        }
        state = std::move(prepared).Value();
        state->RetirementToken = _lifecycle->AllocateRetirementToken();
        auto* record = _lifecycle->GetRecord(handle);
        if (record == nullptr || ShouldFailCandidateRegistration("reload")) {
            throw std::bad_alloc();
        }
        residentRegistered = record->Residents.emplace(
            state->CandidateOwner.CodeGeneration,
            Lifecycle::ResidentGeneration{
                state->Candidate,
                state->GenerationLifetime,
                state->Descriptor,
                {},
                state->Capabilities,
                state->Descriptor == nullptr
                    ? ModuleGenerationPolicy::MultiGeneration
                    : state->Descriptor->GenerationPolicy,
                ModuleGenerationResidenceState::Candidate,
            }).second;
        if (!residentRegistered ||
            !_lifecycle->ReloadCandidates.emplace(
                state->RetirementToken, state).second) {
            throw std::bad_alloc();
        }
        reloadRegistered = true;
        auto codeAnchor = std::make_shared<Lifecycle::LeaseAnchor>(
            state->Candidate,
            state->GenerationLifetime,
            _lifetimeGate);
        std::shared_ptr<const void> codeLifetime(
            codeAnchor, static_cast<const void*>(codeAnchor.get()));
        result._lifetimeGate = _lifetimeGate;
        result._retirementToken = state->RetirementToken;
        result._module = state->Module;
        result._previous = state->PreviousOwner;
        result._candidate = state->CandidateOwner;
        result._requestGeneration = state->RequestGeneration;
        result._capabilityRevision =
            state->Capabilities == nullptr ||
                    state->Capabilities->Revision == 0
                ? 0
                : state->Capabilities->Revision - 1;
        result._resources = state->Candidate->ResourceHost.Api;
        result._codeLifetime = std::move(codeLifetime);
        result._descriptor = state->Descriptor;
        result._status = state->Status;
        result._state = state;
        if (state->SourceTemplate) {
            auto bound = service::ModuleSourcePreparation::BindRootLifetime(
                state->SourceTemplate, result._codeLifetime);
            if (!bound) {
                const auto error = bound.GetError();
                lock.unlock();
                CancelReload(result);
                return Result<ModuleChangeCandidate>::Failure(error);
            }
            result._source = std::move(bound).Value();
        }
        result._requiresInstanceStateMigration =
            state->Previous->Api.CaptureInstance != nullptr;
        if (state->Resources != nullptr) {
            state->ResourcePreparationInProgress = true;
            lock.unlock();
            auto codecs = state->Resources->PrepareCodecs(ResourceCodeOwnerForCandidate(result));
            lock.lock();
            state->ResourcePreparationInProgress = false;
            if (!codecs || state->Status->load(std::memory_order_acquire) != ModuleChangeState::Prepared) {
                lock.unlock();
                CancelReload(result);
                // Cancellation may already have detached this candidate while
                // its codec callback ran. Now that preparation has exited,
                // the normal retirement owner can finish that deferred Abort.
                DrainCommittedRetirements(handle);
                return Result<ModuleChangeCandidate>::Failure(
                    codecs ? "module.reload_candidate_superseded" : codecs.GetError().Code(),
                    codecs ? "Module candidate changed while codecs were prepared." : codecs.GetError().Message());
            }
        }
        return Result<ModuleChangeCandidate>::Success(std::move(result));
    } catch (...) {
        if (!lock.owns_lock()) lock.lock();
        if (state != nullptr) state->ResourcePreparationInProgress = false;
        const bool detached = _lifecycle->DetachPrepared(
            state, ModuleChangeState::Cancelled);
        // Neither map became externally visible while this lock was held.
        // Remove a partial resident registration before unlocked rollback.
        if (!reloadRegistered && residentRegistered) {
            if (auto* record = _lifecycle->GetRecord(handle); record != nullptr)
                record->Residents.erase(state->CandidateOwner.CodeGeneration);
        }
        lock.unlock();
        // Drop the provisional external pin before checking rollback readiness.
        // Detach has already sealed a Prepared result against destructor reentry.
        result = {};
        const bool cancelled = state && state->Status &&
            (state->Status->load(std::memory_order_acquire) == ModuleChangeState::Cancelled ||
             state->Status->load(std::memory_order_acquire) == ModuleChangeState::Superseded);
        if (state != nullptr && (detached || cancelled)) {
            if (state->Rollback(reloadRegistered ? _lifecycle.get() : nullptr, false)) {
                _lifecycle->FinalizeRolledBack(state);
            } else if (reloadRegistered) {
                // Its original control owner can resume Destroy after a callback
                // returns; the process fallback only continues physical phases.
                _lifetimeGate->RequestLifecycleWork();
            } else {
                static_cast<void>(
                    Lifecycle::PreparedChange::RetainBlockedRollback(state));
            }
        }
        return Result<ModuleChangeCandidate>::Failure(
            "module.reload_candidate_allocation_failed",
            "ModuleManager could not allocate the reload ownership record.");
    }
}

Result<void> ModuleManager::PreflightReload(
    ModuleChangeCandidate& candidate) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto prepared = std::static_pointer_cast<Lifecycle::PreparedChange>(
        candidate._state);
    if (prepared == nullptr || !candidate.IsValid() ||
        prepared->Module != candidate._module ||
        prepared->RequestGeneration != candidate._requestGeneration) {
        return Result<void>::Failure(
            "module.reload_candidate_invalid",
            "Only a live prepared module change can be preflighted.");
    }
    auto* record = _lifecycle->GetRecord(prepared->Module);
    const auto pending = record == nullptr
                             ? std::shared_ptr<Lifecycle::PreparedChange>{}
                             : record->Pending;
    if (record == nullptr || pending != prepared ||
        record->Current != prepared->Previous) {
        const bool detached = _lifecycle->DetachPrepared(
            prepared, ModuleChangeState::Superseded);
        lock.unlock();
        if (detached && prepared->Rollback(_lifecycle.get(), false)) {
            _lifecycle->FinalizeRolledBack(prepared);
        }
        return Result<void>::Failure(
            "module.reload_candidate_superseded",
            "The active module generation changed after this candidate was prepared.");
    }
    if (CapabilityRevision() != candidate._capabilityRevision) {
        const bool detached = _lifecycle->DetachPrepared(
            prepared, ModuleChangeState::Superseded);
        lock.unlock();
        if (detached && prepared->Rollback(_lifecycle.get(), false)) {
            _lifecycle->FinalizeRolledBack(prepared);
        }
        return Result<void>::Failure(
            "module.capability_baseline_changed",
            "The capability registry changed before module preflight.");
    }
    if (prepared->Preflighted) return Result<void>::Success();
    auto* module = Get(prepared->Module);
    const auto expectedState = prepared->PreflightStarted
                                   ? ModuleState::Draining
                                   : ModuleState::Active;
    if (module == nullptr || module->State != expectedState ||
        module->CodeGeneration !=
            prepared->PreviousOwner.CodeGeneration) {
        const bool detached = _lifecycle->DetachPrepared(
            prepared, ModuleChangeState::Superseded);
        lock.unlock();
        if (detached && prepared->Rollback(_lifecycle.get(), false)) {
            _lifecycle->FinalizeRolledBack(prepared);
        }
        return Result<void>::Failure(
            "module.reload_candidate_superseded",
            "The active module generation changed before candidate preflight.");
    }
    if (!prepared->PreflightStarted) {
        if (!_lifecycle->TryAcquirePreparedAdmission(prepared->PreflightStarted)) {
            return Result<void>::Failure(
                "module.publication_gate_busy",
                "Another module publication already owns the lease gate.");
        }
        ScopeExit releaseFailedAdmission([&]() noexcept {
            _lifecycle->ReleasePreparedAdmission(*prepared);
        });
        if (prepared->Resources != nullptr) {
            auto resources = prepared->Resources->Preflight();
            if (!resources) {
                return resources;
            }
        }
        module->State = ModuleState::Draining;
        releaseFailedAdmission.Release();
    }
    if (candidate.RequiresInstanceStateMigration() &&
        module->Lifetime != nullptr &&
        module->Lifetime->ExternalLeases.load(
            std::memory_order_acquire) != 0) {
        return Result<void>::Failure(
            "module.generation_busy",
            "Module instance-state capture is waiting for generation and capability leases to drain.");
    }
    prepared->Preflighted = true;
    return Result<void>::Success();
}

Result<std::size_t> ModuleManager::MigratePreparedState(
    ModuleChangeCandidate& candidate,
    std::size_t maximumBytes, std::size_t maximumTotalBytes) {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto prepared = std::static_pointer_cast<Lifecycle::PreparedChange>(
        candidate._state);
    auto* record = prepared == nullptr
                       ? nullptr
                       : _lifecycle->GetRecord(prepared->Module);
    auto* module = prepared == nullptr ? nullptr : Get(prepared->Module);
    if (prepared == nullptr || !candidate.IsValid() || record == nullptr ||
        module == nullptr || record->Pending != prepared ||
        record->Current != prepared->Previous || !prepared->Preflighted ||
        module->State != ModuleState::Draining) {
        return Result<std::size_t>::Failure(
            "module.instance_state_migration_invalid",
            "Only the preflighted current module candidate can migrate instance state.");
    }
    if (prepared->MigrationComplete) {
        return Result<std::size_t>::Success(prepared->MigratedStateBytes);
    }
    if (prepared->MigrationInProgress) {
        return Result<std::size_t>::Failure(
            "module.instance_state_migration_busy",
            "The module instance-state migration callback is already running.");
    }
    if (module->Lifetime != nullptr &&
        module->Lifetime->ExternalLeases.load(
            std::memory_order_acquire) != 0) {
        return Result<std::size_t>::Failure(
            "module.generation_busy",
            "Module instance-state capture is waiting for generation and capability leases to drain.");
    }
    prepared->MigrationInProgress = true;
    ScopeExit migrationReturned([&]() noexcept {
        if (!lock.owns_lock()) lock.lock();
        prepared->MigrationInProgress = false;
        if (prepared->Status &&
            (prepared->Status->load(std::memory_order_acquire) == ModuleChangeState::Cancelled ||
             prepared->Status->load(std::memory_order_acquire) == ModuleChangeState::Superseded))
            _lifecycle->ReleasePreparedAdmission(*prepared);
        lock.unlock();
        _lifetimeGate->RequestLifecycleWork();
    });
    const auto previous = prepared->Previous;
    const auto replacement = prepared->Candidate;
    lock.unlock();

    auto state = CaptureModuleInstanceState(previous->Api, maximumBytes, maximumTotalBytes);
    Result<void> restored = Result<void>::Success();
    if (state) {
        restored = RestoreModuleInstanceState(replacement->Api, state.Value());
    }

    lock.lock();
    prepared->MigrationInProgress = false;
    // The return guard also signals after the local generation holders leave
    // scope, including a cancelled migration that still blocked rollback here.
    record = _lifecycle->GetRecord(prepared->Module);
    const bool stillCurrent =
        prepared->Status != nullptr &&
        prepared->Status->load(std::memory_order_acquire) ==
            ModuleChangeState::Prepared &&
        record != nullptr && record->Pending == prepared &&
        record->Current == prepared->Previous;
    const bool rollbackDeferred = prepared->MigrationRollbackDeferred;
    prepared->MigrationRollbackDeferred = false;
    if (!stillCurrent) {
        _lifecycle->ReleasePreparedAdmission(*prepared);
        lock.unlock();
        if (rollbackDeferred && prepared->Rollback(_lifecycle.get(), false)) {
            _lifecycle->FinalizeRolledBack(prepared);
        }
        return Result<std::size_t>::Failure(
            "module.instance_state_migration_superseded",
            "The module candidate was cancelled while instance-state migration was running.");
    }
    if (!state) {
        return Result<std::size_t>::Failure(state.GetError());
    }
    if (!restored) {
        return Result<std::size_t>::Failure(restored.GetError());
    }
    prepared->MigratedStateBytes = state.Value().size();
    prepared->MigrationComplete = true;
    return Result<std::size_t>::Success(prepared->MigratedStateBytes);
}

bool ModuleManager::CommitReload(
    ModuleChangeCandidate& candidate) noexcept {
    candidate._lastCommitStatus = ModuleReloadCommitStatus::Invalid;
    const auto prepared = std::static_pointer_cast<Lifecycle::PreparedChange>(
        candidate._state);
    const auto registered = _lifecycle->ReloadCandidates.find(
        candidate._retirementToken);
    if (prepared == nullptr || prepared->Status == nullptr ||
        registered == _lifecycle->ReloadCandidates.end() ||
        registered->second != prepared ||
        prepared->RetirementToken != candidate._retirementToken ||
        prepared->Status->load(std::memory_order_acquire) !=
            ModuleChangeState::Prepared ||
        !prepared->Preflighted ||
        !prepared->MigrationComplete ||
        CapabilityRevision() != candidate._capabilityRevision) {
        return false;
    }
    auto* record = _lifecycle->GetRecord(prepared->Module);
    auto* module = Get(prepared->Module);
    const auto pending = record == nullptr
                             ? std::shared_ptr<Lifecycle::PreparedChange>{}
                             : record->Pending;
    if (record == nullptr || module == nullptr || pending != prepared ||
        record->Current != prepared->Previous ||
        module->CodeGeneration !=
            prepared->PreviousOwner.CodeGeneration ||
        module->State != ModuleState::Draining) {
        return false;
    }
    const auto previousResident = record->Residents.find(
        prepared->PreviousOwner.CodeGeneration);
    const auto candidateResident = record->Residents.find(
        prepared->CandidateOwner.CodeGeneration);
    if (previousResident == record->Residents.end() ||
        candidateResident == record->Residents.end() ||
        previousResident->second.State !=
            ModuleGenerationResidenceState::Preferred ||
        candidateResident->second.State !=
            ModuleGenerationResidenceState::Candidate) {
        return false;
    }

    if (prepared->Resources != nullptr) {
        const auto resourceStatus =
            prepared->Resources->CommitAtEpochBoundary();
        if (resourceStatus != ResourceReloadCommitStatus::Committed) {
            candidate._lastCommitStatus =
                resourceStatus == ResourceReloadCommitStatus::Busy
                    ? ModuleReloadCommitStatus::Busy
                    : ModuleReloadCommitStatus::Invalid;
            return false;
        }
    }
    if (module->Descriptor.has_value()) {
        module->Descriptor = std::move(prepared->PublicationDescriptor);
        module->CodeGeneration = prepared->CandidateOwner.CodeGeneration;
        prepared->RetiredCapabilities =
            ExchangeCapabilitySnapshot(prepared->Capabilities);
    } else {
        module->CodeGeneration = prepared->CandidateOwner.CodeGeneration;
    }
    module->Lifetime = prepared->GenerationLifetime;
    module->State = ModuleState::Active;
    previousResident->second.State =
        ModuleGenerationResidenceState::Retiring;
    previousResident->second.SourceTemplate.reset();
    candidateResident->second.State =
        ModuleGenerationResidenceState::Preferred;
    candidateResident->second.SourceTemplate = std::move(prepared->SourceTemplate);
    record->Current = prepared->Candidate;
    record->LoadedStamp = prepared->Candidate->SourceStamp;
    // A watcher may already have observed a later source while this candidate
    // waited to publish. Keep that evidence and its original change identity.
    if (record->SourceChangeRevision == prepared->SourceChangeRevisionAtPrepare) {
        record->ObservedStamp = prepared->Candidate->SourceStamp;
        record->StableObservations = 2;
    }
    record->ReloadRequested = false;
    record->Pending.reset();
    prepared->Status->store(
        ModuleChangeState::Committed, std::memory_order_release);
    _lifecycle->ReleasePreparedAdmission(*prepared);
    candidate._lastCommitStatus = ModuleReloadCommitStatus::Committed;
    return true;
}

bool ModuleManager::RetireReload(
    ModuleChangeCandidate& candidate) noexcept {
    std::shared_ptr<ResourceReloadHostTransaction> codecResources;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto state = std::static_pointer_cast<Lifecycle::PreparedChange>(candidate._state);
        if (state && candidate.State() == ModuleChangeState::Committed) {
            if (state->RetirementClaimed) return false;
            codecResources = state->Resources;
        }
    }
    if (codecResources && !codecResources->RetireCodecVersions()) return false;
    std::shared_ptr<Lifecycle::PreparedChange> prepared;
    Lifecycle::ResidentMap::node_type retiredResident;
    const auto retirementToken = candidate._retirementToken;
    const auto retiredOwner = candidate.PreviousOwner();
    bool reportBusy = false;
    bool reportInvariant = false;
    bool alreadyRetired = false;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto state =
            std::static_pointer_cast<Lifecycle::PreparedChange>(
                candidate._state);
        const auto found = _lifecycle->ReloadCandidates.find(
            candidate._retirementToken);
        if (state != nullptr && state->Status != nullptr &&
            state->Status->load(std::memory_order_acquire) ==
                ModuleChangeState::Retired) {
            // The control-thread orphan drain may complete physical retirement
            // after the coordinator's first busy attempt.  The public
            // candidate still owns an acknowledgement handle and must be able
            // to finish idempotently without re-running retirement callbacks.
            alreadyRetired = true;
        } else if (state == nullptr ||
            found == _lifecycle->ReloadCandidates.end() ||
            found->second != state ||
            candidate.State() != ModuleChangeState::Committed ||
            state->RetirementClaimed) {
            return false;
        } else {
            auto* record = _lifecycle->GetRecord(state->Module);
            auto oldGeneration = record == nullptr
                                     ? nullptr
                                     : &record->Residents;
            const auto resident = oldGeneration == nullptr
                                      ? Lifecycle::ResidentMap::iterator{}
                                      : oldGeneration->find(
                                            state->PreviousOwner.CodeGeneration);
            const bool residentMissing =
                oldGeneration == nullptr || resident == oldGeneration->end();
            const auto externalLeases =
                residentMissing || resident->second.Lifetime == nullptr
                    ? 0
                    : resident->second.Lifetime->ExternalLeases.load(
                          std::memory_order_acquire);
            const auto strongReferences = state->Previous == nullptr
                                              ? 0
                                              : state->Previous.use_count();
            // The committed transaction and resident registry own the two
            // baseline references. Any additional holder belongs to an
            // execution view, World pin, Definition/Capability consumer, or
            // another generation-sensitive snapshot and must drain first.
            if (residentMissing) {
                reportInvariant = !state->RetirementInvariantReported;
                state->RetirementInvariantReported = true;
            } else if (externalLeases != 0 || strongReferences > 2) {
                reportBusy = !state->RetirementBusyReported;
                state->RetirementBusyReported = true;
            } else {
                state->RetirementClaimed = true;
                prepared = state;
            }
        }
    }
    if (alreadyRetired) {
        candidate._state.reset();
        candidate._source.reset();
        candidate._codeLifetime.reset();
        candidate._lifetimeGate.reset();
        candidate._retirementToken = 0;
        return true;
    }
    if (prepared == nullptr) {
        if (reportBusy || reportInvariant) {
            EmitGenerationRetirementBlocked(
                _events, candidate.PreviousOwner(), reportInvariant);
        }
        return false;
    }
    if (!_lifecycle->RetireCommittedReload(prepared)) {
        bool reportBlocked = false;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            prepared->RetirementClaimed = false;
            reportBlocked = !prepared->PhysicalRetirementBlockedReported;
            prepared->PhysicalRetirementBlockedReported = true;
        }
        if (reportBlocked) {
            EmitPhysicalRetirementBlocked(_events, prepared->PreviousOwner);
        }
        return false;
    }
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto found =
            _lifecycle->ReloadCandidates.find(retirementToken);
        if (prepared->Status->load(std::memory_order_acquire) !=
            ModuleChangeState::Retired) {
            prepared->RetirementClaimed = false;
            return false;
        }
        if (found != _lifecycle->ReloadCandidates.end() &&
            found->second == prepared) {
            _lifecycle->ReloadCandidates.erase(found);
        }
        if (auto* record = _lifecycle->GetRecord(prepared->Module);
            record != nullptr) {
            retiredResident = record->Residents.extract(
                prepared->PreviousOwner.CodeGeneration);
        }
    }
    candidate._state.reset();
    candidate._source.reset();
    candidate._codeLifetime.reset();
    candidate._lifetimeGate.reset();
    candidate._retirementToken = 0;
    retiredResident = {};
    EmitGenerationRetired(_events, retiredOwner);
    return true;
}

void ModuleManager::CancelReload(
    ModuleChangeCandidate& candidate) noexcept {
    std::shared_ptr<Lifecycle::PreparedChange> prepared;
    bool rollbackNow = false;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        prepared =
            std::static_pointer_cast<Lifecycle::PreparedChange>(
                candidate._state);
        const auto found = _lifecycle->ReloadCandidates.find(
            candidate._retirementToken);
        if (prepared == nullptr ||
            found == _lifecycle->ReloadCandidates.end() ||
            found->second != prepared ||
            candidate.State() != ModuleChangeState::Prepared) {
            return;
        }
        const bool detached = _lifecycle->DetachPrepared(
            prepared, ModuleChangeState::Cancelled);
        if (detached && (prepared->MigrationInProgress || prepared->ResourcePreparationInProgress)) {
            prepared->MigrationRollbackDeferred = true;
        }
        rollbackNow = detached && !prepared->MigrationInProgress && !prepared->ResourcePreparationInProgress;
        if (rollbackNow) prepared->RetirementClaimed = true;
    }
    candidate._state.reset();
    candidate._source.reset();
    candidate._codeLifetime.reset();
    candidate._lifetimeGate.reset();
    candidate._retirementToken = 0;
    if (rollbackNow) {
        if (prepared->Rollback(_lifecycle.get(), true)) {
            _lifecycle->FinalizeRolledBack(prepared);
        } else {
            if (_lifetimeGate != nullptr) {
                _lifetimeGate->RequestLifecycleWork();
            }
        }
    }
}

void ModuleManager::DrainCommittedRetirements(ModuleHandle onlyModule) noexcept {
    if (!onlyModule.IsValid()) _lifetimeGate->WorkReady.store(false, std::memory_order_release);
    std::array<std::uint64_t, RetainedModuleCleanupRegistry::Capacity> codecAttempts{};
    std::size_t codecAttemptCount = 0;
    bool codecRetry = false;
    while (codecAttemptCount < codecAttempts.size()) {
        std::shared_ptr<ResourceReloadHostTransaction> resources;
        std::shared_ptr<Lifecycle::PreparedChange> selected;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            for (const auto& [token, state] : _lifecycle->ReloadCandidates) {
                if (!state || state->RetirementClaimed || state->CodecRetirementDrained || !state->Status ||
                    std::find(codecAttempts.begin(), codecAttempts.begin() + codecAttemptCount, token) !=
                        codecAttempts.begin() + codecAttemptCount ||
                    (onlyModule.IsValid() && state->Module != onlyModule) ||
                    state->Status->load(std::memory_order_acquire) != ModuleChangeState::Committed) continue;
                codecAttempts[codecAttemptCount++] = token;
                state->CodecRetirementDrained = true;
                resources = state->Resources;
                selected = state;
                break;
            }
        }
        if (!selected) break;
        if (resources && !resources->RetireCodecVersions()) {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            selected->CodecRetirementDrained = false;
            codecRetry = true;
        }
    }
    if (codecRetry) _lifetimeGate->RequestLifecycleWork();
    if (!onlyModule.IsValid()) {
        if (auto* registry = ProcessRetainedModuleCleanupRegistry(); registry != nullptr) {
            registry->Pump();
        }
    }
    // Every admitted DSO owns one of these bounded process cleanup slots.
    // A returned blocker is attempted at most once in this pass, without
    // allocating or keeping a claimed candidate across calls.
    std::array<std::uint64_t, RetainedModuleCleanupRegistry::Capacity> attempted{};
    std::size_t attemptedCount = 0;
    const auto wasAttempted = [&](std::uint64_t token) {
        return std::find(attempted.begin(), attempted.begin() + attemptedCount, token) !=
               attempted.begin() + attemptedCount;
    };
    while (attemptedCount < attempted.size()) {
        std::shared_ptr<Lifecycle::PreparedChange> rollback;
        std::shared_ptr<Lifecycle::PreparedChange> reload;
        std::shared_ptr<Lifecycle::PreparedUnload> unload;
        Lifecycle::ResidentMap::node_type retiredResident;
        std::uint64_t retirementToken = 0;
        ModuleGenerationOwner blockedOwner;
        bool reportBusy = false;
        bool reportInvariant = false;
        {
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            for (const auto& [token, cancelled] : _lifecycle->ReloadCandidates) {
                if (cancelled == nullptr || wasAttempted(token) ||
                    (onlyModule.IsValid() && cancelled->Module != onlyModule) ||
                    cancelled->Status == nullptr || cancelled->RetirementClaimed) {
                    continue;
                }
                const auto state = cancelled->Status->load(std::memory_order_acquire);
                if (state != ModuleChangeState::Cancelled && state != ModuleChangeState::Superseded) {
                    continue;
                }
                if (auto* record = _lifecycle->GetRecord(cancelled->Module);
                    record != nullptr && record->Pending == cancelled) {
                    record->Pending.reset();
                }
                _lifecycle->ReleasePreparedAdmission(*cancelled);
                if (cancelled->MigrationInProgress || cancelled->ResourcePreparationInProgress) {
                    cancelled->MigrationRollbackDeferred = true;
                    // Its callback still owns this candidate, but unrelated
                    // cancellations can already be ready for physical cleanup.
                    continue;
                }
                rollback = cancelled;
                rollback->RetirementClaimed = true;
                retirementToken = token;
                break;
            }
            for (const auto& [token, candidate] :
                 _lifecycle->ReloadCandidates) {
                if (rollback != nullptr) break;
                if (candidate == nullptr || candidate->Status == nullptr ||
                    wasAttempted(token) ||
                    (onlyModule.IsValid() && candidate->Module != onlyModule) ||
                    candidate->RetirementClaimed ||
                    candidate->Status->load(std::memory_order_acquire) !=
                        ModuleChangeState::Committed) {
                    continue;
                }
                if (auto* record = _lifecycle->GetRecord(candidate->Module);
                    record != nullptr) {
                    const auto resident = record->Residents.find(
                        candidate->PreviousOwner.CodeGeneration);
                    const auto externalLeases =
                        resident == record->Residents.end() ||
                                resident->second.Lifetime == nullptr
                            ? 0
                            : resident->second.Lifetime->ExternalLeases.load(
                                  std::memory_order_acquire);
                    const auto strongReferences =
                        candidate->Previous == nullptr
                            ? 0
                            : candidate->Previous.use_count();
                    if (resident == record->Residents.end()) {
                        if (!reportBusy && !reportInvariant &&
                            !candidate->RetirementInvariantReported) {
                            blockedOwner = candidate->PreviousOwner;
                            reportInvariant = true;
                            candidate->RetirementInvariantReported = true;
                        }
                        continue;
                    } else if (externalLeases != 0 || strongReferences > 2) {
                        if (!reportBusy && !reportInvariant &&
                            !candidate->RetirementBusyReported) {
                            blockedOwner = candidate->PreviousOwner;
                            reportBusy = true;
                            candidate->RetirementBusyReported = true;
                        }
                        continue;
                    }
                } else {
                    if (!reportBusy && !reportInvariant &&
                        !candidate->RetirementInvariantReported) {
                        blockedOwner = candidate->PreviousOwner;
                        reportInvariant = true;
                        candidate->RetirementInvariantReported = true;
                    }
                    continue;
                }
                candidate->RetirementClaimed = true;
                reload = candidate;
                retirementToken = token;
                break;
            }
            if (rollback == nullptr && reload == nullptr) {
                const auto unloadEntry = std::find_if(
                    _lifecycle->UnloadCandidates.begin(),
                    _lifecycle->UnloadCandidates.end(),
                    [&](const auto& entry) {
                        return entry.second != nullptr &&
                               !wasAttempted(entry.first) &&
                               (!onlyModule.IsValid() || entry.second->Owner.Module == onlyModule) &&
                               entry.second->Status != nullptr &&
                               !entry.second->RetirementClaimed &&
                               entry.second->Status->load(
                                   std::memory_order_acquire) ==
                                   ModuleUnloadState::Committed;
                    });
                if (unloadEntry != _lifecycle->UnloadCandidates.end()) {
                    unload = unloadEntry->second;
                    unload->RetirementClaimed = true;
                    retirementToken = unloadEntry->first;
                }
            }
        }
        if (reportBusy || reportInvariant) {
            EmitGenerationRetirementBlocked(
                _events, blockedOwner, reportInvariant);
        }
        if (rollback != nullptr || reload != nullptr || unload != nullptr) {
            attempted[attemptedCount++] = retirementToken;
        }
        if (rollback != nullptr) {
            if (!rollback->Rollback(_lifecycle.get(), true)) {
                continue;
            }
            _lifecycle->FinalizeRolledBack(rollback);
            continue;
        }
        if (reload != nullptr) {
            const auto retiredOwner = reload->PreviousOwner;
            if (!_lifecycle->RetireCommittedReload(reload)) {
                bool reportBlocked = false;
                {
                    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
                    reload->RetirementClaimed = false;
                    reportBlocked =
                        !reload->PhysicalRetirementBlockedReported;
                    reload->PhysicalRetirementBlockedReported = true;
                }
                if (reportBlocked) {
                    EmitPhysicalRetirementBlocked(
                        _events, reload->PreviousOwner);
                }
                continue;
            }
            {
                auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
                const auto found =
                    _lifecycle->ReloadCandidates.find(retirementToken);
                if (reload->Status->load(std::memory_order_acquire) !=
                    ModuleChangeState::Retired) {
                    reload->RetirementClaimed = false;
                    return;
                }
                if (found != _lifecycle->ReloadCandidates.end() &&
                    found->second == reload) {
                    _lifecycle->ReloadCandidates.erase(found);
                }
                if (auto* record = _lifecycle->GetRecord(reload->Module);
                    record != nullptr) {
                    retiredResident = record->Residents.extract(
                        reload->PreviousOwner.CodeGeneration);
                }
            }
            reload.reset();
            retiredResident = {};
            EmitGenerationRetired(_events, retiredOwner);
            continue;
        }
        if (unload != nullptr) {
            if (!_lifecycle->RetireCommittedUnload(unload)) {
                bool reportBlocked = false;
                {
                    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
                    unload->RetirementClaimed = false;
                    reportBlocked =
                        !unload->PhysicalRetirementBlockedReported;
                    unload->PhysicalRetirementBlockedReported = true;
                }
                if (reportBlocked) {
                    EmitPhysicalRetirementBlocked(_events, unload->Owner);
                }
                continue;
            }
            auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
            const auto found =
                _lifecycle->UnloadCandidates.find(retirementToken);
            if (unload->Status->load(std::memory_order_acquire) !=
                ModuleUnloadState::Retired) {
                unload->RetirementClaimed = false;
                return;
            }
            if (found != _lifecycle->UnloadCandidates.end() &&
                found->second == unload) {
                _lifecycle->UnloadCandidates.erase(found);
            }
            continue;
        }
        return;
    }
}

Result<bool> ModuleManager::PollForChanges(
    ModuleHandle handle) {
    auto observed = PollSourceChange(handle);
    if (!observed) return Result<bool>::Failure(observed.GetError());
    return Result<bool>::Success(observed.Value().ReloadRequested);
}

Result<ModuleSourceChangeObservation> ModuleManager::PollSourceChange(
    ModuleHandle handle) try {
    using Output = Result<ModuleSourceChangeObservation>;
    std::filesystem::path source;
    FileStamp previous;
    std::uint64_t generation = 0, attempt = 0;
    bool audit = false;
    {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        auto* record = _lifecycle->GetRecord(handle);
        if (!record || !record->Current) return Output::Failure("module.invalid_handle", "Cannot poll an inactive module.");
        if (!record->Registration.WatchSource) return Output::Success({});
        source = record->Registration.SourceLibrary;
        previous = record->ObservedStamp;
        generation = record->Current->CodeGeneration;
        if (record->SourceObservation == UINT64_MAX) return Output::Failure(
            "module.source_observation_exhausted", "Source observation identity is exhausted.");
        attempt = ++record->SourceObservation;
        audit = std::chrono::steady_clock::now() - record->LastSourceAudit >= std::chrono::seconds(2);
    }
    ObserveSourceForTest(handle, module_manager_test::SourceObservationStage::Captured);
    auto observed = ReadFileStamp(source, false);
    bool hashed = false;
    if (observed) {
        if (audit || !observed.Value().SameMetadata(previous)) {
            observed = ReadFileStamp(source);
            hashed = bool(observed);
            if (hashed) ObserveSourceForTest(handle, module_manager_test::SourceObservationStage::Hashed);
        } else observed.Value().Content = previous.Content;
    }
    ObserveSourceForTest(handle, module_manager_test::SourceObservationStage::Read);
    PublicationVisibilityGuard visibility(_publicationVisibility);
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = _lifecycle->GetRecord(handle);
    if (!record || !record->Current || record->Current->CodeGeneration != generation ||
        record->SourceObservation != attempt) return Output::Success({});
    if (!observed) {
        EmitFailure(_events, observed.GetError().Code(), observed.GetError().Message(), {handle, generation});
        return Output::Failure(observed.GetError());
    }
    if (hashed) record->LastSourceAudit = std::chrono::steady_clock::now();
    auto applied = _lifecycle->ApplySourceObservation(handle, observed.Value());
    if (!applied) return Output::Failure(applied.GetError());
    return Output::Success({record->SourceChangeRevision, applied.Value()});
} catch (...) {
    return Result<ModuleSourceChangeObservation>::Failure("module.source_observation_failed", "Could not prepare bounded module source observation.");
}

Result<BudgetReservation> ModuleManager::ReserveLifecycleScratch(std::uint64_t bytes) const {
    if (!_lifecycle->Budget) return Result<BudgetReservation>::Success({}); // Native in-process fixture owners may have no ledger.
    auto reservation = _lifecycle->Budget->Reserve({BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, bytes, 1, {MakeTypeId("tye.module.lifecycle_scratch"), 1, 1}});
    if (!reservation) return Result<BudgetReservation>::Failure(reservation.GetError());
    auto committed = reservation.Value().Commit();
    if (!committed) return Result<BudgetReservation>::Failure(committed.GetError());
    return reservation;
}

std::size_t ModuleManager::PollForChanges() {
    Result<BudgetReservation> scratch = Result<BudgetReservation>::Success({});
    std::vector<ModuleHandle> handles;
    {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        if (_lifecycle->Records.size() > UINT64_MAX / sizeof(ModuleHandle)) return 0;
        scratch = ReserveLifecycleScratch(_lifecycle->Records.size() * sizeof(ModuleHandle));
        if (!scratch) return 0;
        handles.reserve(_lifecycle->Records.size());
        for (const auto& [handle, record] : _lifecycle->Records)
            if (record.Registration.WatchSource) handles.push_back(handle);
    }
    std::size_t requested = 0;
    for (const auto handle : handles) {
        const auto result = PollForChanges(handle);
        if (result && result.Value()) {
            ++requested;
        }
    }
    return requested;
}

Result<ModuleLease> ModuleManager::Acquire(
    ModuleHandle handle) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleLease>::Failure(
            "module.generation_draining",
            "Module publication temporarily closed the generation lease gate.");
    }
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleLease>::Failure(
            "module.generation_draining",
            "Module publication temporarily closed the generation lease gate.");
    }
    const auto* module = Get(handle);
    if (module == nullptr || module->State != ModuleState::Active ||
        module->Lifetime == nullptr) {
        return Result<ModuleLease>::Failure(
            "module.invalid_handle",
            "Cannot acquire an inactive code generation.");
    }

    const auto* record = _lifecycle->GetRecord(handle);
    const auto current = record == nullptr
                             ? std::shared_ptr<Lifecycle::LoadedGeneration>{}
                             : record->Current;
    auto leaseToken = std::make_shared<Lifecycle::LeaseAnchor>(
        current, module->Lifetime, _lifetimeGate);
    std::shared_ptr<const void> lifetime(
        leaseToken, static_cast<const void*>(leaseToken.get()));
    return Result<ModuleLease>::Success(
        ModuleLease(
            std::move(lifetime),
            current == nullptr ? nullptr : current->Metadata,
            current == nullptr ? nullptr : current->Api.Instance,
            handle,
            current == nullptr ? 0 : current->Api.BuildId,
            module->CodeGeneration));
}

Result<ModuleGenerationLease> ModuleManager::AcquireGeneration(
    ModuleHandle handle) const {
    return Acquire(handle);
}

ResourceCodeOwnerTicket ModuleManager::ResourceCodeOwner(
    ModuleGenerationOwner owner) const noexcept {
    return ResourceCodeOwnerTicket{
        _lifetimeGate, owner,
        [](const std::shared_ptr<void>& state, ModuleGenerationOwner requested,
           ResourceCodeUse use, const std::weak_ptr<void>& candidateAdmission) -> Result<std::shared_ptr<const void>> {
            using Outcome = Result<std::shared_ptr<const void>>;
            if (use != ResourceCodeUse::Snapshot && use != ResourceCodeUse::Object &&
                use != ResourceCodeUse::Callback) {
                return Outcome::Failure("resource.codec_use_invalid", "Unknown codec lifetime use.");
            }
            auto gate = std::static_pointer_cast<ModuleManagerLifetimeGate>(state);
            ModuleManager* manager = nullptr;
            {
                std::lock_guard gateLock(gate->Mutex);
                manager = gate->Owner;
                if (manager) ++gate->ActiveOwnerCalls;
            }
            if (!manager) {
                return Outcome::Failure("resource.codec_owner_unavailable", "Codec admission is closed.");
            }
            ScopeExit ownerCall([&]() noexcept {
                {
                    std::lock_guard gateLock(gate->Mutex);
                    --gate->ActiveOwnerCalls;
                }
                gate->WakeDrained.notify_all();
            });
            // Never wait for publication while holding the lifetime-gate lock:
            // final pin release may need that lock to signal lifecycle work.
            const auto publication = manager->_publicationVisibility;
            PublicationVisibilityGuard visibility(publication, std::try_to_lock);
            if (!visibility.OwnsLock())
                return Outcome::Failure("resource.codec_owner_busy", "Codec publication is in progress.");
            auto lifecycleLock = LockModuleMutex(manager->_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle, true);
            if (!lifecycleLock.owns_lock())
                return Outcome::Failure("resource.codec_owner_busy", "Codec lifecycle admission is busy.");
            const auto* module = manager->Get(requested.Module);
            const auto* record = manager->_lifecycle->GetRecord(requested.Module);
            if (!manager->_leaseGateOpen.load(std::memory_order_acquire) || !module || !record ||
                module->State != ModuleState::Active) {
                return Outcome::Failure("resource.codec_owner_unavailable", "Codec generation is not admitting work.");
            }
            const auto resident = record->Residents.find(requested.CodeGeneration);
            if (resident == record->Residents.end() || !resident->second.Generation ||
                !resident->second.Lifetime || resident->second.State == ModuleGenerationResidenceState::Retiring) {
                return Outcome::Failure("resource.codec_owner_unavailable", "Codec generation has retired or is absent.");
            }
            if (resident->second.State == ModuleGenerationResidenceState::Candidate) {
                const auto& pending = record->Pending;
                const auto authority = candidateAdmission.lock();
                if (!pending || authority.get() != pending.get() || pending->CandidateOwner != requested || pending->PreflightStarted ||
                    pending->RetirementClaimed || !pending->Status ||
                    pending->Status->load(std::memory_order_acquire) != ModuleChangeState::Prepared) {
                    return Outcome::Failure("resource.codec_owner_unavailable", "Codec candidate admission is closed.");
                }
            } else if (record->Current != resident->second.Generation ||
                       module->CodeGeneration != requested.CodeGeneration) {
                return Outcome::Failure("resource.codec_owner_unavailable", "Codec owner is no longer preferred.");
            }
            try {
                auto pin = std::make_shared<Lifecycle::LeaseAnchor>(
                    resident->second.Generation, resident->second.Lifetime, gate,
                    use != ResourceCodeUse::Snapshot, true);
                return Outcome::Success(std::move(pin));
            } catch (...) {
                return Outcome::Failure("resource.codec_pin_allocation_failed", "Codec lifetime could not be reserved.");
            }
        }, {}};
}

ResourceCodeOwnerTicket ModuleManager::ResourceCodeOwnerForCandidate(
    const ModuleChangeCandidate& candidate) const noexcept {
    if (!candidate.IsValid() || candidate._lifetimeGate != _lifetimeGate) return {};
    auto ticket = ResourceCodeOwner(candidate.CandidateOwner());
    ticket.CandidateAdmission = candidate._state;
    return ticket;
}

Result<ModuleGenerationLease> ModuleManager::AcquireGeneration(
    ModuleGenerationOwner owner) const {
    return Acquire(owner);
}

Result<ModuleDefinitionLease> ModuleManager::AcquireDefinition(
    ModuleHandle handle) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleDefinitionLease>::Failure(
            "module.definition_unavailable",
            "Module publication temporarily closed the definition lease gate.");
    }
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleDefinitionLease>::Failure(
            "module.definition_unavailable",
            "Module publication temporarily closed the definition lease gate.");
    }
    const auto* module = Get(handle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (module == nullptr || module->State != ModuleState::Active ||
        record == nullptr || record->Current == nullptr ||
        !record->Current->ResourceHost || !module->Descriptor.has_value()) {
        return Result<ModuleDefinitionLease>::Failure(
            "module.definition_unavailable",
            "The active module generation has no installable definition.");
    }
    ModuleDefinitionLease result;
    const auto resident = record->Residents.find(record->Current->CodeGeneration);
    if (resident == record->Residents.end() || !resident->second.Descriptor)
        return Result<ModuleDefinitionLease>::Failure(
            "module.definition_unavailable", "The generation has no immutable resident definition.");
    result._owner = ModuleGenerationOwner{
        handle, record->Current->CodeGeneration};
    result._descriptor = resident->second.Descriptor;
    result._resources = record->Current->ResourceHost.Api;
    auto anchor = std::make_shared<Lifecycle::LeaseAnchor>(
        record->Current, module->Lifetime, _lifetimeGate,
        resident->second.SourceTemplate != nullptr);
    result._codeLifetime = std::shared_ptr<const void>(
        anchor, static_cast<const void*>(anchor.get()));
    if (resident->second.SourceTemplate) {
        auto bound = service::ModuleSourcePreparation::BindRootLifetime(
            resident->second.SourceTemplate, result._codeLifetime);
        if (!bound)
            return Result<ModuleDefinitionLease>::Failure(bound.GetError());
        result._source = std::move(bound).Value();
    }
    return Result<ModuleDefinitionLease>::Success(std::move(result));
}

Result<CapabilityLeaseData> ModuleManager::AcquireCapabilityData(
    const CapabilityRequirement& requirement) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "Module publication temporarily closed the capability lease gate.");
    }
    CapabilitySlot slot;
    const auto snapshot = std::atomic_load_explicit(
        &_capabilitySnapshot, std::memory_order_acquire);
    if (snapshot == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_unavailable",
            "No active module generation provides the requested capability.");
    }
    const auto found = snapshot->Slots.find(requirement.Capability);
    if (found == snapshot->Slots.end()) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_unavailable",
            "No active module generation provides the requested capability.");
    }
    slot = found->second;
    if (slot.Version < requirement.MinimumVersion ||
        slot.InterfaceSize < requirement.InterfaceSize ||
        slot.ContractHash != requirement.ContractHash ||
        slot.Interface == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_contract_mismatch",
            "The active capability does not satisfy the requested contract.");
    }

    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "Module publication closed the capability lease gate.");
    }
    const auto* module = Get(slot.Owner);
    const auto* record = _lifecycle->GetRecord(slot.Owner);
    if (module == nullptr || module->State != ModuleState::Active ||
        module->CodeGeneration != slot.CodeGeneration ||
        module->Lifetime == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "The capability slot no longer refers to an active code generation.");
    }
    auto anchor = std::make_shared<Lifecycle::LeaseAnchor>(
        record == nullptr ? nullptr : record->Current,
        module->Lifetime,
        _lifetimeGate);
    std::shared_ptr<const void> lifetime(
        anchor, static_cast<const void*>(anchor.get()));
    return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{
        std::move(lifetime),
        slot.Interface,
        ModuleGenerationOwner{slot.Owner, slot.CodeGeneration},
        slot.Version,
        slot.InterfaceSize,
        slot.ContractHash,
        slot.ContractRevision,
    });
}

Result<CapabilityLeaseData> ModuleManager::AcquireCapabilityDataForOwner(
    const CapabilityRequirement& requirement,
    ModuleGenerationOwner owner) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    if (!owner.IsValid()) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "A capability credential requires an exact provider generation.");
    }
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(owner.Module);
    if (record == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_not_provided_by_generation",
            "The command owner does not provide the requested capability.");
    }
    const auto resident = record->Residents.find(owner.CodeGeneration);
    if (resident == record->Residents.end() ||
        resident->second.Capabilities == nullptr ||
        resident->second.Generation == nullptr ||
        resident->second.Lifetime == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "The requested capability provider generation is not resident.");
    }
    // Existing credentials participate in the strong-reference eligibility
    // check. Once that check has claimed physical retirement, a late lookup
    // cannot create another holder. The original Destroy phase also stays
    // closed across a later resource/close/shadow retry after the claim ends.
    if (resident->second.Generation->DestroyStarted.load(std::memory_order_acquire) ||
        (resident->second.State == ModuleGenerationResidenceState::Retiring &&
         std::any_of(_lifecycle->ReloadCandidates.begin(), _lifecycle->ReloadCandidates.end(),
            [&](const auto& entry) {
                const auto& retiring = entry.second;
                return retiring != nullptr && retiring->RetirementClaimed &&
                    retiring->PreviousOwner == owner && retiring->Status != nullptr &&
                    retiring->Status->load(std::memory_order_acquire) == ModuleChangeState::Committed;
            }))) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_generation_stale",
            "Physical retirement has closed capability admission for this generation.");
    }
    const auto found = resident->second.Capabilities->Slots.find(
        requirement.Capability);
    if (found == resident->second.Capabilities->Slots.end() ||
        found->second.Owner != owner.Module ||
        found->second.CodeGeneration != owner.CodeGeneration) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_not_provided_by_generation",
            "The command owner does not provide the requested capability.");
    }
    const auto& slot = found->second;
    if (slot.Version < requirement.MinimumVersion ||
        slot.InterfaceSize < requirement.InterfaceSize ||
        slot.ContractHash != requirement.ContractHash ||
        slot.Interface == nullptr) {
        return Result<CapabilityLeaseData>::Failure(
            "module.capability_contract_mismatch",
            "The generation capability does not satisfy the requested contract.");
    }
    auto anchor = std::make_shared<Lifecycle::LeaseAnchor>(
        resident->second.Generation,
        resident->second.Lifetime,
        _lifetimeGate,
        false);
    std::shared_ptr<const void> lifetime(
        anchor, static_cast<const void*>(anchor.get()));
    return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{
        std::move(lifetime),
        slot.Interface,
        owner,
        slot.Version,
        slot.InterfaceSize,
        slot.ContractHash,
        slot.ContractRevision,
    });
}

Result<ModuleLease> ModuleManager::Acquire(
    ModuleGenerationOwner owner) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    if (!owner.IsValid()) {
        return Result<ModuleLease>::Failure(
            "module.invalid_owner", "Cannot acquire an invalid code owner.");
    }
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleLease>::Failure(
            "module.generation_draining",
            "Module publication temporarily closed the generation lease gate.");
    }
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    if (!_leaseGateOpen.load(std::memory_order_acquire)) {
        return Result<ModuleLease>::Failure(
            "module.generation_draining",
            "Module publication closed the generation lease gate.");
    }
    const auto* module = Get(owner.Module);
    const auto* record = _lifecycle->GetRecord(owner.Module);
    if (module == nullptr || record == nullptr) {
        return Result<ModuleLease>::Failure(
            "module.invalid_owner",
            "The requested module generation is not resident.");
    }
    const auto resident = record->Residents.find(owner.CodeGeneration);
    if (resident == record->Residents.end()) {
        return Result<ModuleLease>::Failure(
            "module.generation_mismatch",
            "The requested module generation is not resident.");
    }
    if (resident->second.State ==
        ModuleGenerationResidenceState::Retiring) {
        return Result<ModuleLease>::Failure(
            "module.generation_retiring",
            "A retiring module generation cannot accept a new lease.");
    }
    if (resident->second.State !=
            ModuleGenerationResidenceState::Preferred ||
        module->State != ModuleState::Active ||
        module->CodeGeneration != owner.CodeGeneration ||
        resident->second.Generation == nullptr ||
        resident->second.Lifetime == nullptr) {
        return Result<ModuleLease>::Failure(
            "module.generation_not_active",
            "Only the preferred module generation can accept a new lease.");
    }
    auto leaseToken = std::make_shared<Lifecycle::LeaseAnchor>(
        resident->second.Generation,
        resident->second.Lifetime,
        _lifetimeGate);
    std::shared_ptr<const void> lifetime(
        leaseToken, static_cast<const void*>(leaseToken.get()));
    return Result<ModuleLease>::Success(ModuleLease(
        std::move(lifetime),
        resident->second.Generation->Metadata,
        resident->second.Generation->Api.Instance,
        owner.Module,
        resident->second.Generation->Api.BuildId,
        owner.CodeGeneration));
}

Result<std::shared_ptr<const void>>
ModuleManager::RetainInstalledGeneration(ModuleHandle handle) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr || !record->Current) {
        return Result<std::shared_ptr<const void>>::Failure(
            "module.invalid_handle",
            "Cannot retain an inactive module generation.");
    }
    const auto* module = Get(handle);
    if (module == nullptr || module->Lifetime == nullptr) {
        return Result<std::shared_ptr<const void>>::Failure(
            "module.invalid_handle",
            "Cannot retain a generation without a lifecycle identity.");
    }
    auto anchor = std::make_shared<Lifecycle::LeaseAnchor>(
        record->Current, module->Lifetime, _lifetimeGate, false);
    std::shared_ptr<const void> lifetime(
        anchor, static_cast<const void*>(anchor.get()));
    return Result<std::shared_ptr<const void>>::Success(std::move(lifetime));
}

Result<abi::ResourceHostApi>
ModuleManager::GetInstalledResourceHostApi(ModuleHandle handle) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr || !record->Current ||
        !record->Current->ResourceHost) {
        return Result<abi::ResourceHostApi>::Failure(
            "module.resource_host_unavailable",
            "The installed module generation has no Core resource host table.");
    }
    return Result<abi::ResourceHostApi>::Success(
        record->Current->ResourceHost.Api);
}

bool ModuleManager::IsLoaded(
    ModuleHandle handle) const {
    return Get(handle) != nullptr;
}

bool ModuleManager::HasPendingReload(
    ModuleHandle handle) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    return record != nullptr &&
           (record->ReloadRequested || record->Pending != nullptr);
}

std::uint64_t ModuleManager::GetBuildId(
    ModuleHandle handle) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    return record == nullptr || !record->Current
               ? 0
               : record->Current->Api.BuildId;
}

std::uint64_t ModuleManager::GetCodeGeneration(
    ModuleHandle handle) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    const auto* module = Get(handle);
    return module == nullptr ? 0 : module->CodeGeneration;
}

ModuleGenerationOwner ModuleManager::GetPreferredGeneration(
    ModuleHandle handle) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr || record->Current == nullptr) return {};
    return ModuleGenerationOwner{handle, record->Current->CodeGeneration};
}

std::vector<ModuleGenerationResidence>
ModuleManager::SnapshotResidentGenerations(ModuleHandle handle) const {
    std::vector<ModuleGenerationResidence> result;
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr) return result;
    result.reserve(record->Residents.size());
    for (const auto& [generation, resident] : record->Residents) {
        result.push_back(ModuleGenerationResidence{
            ModuleGenerationOwner{handle, generation},
            resident.State,
            resident.Policy,
            resident.Generation == nullptr ? 0
                                           : resident.Generation->Api.BuildId,
            resident.Generation == nullptr
                ? 0
                : static_cast<std::size_t>(
                      resident.Generation.use_count()),
            resident.Lifetime == nullptr
                ? 0
                : resident.Lifetime->ExternalLeases.load(
                      std::memory_order_acquire),
        });
    }
    std::sort(
        result.begin(), result.end(),
        [](const auto& left, const auto& right) {
            return left.Owner.CodeGeneration < right.Owner.CodeGeneration;
        });
    return result;
}

std::filesystem::path ModuleManager::GetSourceLibrary(
    ModuleHandle handle) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    return record == nullptr
               ? std::filesystem::path{}
               : record->Registration.SourceLibrary;
}

Result<bool> ModuleManager::PreferredSourceChanged(ModuleGenerationOwner owner) const {
    std::filesystem::path source;
    FileStamp loaded;
    {
        auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
        const auto* record = _lifecycle->GetRecord(owner.Module);
        if (!record || !record->Current || record->Current->CodeGeneration != owner.CodeGeneration)
            return Result<bool>::Failure("module.generation_stale",
                "The preferred module generation changed before source inspection.");
        source = record->Registration.SourceLibrary;
        loaded = record->LoadedStamp;
    }
    if (source.empty()) return Result<bool>::Success(false);
    auto current = ReadFileStamp(source);
    if (!current) return Result<bool>::Failure(current.GetError());
    if (GetPreferredGeneration(owner.Module) != owner)
        return Result<bool>::Failure("module.generation_stale",
            "The preferred module generation changed during source inspection.");
    return Result<bool>::Success(current.Value().Content != loaded.Content);
}

Result<ModuleManifest> ModuleManager::GetInstalledManifest(
    ModuleHandle handle) const {
    auto lock = LockModuleMutex(_lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    const auto* record = _lifecycle->GetRecord(handle);
    if (record == nullptr || !record->Manifest) {
        return Result<ModuleManifest>::Failure(
            "module.manifest_unavailable",
            "The loaded code owner has no installed runtime manifest.");
    }
    return Result<ModuleManifest>::Success(*record->Manifest);
}

namespace module_manager_test {

bool SetNextLifecycleIdentityForTest(ModuleManager& manager, ModuleHandle module,
                                    LifecycleIdentity kind, std::uint64_t next) noexcept {
    auto lock = LockModuleMutex(manager._lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = manager._lifecycle->GetRecord(module);
    if (record == nullptr || record->Pending != nullptr ||
        manager._lifecycle->HasCommittedRetirement(module)) return false;
    auto* counter = kind == LifecycleIdentity::Change ? &record->NextChangeGeneration
        : kind == LifecycleIdentity::UnloadPreflight ? &manager._nextUnloadPreflightGeneration
        : &manager._lifecycle->NextRetirementToken;
    if (*counter == 0 || next < *counter) return false;
    *counter = next;
    return true;
}

bool SetNextCodeGenerationForTest(
    ModuleManager& manager,
    ModuleHandle module,
    std::uint64_t nextGeneration) noexcept {
    auto lock = LockModuleMutex(manager._lifecycle->Mutex, module_manager_test::ModuleMutex::Lifecycle);
    auto* record = manager._lifecycle->GetRecord(module);
    if (record == nullptr || record->Pending != nullptr ||
        record->Current == nullptr ||
        nextGeneration <= record->Current->CodeGeneration) {
        return false;
    }
    record->NextCodeGeneration = nextGeneration;
    return true;
}

}  // namespace module_manager_test

}  // namespace tye

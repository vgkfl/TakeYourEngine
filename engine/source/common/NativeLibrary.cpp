#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <common/include/coreOnly/tye/common/NativeLibraryTestHooks.hpp>
#include <atomic>
#include <string>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
namespace tye {
namespace {
std::atomic<bool> FailClose{false};
bool CloseHandle(void* handle) noexcept {
    if (FailClose.exchange(false, std::memory_order_acq_rel)) return false;
#if defined(_WIN32)
    return FreeLibrary(reinterpret_cast<HMODULE>(handle)) != 0;
#else
    return dlclose(handle) == 0;
#endif
}
#if defined(_WIN32)
class LoaderErrorMode {
public:
    LoaderErrorMode() noexcept : Changed(SetThreadErrorMode(
        SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &Previous) != 0) {}
    ~LoaderErrorMode() { if (Changed) SetThreadErrorMode(Previous, nullptr); }
private:
    DWORD Previous = 0;
    bool Changed = false;
};
std::string LoaderError() { return "Windows loader error " + std::to_string(GetLastError()); }
#else
std::string LoaderError() {
    const char* error = dlerror();
    return error == nullptr ? "Native loader failed without a diagnostic." : std::string(error);
}
#endif
}
struct NativeLibrary::State {
    std::filesystem::path Path;
    void* Handle = nullptr;
    bool Closing = false;
    NativeLibrary* Owner = nullptr;
    std::atomic<bool> Retained{false};
    State* Next = nullptr;
    NativeLibraryRetention Reason = NativeLibraryRetention::Explicit;
    // Nodes are allocated before loading. Failure quarantine neither allocates
    // nor unloads at static destruction; path and reason remain inspectable.
    static std::atomic<State*>& Residents() noexcept {
        static std::atomic<State*> residents{nullptr};
        return residents;
    }
    static void Destroy(State* state) noexcept {
        if (state->Handle == nullptr) { delete state; return; }
        const bool retained = state->Retained.load(std::memory_order_acquire);
        if (!retained && CloseHandle(state->Handle)) { delete state; return; }
        state->Reason = retained ? NativeLibraryRetention::Explicit : NativeLibraryRetention::CloseFailed;
        auto& head = Residents();
        state->Next = head.load(std::memory_order_relaxed);
        while (!head.compare_exchange_weak(state->Next, state,
                   std::memory_order_release, std::memory_order_relaxed)) {}
    }
};

NativeLibrary::NativeLibrary(std::shared_ptr<State> state) noexcept : _state(std::move(state)) {
    if (_state) _state->Owner = this;
}
NativeLibrary::~NativeLibrary() { Release(); }
NativeLibrary::NativeLibrary(NativeLibrary&& other) noexcept : _state(std::move(other._state)) {
    if (_state) _state->Owner = this;
}
NativeLibrary& NativeLibrary::operator=(NativeLibrary&& other) noexcept {
    if (this == &other) return *this;
    // Publish the new owner before an old image's finalizer can reenter.
    auto displaced = std::move(_state);
    if (displaced) displaced->Owner = nullptr;
    _state = std::move(other._state);
    if (_state) _state->Owner = this;
    return *this;
}
void NativeLibrary::Release() noexcept {
    auto state = std::move(_state);
    if (state) state->Owner = nullptr;
}

Result<NativeLibrary> NativeLibrary::Open(const std::filesystem::path& path, NativeLibraryErrors errors) {
    if (path.empty()) return Result<NativeLibrary>::Failure(errors.EmptyPath, "The library path is empty.");
    if (path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
        return Result<NativeLibrary>::Failure(errors.OpenFailed, "The library path contains an embedded NUL.");
    std::shared_ptr<State> state;
    try {
        state = std::shared_ptr<State>(new State, &State::Destroy);
        state->Path = path;
    } catch (...) {
        return Result<NativeLibrary>::Failure(errors.AllocationFailed, "Host could not allocate the library lifetime owner.");
    }
#if defined(_WIN32)
    LoaderErrorMode mode;
    state->Handle = reinterpret_cast<void*>(LoadLibraryW(path.c_str()));
#else
    dlerror();
    state->Handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    if (state->Handle == nullptr) return Result<NativeLibrary>::Failure(errors.OpenFailed, LoaderError());
    return Result<NativeLibrary>::Success(NativeLibrary(std::move(state)));
}
Result<void*> NativeLibrary::FindSymbol(std::string_view name, NativeLibraryErrors errors) const {
    if (!IsOpen()) return Result<void*>::Failure(errors.Closed, "Cannot resolve a symbol in a closed library.");
    if (name.empty() || name.find('\0') != std::string_view::npos)
        return Result<void*>::Failure(errors.EmptySymbol, "The symbol must be a nonempty name without embedded NUL.");
    const std::string terminated(name);
#if defined(_WIN32)
    void* symbol = reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(_state->Handle), terminated.c_str()));
    if (symbol == nullptr) return Result<void*>::Failure(errors.MissingSymbol, LoaderError());
#else
    dlerror();
    void* symbol = dlsym(_state->Handle, terminated.c_str());
    if (const char* error = dlerror()) return Result<void*>::Failure(errors.MissingSymbol, error);
#endif
    return Result<void*>::Success(symbol);
}
bool NativeLibrary::IsOpen() const noexcept { return _state != nullptr && _state->Handle != nullptr; }
bool NativeLibrary::Close() noexcept {
    if (_state && _state->Closing) return false;
    if (!IsOpen()) return true;
    if (_state.use_count() != 1 || _state->Retained.load(std::memory_order_acquire)) return false;
    // Native finalizers can reenter Host code, release this owner or destroy
    // its holder. Close admission first and retain independent operation state;
    // use only the surviving owner tracked by that state after native close.
    auto state = _state;
    state->Closing = true;
    const auto handle = std::exchange(state->Handle, nullptr);
    const bool closed = CloseHandle(handle);
    if (!closed) state->Handle = handle;
    state->Closing = false;
    // Moves, Release and destruction update Owner before any native callbacks.
    // It may now name a different live wrapper, or be null. Clearing its State
    // cannot invoke native code here because this operation still retains it.
    if (closed) {
        if (auto* owner = std::exchange(state->Owner, nullptr)) owner->_state.reset();
    }
    return closed;
}
void NativeLibrary::RetainUntilProcessExit() noexcept {
    auto state = std::move(_state);
    if (state) {
        state->Owner = nullptr;
        state->Retained.store(true, std::memory_order_release);
    }
}
std::shared_ptr<const void> NativeLibrary::CodeLifetime() const noexcept {
    return IsOpen() ? _state : std::shared_ptr<const void>{};
}
NativeLibraryResidency NativeLibrary::Residency() noexcept {
    NativeLibraryResidency result;
    for (auto* state = State::Residents().load(std::memory_order_acquire); state; state = state->Next) {
        if (state->Reason == NativeLibraryRetention::Explicit) ++result.Explicit;
        else ++result.CloseFailed;
    }
    return result;
}
void NativeLibrary::VisitResidency(ResidencyVisitor visitor, void* context) noexcept {
    if (!visitor) return;
    for (auto* state = State::Residents().load(std::memory_order_acquire); state; state = state->Next)
        visitor(context, state->Path, state->Reason);
}
void native_library_test::FailNextClose() noexcept { FailClose.store(true, std::memory_order_release); }
} // namespace tye

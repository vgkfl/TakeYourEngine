#include <Executor/include/coreOnly/tye/execution/LocationRoot.hpp>
#include <array>
#include <mutex>
namespace tye {
namespace {
bool Same(TyeAbiOpaqueHandle a, TyeAbiOpaqueHandle b) {
    return a.Provider == b.Provider && a.Index == b.Index && a.Generation == b.Generation;
}
Result<void> Fail(const char* code) { return Result<void>::Failure(code, code); }
}
struct LocationRoot::State {
    struct Entry {
        bool Used = false, Registered = false, Busy = false, ReleaseFailed = false;
        TyeAbiOpaqueHandle Handle{};
        // Pins survive an unsuccessful/throwing pre-registration Release.
        std::shared_ptr<const void> ServiceCode;
        TyeLocationServiceV1 Service{};
        LocationHostOwner Host;
    };
    std::shared_ptr<const void> Code;
    std::shared_ptr<LocationDirectory> Directory;
    const HostCodeOwnerFactory* Factory = nullptr;
    BudgetReservation Budget;
    mutable std::mutex Mutex;
    std::array<Entry, 64> Entries;
    std::shared_ptr<LocationRoot> PendingOwner;
    bool Closing = false;
    bool Any() const { for (const auto& e : Entries) if (e.Used) return true; return false; }
};
LocationRoot::LocationRoot(std::unique_ptr<State> s) : _state(std::move(s)) {}
LocationRoot::~LocationRoot() = default;
const std::shared_ptr<LocationDirectory>& LocationRoot::Directory() const noexcept { return _state->Directory; }
Result<std::shared_ptr<LocationRoot>> LocationRoot::Create(std::shared_ptr<LocationDirectory> directory,
    std::shared_ptr<const void> code, const HostCodeOwnerFactory* factory) {
    if (!directory || !code || !factory || !factory->Create || !factory->StorageBytes)
        return Result<std::shared_ptr<LocationRoot>>::Failure("location.root_invalid", "Trusted root owners required.");
    auto charge = directory->ReserveHostStorage(sizeof(State) + sizeof(LocationRoot));
    if (!charge) return Result<std::shared_ptr<LocationRoot>>::Failure(charge.GetError());
    try {
        auto state = std::make_unique<State>();
        state->Code = code; state->Directory = directory; state->Factory = factory;
        auto committed = charge.Value().Commit();
        if (!committed) return Result<std::shared_ptr<LocationRoot>>::Failure(committed.GetError());
        state->Budget = std::move(charge).Value();
        auto result = std::shared_ptr<LocationRoot>(new LocationRoot(std::move(state)));
        auto outer = directory->ReserveHostStorage(factory->StorageBytes);
        if (!outer) return Result<std::shared_ptr<LocationRoot>>::Failure(outer.GetError());
        auto done = outer.Value().Commit();
        if (!done) return Result<std::shared_ptr<LocationRoot>>::Failure(done.GetError());
        auto joint = factory->Create(result, code, std::move(outer).Value());
        if (!joint) return Result<std::shared_ptr<LocationRoot>>::Failure("location.owner_unavailable", "Resident root owner unavailable.");
        result = std::shared_ptr<LocationRoot>(std::move(joint), result.get()); result->_owner = result;
        return Result<std::shared_ptr<LocationRoot>>::Success(std::move(result));
    } catch (...) { return Result<std::shared_ptr<LocationRoot>>::Failure("location.root_allocation", "Root allocation failed."); }
}
Result<TyeAbiOpaqueHandle> LocationRoot::OpenCurrent(const ServiceInput& input) {
    if (!TyeValidateLocationFactoryV1(&input.Factory) || !input.CodeLifetime || !input.Role ||
        !input.QueueBytes || !input.MaxIdleSliceNs || !input.QueueEntries || !input.CleanupEntries ||
        input.CleanupEntries > input.QueueEntries)
        return Result<TyeAbiOpaqueHandle>::Failure("location.root_input", "Invalid trusted service input.");
    std::size_t index = 64;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
        if (_state->Closing) return Result<TyeAbiOpaqueHandle>::Failure("location.root_closing", "Root is closing.");
        for (std::size_t i = 0; i < 64; ++i) if (!_state->Entries[i].Used) { index = i; break; }
        if (index == 64) return Result<TyeAbiOpaqueHandle>::Failure("location.root_capacity", "Root assembly capacity exhausted.");
        auto& e = _state->Entries[index]; e.Used = e.Busy = true; e.ServiceCode = input.CodeLifetime;
        _state->PendingOwner = _owner.lock();
    }
    // Only this invocation accesses the entry while Busy. Other threads only
    // observe Used/Registered under the mutex; callbacks are always outside it.
    auto& entry = _state->Entries[index];
    TyeLocationServiceV1 service{};
    TyeAbiOpaqueHandle published{};
    bool opened = false, transferred = false, rolledBack = false;
    auto rollback = [&]() {
        if (transferred || rolledBack) return; // Release is attempted exactly once.
        rolledBack = true;
        bool released = true;
        if (opened) {
            if (!service.Release || !service.Header.Context) released = false;
            else try { service.Release(service.Header.Context); } catch (...) { released = false; }
        }
        State::Entry retired;
        std::shared_ptr<LocationRoot> retiredOwner;
        {
            auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
            if (released) { retired = std::move(entry); entry = {}; }
            else { entry.Service = service; entry.ReleaseFailed = true; entry.Busy = false; }
            if (!_state->Any()) retiredOwner = std::move(_state->PendingOwner);
        }
    };
    try {
        TyeAbiModuleError error{};
        opened = input.Factory.Open(input.Factory.Header.Context, input.Role, &service, sizeof(service), &error) != 0;
        if (!opened || !TyeValidateLocationServiceV1(&service)) {
            rollback(); return Result<TyeAbiOpaqueHandle>::Failure("location.open_failed", "Factory did not transfer a complete service.");
        }
        auto adapter = CreateLocationHostAdapter(_state->Directory, service, input.CodeLifetime, _state->Code, _state->Factory);
        if (!adapter) { rollback(); return Result<TyeAbiOpaqueHandle>::Failure(adapter.GetError()); }
        bool closing;
        { auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock); closing = _state->Closing; }
        if (closing) { rollback(); return Result<TyeAbiOpaqueHandle>::Failure("location.root_closing", "Root closed during Open."); }
        auto host = std::move(adapter).Value();
        TyeLocationRegistrationV1 r{sizeof(r), 1, TYE_LOCATION_REGISTRATION_HASH, input.Role,
            input.QueueBytes, input.QueueEntries, input.CleanupEntries, input.MaxIdleSliceNs, service};
        TyeAbiOpaqueHandle handle{};
        if (!host.Services->RegisterCurrent(host.Services->Header.Context, &r, &handle, sizeof(handle), &error)) {
            rollback(); return Result<TyeAbiOpaqueHandle>::Failure("location.register_failed", "Registration rejected before transfer.");
        }
        opened = false; // Registration now owns Release, including every later failure.
        transferred = true;
        published = handle;
        {
            auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
            entry.Handle = handle; entry.Service = service; entry.Host = std::move(host);
            entry.Registered = true; entry.Busy = false; closing = _state->Closing;
        }
        if (closing) static_cast<void>(_state->Directory->RequestClose(handle));
        return Result<TyeAbiOpaqueHandle>::Success(handle);
    } catch (...) {
        if (transferred) return Result<TyeAbiOpaqueHandle>::Success(published);
        rollback(); return Result<TyeAbiOpaqueHandle>::Failure("location.open_exception", "Trusted assembly raised an exception.");
    }
}
bool LocationRoot::HasPendingServices() const { auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock); return _state->Any(); }
bool LocationRoot::SealForHostCleanup() {
    auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock); _state->Closing = true; return !_state->Any();
}
void LocationRoot::NotifyOwners() {
    std::array<TyeAbiOpaqueHandle, 64> handles{}; std::size_t count = 0;
    { auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock); for (const auto& e : _state->Entries) if (e.Registered) handles[count++] = e.Handle; }
    for (std::size_t i = 0; i < count; ++i) static_cast<void>(_state->Directory->Wake(handles[i]));
}
Result<void> LocationRoot::CloseOwnedServicesCurrent() {
    static_cast<void>(RequestCloseAll());
    std::array<TyeAbiOpaqueHandle, 64> handles{}; std::size_t count = 0;
    { auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
      for (const auto& e : _state->Entries) if (e.Registered) handles[count++] = e.Handle; }
    for (std::size_t i = 0; i < count; ++i) {
        if (!_state->Directory->IsCurrentOwner(handles[i])) {
            static_cast<void>(_state->Directory->Wake(handles[i])); continue;
        }
        TyeLocationDriveRequestV1 request{sizeof(request), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
            1, 1, 0, 0, LocationDirectory::NowNs() + 1000000};
        static_cast<void>(CloseAndDriveCurrent(handles[i], request));
    }
    if (HasPendingServices()) return Fail("location.cleanup_pending");
    return Result<void>::Success();
}
Result<void> LocationRoot::RequestCloseAll() {
    std::array<TyeAbiOpaqueHandle, 64> handles{}; std::size_t count = 0;
    { auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock); _state->Closing = true;
      for (const auto& e : _state->Entries) if (e.Registered) handles[count++] = e.Handle; }
    for (std::size_t i = 0; i < count; ++i) static_cast<void>(_state->Directory->RequestClose(handles[i]));
    return Result<void>::Success();
}
Result<void> LocationRoot::CloseAndDriveCurrent(TyeAbiOpaqueHandle h, const TyeLocationDriveRequestV1& r) {
    std::size_t index = 64;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
        for (std::size_t i = 0; i < 64; ++i) if (_state->Entries[i].Registered && Same(_state->Entries[i].Handle, h)) { index = i; break; }
        if (index == 64 || _state->Entries[index].Busy) return Fail("location.root_unavailable");
        _state->Entries[index].Busy = true;
    }
    struct BusyGuard {
        State* Value;
        std::size_t Index;
        bool Active = true;
        ~BusyGuard() {
            if (Active) { auto lock = detail::LockLocationMutex(Value->Mutex, detail::LocationSynchronizationPoint::RootLock); Value->Entries[Index].Busy = false; }
        }
    } busy{_state.get(), index};
    Result<void> result = Result<void>::Success();
    try {
        // Directory is the sole owner authority; no new thread-id comparison.
        if (!_state->Directory->IsCurrentOwner(h)) result = Fail("location.owner_required");
        else {
            result = _state->Directory->RequestClose(h);
            auto health = _state->Directory->Inspect(h);
            if (!health) result = Fail("location.cleanup_pending");
            if (result && health) {
                if (health.Value().State != TYE_LOCATION_EXITED) {
                    auto driven = _state->Directory->Drive(h, r);
                    if (!driven) result = Fail("location.cleanup_pending");
                    else if (driven.Value().State != TYE_LOCATION_EXITED) result = Fail("location.cleanup_pending");
                }
                if (result) result = _state->Directory->Unregister(h);
            }
        }
    } catch (...) { result = Fail("location.cleanup_exception"); }
    State::Entry retired; std::shared_ptr<LocationRoot> retiredOwner;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex, detail::LocationSynchronizationPoint::RootLock);
        auto& e = _state->Entries[index];
        busy.Active = false;
        if (result) { retired = std::move(e); e = {}; } else e.Busy = false;
        if (!_state->Any()) retiredOwner = std::move(_state->PendingOwner);
    }
    return result;
}
}

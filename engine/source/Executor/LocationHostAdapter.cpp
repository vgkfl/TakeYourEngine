#include <Executor/include/coreOnly/tye/execution/LocationHostAdapter.hpp>
#include <algorithm>
#include <cstring>
#include <mutex>
namespace tye {
namespace {
std::uint32_t ErrorOut(TyeAbiModuleError* error, const char* code, const char* message) noexcept {
    if (error) {
        *error = {};
        std::memcpy(error->Code, code, std::min(std::strlen(code), sizeof(error->Code)-1));
        std::memcpy(error->Message, message, std::min(std::strlen(message), sizeof(error->Message)-1));
    }
    return 0;
}
std::uint32_t Failed(TyeAbiModuleError* out, const Error& error) noexcept {
    return ErrorOut(out, error.Code().data(), error.Message().data());
}
template<class F> std::uint32_t Boundary(void* context, TyeAbiModuleError* error, F&& body) noexcept {
    if (!context) return ErrorOut(error, "location.host_context", "Missing Host context.");
    try { return body(); }
    catch (...) { return ErrorOut(error, "location.host_exception", "Host operation raised an exception."); }
}
bool SameService(const TyeLocationServiceV1& a, const TyeLocationServiceV1& b) noexcept {
    return TyeValidateLocationServiceV1(&a) &&
        a.Header.Context == b.Header.Context && a.ServiceFlags == b.ServiceFlags &&
        a.Wake == b.Wake && a.PollEvents == b.PollEvents && a.CaptureEventsOnly == b.CaptureEventsOnly &&
        a.Probe == b.Probe && a.BeginStop == b.BeginStop && a.PollExited == b.PollExited && a.Release == b.Release;
}
class Adapter final {
public:
    // Registration retains this object until Release returns. External Host
    // owner separately pins implementation code across our final destructor.
    std::shared_ptr<const void> ImplementationCode, ServiceCode;
    std::shared_ptr<LocationDirectory> Directory;
    BudgetReservation Budget;
    TyeLocationServiceV1 Trusted{};
    TyeLocationHostV1 Table{};
    std::mutex Mutex;
    bool Transferred = false;
    std::weak_ptr<Adapter> Owner;
    static std::uint32_t TYE_ABI_CALL Register(void* ctx, const TyeLocationRegistrationV1* r,
        TyeAbiOpaqueHandle* out, std::uint32_t capacity, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            if (!out || capacity < sizeof(*out) || !TyeValidateLocationRegistrationV1(r))
                return ErrorOut(error, "location.host_input", "Invalid registration or output floor.");
            auto& self = *static_cast<Adapter*>(ctx);
            auto lock = detail::LockLocationMutex(self.Mutex, detail::LocationSynchronizationPoint::AdapterLock);
            if (self.Transferred || !SameService(r->Service, self.Trusted))
                return ErrorOut(error, "location.host_service", "Service was not authorized by this Host view.");
            auto result = self.Directory->RegisterCurrent(*r, self.Owner.lock());
            if (!result) return Failed(error, result.GetError());
            self.Transferred = true; *out = result.Value(); return 1;
        });
    }
    static std::uint32_t TYE_ABI_CALL Drive(void* ctx, TyeAbiOpaqueHandle h,
        const TyeLocationDriveRequestV1* r, TyeLocationDriveReportV1* out,
        std::uint32_t capacity, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            if (!r || !out || capacity < sizeof(*out))
                return ErrorOut(error, "location.host_input", "Invalid drive input or output floor.");
            auto keep = static_cast<Adapter*>(ctx)->Owner.lock();
            auto result = keep->Directory->Drive(h, *r);
            if (!result) return Failed(error, result.GetError());
            *out = result.Value(); return 1;
        });
    }
    static std::uint32_t TYE_ABI_CALL Inspect(void* ctx, TyeAbiOpaqueHandle h,
        TyeLocationHealthV1* out, std::uint32_t capacity, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            if (!out || capacity < sizeof(*out))
                return ErrorOut(error, "location.host_input", "Invalid health output floor.");
            auto result = static_cast<Adapter*>(ctx)->Directory->Inspect(h);
            if (!result) return Failed(error, result.GetError());
            *out = result.Value(); return 1;
        });
    }
    static std::uint32_t TYE_ABI_CALL Close(void* ctx, TyeAbiOpaqueHandle h, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            auto keep = static_cast<Adapter*>(ctx)->Owner.lock();
            auto result = keep->Directory->RequestClose(h);
            return result ? 1u : Failed(error, result.GetError());
        });
    }
    static std::uint32_t TYE_ABI_CALL Resume(void* ctx, TyeAbiOpaqueHandle h,
        const TyeLocationResumeRequestV1* r, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            if (!r) return ErrorOut(error, "location.host_input", "Missing resume request.");
            auto keep = static_cast<Adapter*>(ctx)->Owner.lock();
            auto result = keep->Directory->ResumeCurrent(h, *r);
            return result ? 1u : Failed(error, result.GetError());
        });
    }
    static std::uint32_t TYE_ABI_CALL Unregister(void* ctx, TyeAbiOpaqueHandle h, TyeAbiModuleError* error) noexcept {
        return Boundary(ctx, error, [&]() -> std::uint32_t {
            auto keep = static_cast<Adapter*>(ctx)->Owner.lock();
            auto result = keep->Directory->Unregister(h);
            return result ? 1u : Failed(error, result.GetError());
        });
    }
};
} // namespace
Result<LocationHostOwner> CreateLocationHostAdapter(std::shared_ptr<LocationDirectory> directory,
    const TyeLocationServiceV1& service, std::shared_ptr<const void> serviceCode,
    std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory* ownerFactory) {
    if (!directory || !TyeValidateLocationServiceV1(&service) || !serviceCode || !implementationCode ||
        !ownerFactory || !ownerFactory->StorageBytes || !ownerFactory->Create)
        return Result<LocationHostOwner>::Failure("location.host_invalid", "Trusted directory/service/code owners required.");
    auto budget = directory->ReserveHostStorage(sizeof(Adapter));
    if (!budget) return Result<LocationHostOwner>::Failure(budget.GetError());
    try {
        auto adapter = std::make_shared<Adapter>();
        adapter->ImplementationCode = implementationCode; adapter->ServiceCode = std::move(serviceCode);
        adapter->Directory = std::move(directory); adapter->Trusted = service;
        auto committed = budget.Value().Commit();
        if (!committed) return Result<LocationHostOwner>::Failure(committed.GetError());
        adapter->Budget = std::move(budget).Value();
        adapter->Table = {{sizeof(TyeLocationHostV1), 1, TYE_LOCATION_HOST_ID, TYE_LOCATION_HOST_HASH,
            TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_DIRECTORY, adapter.get()},
            Adapter::Register, Adapter::Drive, Adapter::Close, Adapter::Inspect, Adapter::Resume, Adapter::Unregister};
        auto charge = adapter->Directory->ReserveHostStorage(ownerFactory->StorageBytes);
        if (!charge) return Result<LocationHostOwner>::Failure(charge.GetError());
        auto committedOwner = charge.Value().Commit();
        if (!committedOwner) return Result<LocationHostOwner>::Failure(committedOwner.GetError());
        auto joint = ownerFactory->Create(adapter, implementationCode, std::move(charge).Value());
        if (!joint) return Result<LocationHostOwner>::Failure("location.owner_unavailable", "Resident Host owner unavailable.");
        adapter = std::shared_ptr<Adapter>(std::move(joint), adapter.get());
        adapter->Owner = adapter;
        LocationHostOwner result; result.CodeLifetime = std::move(implementationCode);
        result.Services = &adapter->Table; result.Storage = std::move(adapter);
        return Result<LocationHostOwner>::Success(std::move(result));
    } catch (...) { return Result<LocationHostOwner>::Failure("location.host_allocation", "Host adapter allocation failed."); }
}
} // namespace tye

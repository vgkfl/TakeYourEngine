#ifndef TYE_EXECUTION_LOCATION_ROOT_HPP
#define TYE_EXECUTION_LOCATION_ROOT_HPP
#include <Executor/include/coreOnly/tye/execution/LocationHostAdapter.hpp>
namespace tye {
// Trusted Host assembly, shared by default and embedded hosts. Caller holds
// the resident joint owner across every invocation, including final return.
class LocationRoot final {
public:
    struct ServiceInput {
        TyeLocationFactoryV1 Factory{};
        std::shared_ptr<const void> CodeLifetime;
        std::uint64_t Role = 0, QueueBytes = 0, MaxIdleSliceNs = 0;
        std::uint32_t QueueEntries = 0, CleanupEntries = 0;
    };
    static Result<std::shared_ptr<LocationRoot>> Create(std::shared_ptr<LocationDirectory>,
        std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory*);
    ~LocationRoot();
    Result<TyeAbiOpaqueHandle> OpenCurrent(const ServiceInput&);
    Result<void> RequestCloseAll();
    // One bounded attempt, never an owner migration or a spin-until-exit loop.
    Result<void> CloseAndDriveCurrent(TyeAbiOpaqueHandle, const TyeLocationDriveRequestV1&);
    bool HasPendingServices() const;
    // Atomically stop new assemblies and report whether the Host may use its
    // location-free cleanup path. Does not stop services before business drain.
    bool SealForHostCleanup();
    Result<void> CloseOwnedServicesCurrent();
    void NotifyOwners();
    const std::shared_ptr<LocationDirectory>& Directory() const noexcept;
private:
    struct State;
    explicit LocationRoot(std::unique_ptr<State>);
    std::unique_ptr<State> _state;
    std::weak_ptr<LocationRoot> _owner;
};
}
#endif

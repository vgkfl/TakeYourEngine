#ifndef TYE_EXECUTION_LOCATION_HOST_ADAPTER_HPP
#define TYE_EXECUTION_LOCATION_HOST_ADAPTER_HPP
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <utility>
namespace tye {
// Trusted Host owner. Keep this owner alive across every call through Services.
// Its code pin outlives storage destruction, including the shared_ptr deleter.
struct LocationHostOwner final {
    std::shared_ptr<const void> CodeLifetime;
    std::shared_ptr<void> Storage;
    const TyeLocationHostV1* Services = nullptr;
    LocationHostOwner() = default;
    LocationHostOwner(const LocationHostOwner&) = default;
    LocationHostOwner(LocationHostOwner&& other) noexcept
        : CodeLifetime(std::move(other.CodeLifetime)), Storage(std::move(other.Storage)),
          Services(std::exchange(other.Services, nullptr)) {}
    LocationHostOwner& operator=(LocationHostOwner other) noexcept {
        CodeLifetime.swap(other.CodeLifetime); Storage.swap(other.Storage);
        std::swap(Services, other.Services); return *this;
    }
};
// One trusted service per view; multiple views share the original directory.
// The caller obtained service/code from trusted Host loading, never module input.
Result<LocationHostOwner> CreateLocationHostAdapter(std::shared_ptr<LocationDirectory>,
    const TyeLocationServiceV1& trustedService, std::shared_ptr<const void> serviceCode,
    std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory* ownerFactory);
} // namespace tye
#endif

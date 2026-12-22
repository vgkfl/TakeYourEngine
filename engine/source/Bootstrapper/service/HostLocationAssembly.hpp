#ifndef TYE_BOOTSTRAPPER_HOST_LOCATION_ASSEMBLY_HPP
#define TYE_BOOTSTRAPPER_HOST_LOCATION_ASSEMBLY_HPP
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>
#include <atomic>
namespace tye::bootstrap {
HostLocationAssemblyServices LocationAssemblyServicesForProcess() noexcept;
// Arithmetic helper; only the resident assembly service owns the live sequence.
std::uint64_t TakeLocationProvider(std::atomic<std::uint64_t>& next) noexcept;
}
#endif

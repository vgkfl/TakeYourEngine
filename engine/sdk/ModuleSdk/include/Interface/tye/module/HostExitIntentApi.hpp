#ifndef TYE_MODULE_HOST_EXIT_INTENT_API_HPP
#define TYE_MODULE_HOST_EXIT_INTENT_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::abi {

// An optional, sticky process-exit intent. The Host observes it at an Epoch
// boundary and owns the orderly runtime shutdown; providers never stop it.
struct HostExitIntentApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.host.exit_intent");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.host.exit_intent.v1;sticky;boundary-owned-stop");

    std::uint32_t StructSize = sizeof(HostExitIntentApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*IsRequested)(void*) noexcept = nullptr;
};

}  // namespace tye::abi

#endif

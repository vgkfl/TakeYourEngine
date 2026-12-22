#ifndef TYE_TESTS_EXTERNAL_RUNTIME_EXTENSION_API_HPP
#define TYE_TESTS_EXTERNAL_RUNTIME_EXTENSION_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

// This header is deliberately owned by the external fixture.  Production
// Core only sees the ABI descriptor and never includes this module contract.
struct RuntimeExtensionApi final {
    static constexpr tye::TypeId TyeCapabilityId =
        tye::MakeTypeId("test.external_runtime_extension.capability");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x54f1c8b1d2e37019ull;

    std::uint32_t StructSize = sizeof(RuntimeExtensionApi);
    std::uint32_t Version = 1;
    std::uint64_t Runs = 0;
    std::uint64_t Value = 0;
};

#endif  // TYE_TESTS_EXTERNAL_RUNTIME_EXTENSION_API_HPP

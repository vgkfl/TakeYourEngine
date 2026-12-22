#ifndef TYE_TESTS_FIXTURES_RUNTIME_MODULE_FIXTURE_API_HPP
#define TYE_TESTS_FIXTURES_RUNTIME_MODULE_FIXTURE_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

struct RuntimeModuleFixtureApi final {
    static constexpr tye::TypeId TyeCapabilityId =
        tye::MakeTypeId("test.runtime_module.capability");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x75607e32f91a48c1ull;

    std::uint32_t StructSize = sizeof(RuntimeModuleFixtureApi);
    std::int32_t Value = 0;
};

struct RuntimeModuleFixtureControlApi final {
    static constexpr tye::TypeId TyeControlType =
        tye::MakeTypeId("test.runtime_module.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash =
        0x4bdf16c6f51a93e7ull;

    std::int32_t (*Read)(const void*) noexcept = nullptr;
};

#endif  // TYE_TESTS_FIXTURES_RUNTIME_MODULE_FIXTURE_API_HPP

#pragma once
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
struct WorldAdapterProbe {
    static constexpr tye::TypeId TyeControlType=tye::MakeTypeId("test.world_adapters.probe");
    static constexpr std::uint64_t TyeContractHash=0x87a1b34a9ed001ull;
    std::uint32_t (*Read)(void*,std::uint32_t*,float*) noexcept;
};

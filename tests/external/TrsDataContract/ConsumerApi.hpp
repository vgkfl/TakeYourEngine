#pragma once
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <cstdint>
inline constexpr tye::TypeId TrsConsumerCommandPort=tye::MakeTypeId("test.trs.consumer.command");
struct TrsConsumerStats {std::uint64_t Binds=0,Runs=0;std::uint32_t Failures=0,StaleRejected=0;};
struct TrsConsumerApi {
    static constexpr tye::TypeId TyeControlType=tye::MakeTypeId("test.trs.consumer");
    static constexpr std::uint32_t TyeInterfaceVersion=1;
    static constexpr std::uint64_t TyeContractHash=tye::MakeTypeId("test.trs.consumer.v1");
    std::uint32_t (*Read)(void*,TrsConsumerStats*) noexcept;
    void (*StopEscapeProbe)(void*) noexcept;
};

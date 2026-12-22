#pragma once
#include <ModuleSdk/include/Interface/tye/data/DataLayoutCApi.h>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {
// Additive capability; no new Host registry or root ABI version. The provider
// returns immutable generated metadata, valid under the exact capability lease.
struct DataLayoutCatalogApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.data.layout.catalog");
    static constexpr std::uint32_t TyeCapabilityVersion=1;
    static constexpr std::uint64_t TyeCapabilityContractHash=
        MakeTypeId("tye.data.layout.catalog.v1;immutable-record64-field40;provider-generation-lease");
    std::uint32_t StructSize=sizeof(DataLayoutCatalogApi);
    std::uint32_t Reserved=0;
    void* Context=nullptr;
    std::uint32_t (*Describe)(void*,TypeId,TyeDataLayoutV1*,abi::ModuleError*) noexcept=nullptr;
};
} // namespace tye

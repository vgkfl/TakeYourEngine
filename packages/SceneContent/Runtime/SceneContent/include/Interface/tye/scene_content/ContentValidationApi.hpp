#pragma once
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentResourcePrepareApi.hpp>

namespace tye::scene_content {
// The project's unique author-catalog owner validates portable source bytes.
// No native layout or owning C++ value crosses the capability boundary.
struct ContentValidationApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.scene_content.author_validation");
    static constexpr std::uint32_t TyeCapabilityVersion=2;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.scene_content.author_validation.v2;project-owner-generation;bounded-text;owner-catalog;entity-metadata;portable-domain-asset;original-host-resource-capture");
    std::uint32_t StructSize=sizeof(ContentValidationApi),Version=TyeCapabilityVersion;
    std::uint64_t ContractHash=TyeCapabilityContractHash;
    std::uint32_t (*Validate)(const char*,std::uint64_t,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*ValidateAsset)(TypeId,const char*,std::uint64_t,const ContentResourcePrepareApi*,abi::ModuleError*)noexcept=nullptr;
};
}

#pragma once
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>

namespace tye::scene_content {
struct ContentResourceRequest final {
    std::uint32_t StructSize=sizeof(ContentResourceRequest),Reserved=0;
    std::uint64_t AssetHigh=0,AssetLow=0,StableType=0;
    char Subresource[128]{};
    TyeResourceViewKeyV1 View{};
};
using ContentResourceCapture=std::uint32_t(*)(void*,const TyeResourceViewExportV1*,std::uint64_t,abi::ModuleError*)noexcept;
struct ContentSourceReadRequest final {
    std::uint32_t StructSize=sizeof(ContentSourceReadRequest),Reserved=0;
    std::uint64_t AssetHigh=0,AssetLow=0,ExpectedRevision=0;
};
using ContentSourceTextCapture=std::uint32_t(*)(void*,const char*,std::uint64_t,std::uint64_t,abi::ModuleError*)noexcept;
// Lexical source-preparation callback only. The Host retains original scoped
// acquisitions; provider arrays/guards expire before Read returns. No manager
// or execution grant is passed to project modules.
struct ContentResourcePrepareApi final {
    static constexpr std::uint32_t Version=2;
    static constexpr std::uint64_t Contract=MakeTypeId("tye.content.resource_prepare.v2;asset128-subkey127;stable-type-view-key;original-resource-scope;lexical-copied-capture;no-execution-token;source-input-raw-revision;retained-original-project-file-observations");
    std::uint32_t StructSize=sizeof(ContentResourcePrepareApi),InterfaceVersion=Version;
    std::uint64_t ContractHash=Contract;
    void* Context=nullptr;
    std::uint32_t(*Read)(void*,const ContentResourceRequest*,void*,ContentResourceCapture,abi::ModuleError*)noexcept=nullptr;
    // Source bytes expire when capture returns. The issuing operation alone
    // retains their exact project observations until adoption or abort.
    std::uint32_t(*ReadSource)(void*,const ContentSourceReadRequest*,void*,ContentSourceTextCapture,abi::ModuleError*)noexcept=nullptr;
};
struct ContentDomainOwner final {
    TypeId Type=0;
    std::uint32_t InterfaceVersion=0,InterfaceSize=0;
    std::uint64_t ContractHash=0;
    const void* Interface=nullptr;
    void* Instance=nullptr;
    abi::QuiesceTransactionHandle Gate;
};
}

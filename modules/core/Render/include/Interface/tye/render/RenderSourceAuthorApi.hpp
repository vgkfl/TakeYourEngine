#pragma once
#include <Render/include/Interface/tye/render/RenderScene.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>

namespace tye::render {
struct SourceAuthorToken final {
    std::uint64_t Value=0;
    SourceHandle Source; // Provisional until Adopt; never a runtime borrow.
    friend bool operator==(const SourceAuthorToken&,const SourceAuthorToken&)=default;
};
// Called only in the original World author Control borrow and exact prepared
// gate. SourceView arrays expire at Prepare return; the owner copies them and
// holds its original GPU/cache references through Adopt/Abort and Finish.
struct RenderSourceAuthorApi final {
    static constexpr std::uint32_t Version=1;
    static constexpr std::uint64_t Contract=MakeTypeId("tye.render.source_author.v1;exact-original-quiesce-gate;copied-source-view;private-cpu-gpu-candidate;scoped-monotonic-token;ready-adopt-abort-finish;fixed-32-pending;old-snapshot-preserved");
    std::uint32_t StructSize=sizeof(RenderSourceAuthorApi),InterfaceVersion=Version;
    std::uint64_t ContractHash=Contract;
    Status (*Prepare)(void*,const SourceView*,module::ClientRetirementToken*,abi::QuiesceTransactionHandle,SourceAuthorToken*)noexcept=nullptr;
    std::uint32_t (*Ready)(const void*,SourceAuthorToken)noexcept=nullptr;
    std::uint32_t (*Adopt)(void*,SourceAuthorToken)noexcept=nullptr;
    std::uint32_t (*Abort)(void*,SourceAuthorToken)noexcept=nullptr;
    std::uint32_t (*Finish)(void*,SourceAuthorToken)noexcept=nullptr;
};
static_assert(sizeof(SourceAuthorToken)==40 && alignof(SourceAuthorToken)==8);
}

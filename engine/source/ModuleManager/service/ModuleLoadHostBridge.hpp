#ifndef TYE_MODULE_LOAD_HOST_BRIDGE_HPP
#define TYE_MODULE_LOAD_HOST_BRIDGE_HPP

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceHostApiProvider.hpp>

namespace tye::detail {

struct ModuleLoadResourceBridge final {
    abi::ResourceHostApi Source;

    static std::uint32_t TYE_ABI_CALL Allocate(
        void*, std::uint64_t, TyeAbiHandle*, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL Release(
        void*, std::uint64_t, TyeAbiHandle, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL RetainForReload(
        void*, std::uint64_t, TyeAbiHandle, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL IsActive(
        void*, std::uint64_t, TyeAbiHandle);
    static std::uint32_t TYE_ABI_CALL Unsupported(
        void*, const TyeAbiResourceRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL UnsupportedBorrow(
        void*, TyeAbiOpaqueHandle, const TyeAbiResourceRequest*,
        TyeAbiResourceView*, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL UnsupportedQuery(
        void*, TyeAbiOpaqueHandle, TyeAbiResourceView*, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL UnsupportedRelease(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    static void TYE_ABI_CALL EndExecution(
        void*, const TyeAbiExecutionIdentity*);

    [[nodiscard]] TyeAbiResourceHostApi Api() noexcept;
};

struct ModuleLoadHostServices final {
    ModuleLoadResourceBridge Resources;
    ResourceCodecRegistrationInvocation Codecs;
    TyeAbiModuleLoadHost Host{};
    TyeModuleLoadServicesV1 Protocol{};

    static std::uint32_t TYE_ABI_CALL QueryProtocol(
        void*, const TyeAbiHostExtensionRequest*, void*, std::uint32_t,
        TyeAbiModuleError*) noexcept;
};

void SetUnsupportedLoadTables(TyeAbiModuleLoadHost&, void*) noexcept;

}  // namespace tye::detail

#endif  // TYE_MODULE_LOAD_HOST_BRIDGE_HPP

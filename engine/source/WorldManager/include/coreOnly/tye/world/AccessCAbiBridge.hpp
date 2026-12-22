#ifndef TYE_WORLD_ACCESS_C_ABI_BRIDGE_HPP
#define TYE_WORLD_ACCESS_C_ABI_BRIDGE_HPP

#include <cstdint>
#include <array>
#include <vector>
#include <common/include/coreOnly/tye/common/HostInterfaceSupport.hpp>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>

namespace tye {
void AppendAccessHostInterfaces(std::vector<HostInterfaceContract>&);
// The Object Host must first authenticate its actual Bind callback window.
// The returned HANDLE table stores only the original session's numeric Context.
std::uint32_t QueryAccessProviderExtension(void* sessionContext,
    const TyeAbiHostExtensionRequest*, void* output, std::uint32_t outputSize,
    TyeAbiModuleError*) noexcept;

struct ResourceLoadInvocation;
class AccessBindInvocation final {
public:
    static void AppendHostInterfaces(std::vector<HostInterfaceContract>&);
    static TyeAccessBindV1 Table(void*) noexcept;
    static TyeResourceBindingHostV1 ResourceTable(void*) noexcept;
    AccessBindInvocation(AccessRegistry*, CommandBindContext&, ResourceLoadInvocation&,
        ModuleGenerationOwner, const AsyncRuntimeGrant&, TyeAbiHostExtensionQueryApi) noexcept;
    ~AccessBindInvocation();
    AccessBindInvocation(const AccessBindInvocation&) = delete;
    AccessBindInvocation& operator=(const AccessBindInvocation&) = delete;
    TyeAbiHostExtensionQueryApi QueryApi() const noexcept;
    void Finish() noexcept;
private:
    static AccessBindInvocation* Resolve(void*) noexcept;
    bool Available() const noexcept;
    static std::uint32_t TYE_ABI_CALL Query(void*, const TyeAbiHostExtensionRequest*, void*, std::uint32_t, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL FromResource(void*, const TyeResourceGrantSourceV1*, TyeBacking*, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL Bind(void*, const TyeAccessRequestV1*, TyeAccessGrant*, TyeAbiModuleError*);
    static std::uint32_t TYE_ABI_CALL DeclareResourceBinding(void*, const TyeResourceBindingRequestV1*, TyeAccessGrant*, TyeAbiModuleError*);
    AccessRegistry* _directory;
    CommandBindContext& _command;
    ResourceLoadInvocation& _loads;
    ModuleGenerationOwner _owner;
    const AsyncRuntimeGrant& _grant;
    TyeAbiHostExtensionQueryApi _fallback;
    AccessBindInvocation* _previous;
    std::uint64_t _identity;
    HostCallbackExecutionScope _execution;
    std::array<AccessBackingHandle, 128> _sources{};
    std::size_t _sourceCount = 0;
    bool _active = true;
};
}
#endif

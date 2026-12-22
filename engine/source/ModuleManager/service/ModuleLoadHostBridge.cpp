#include "ModuleLoadHostBridge.hpp"

#include <algorithm>
#include <cstring>

namespace tye::detail {
namespace {

void SetCAbiServiceError(
    TyeAbiModuleError* error,
    const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* target, std::size_t capacity,
                         const char* source) noexcept {
        if (target == nullptr || source == nullptr || capacity == 0) return;
        const auto size = std::min(std::strlen(source), capacity - 1);
        std::memcpy(target, source, size);
        target[size] = '\0';
    };
    copy(error->Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY, code);
    copy(error->Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY, message);
}

std::uint32_t TYE_ABI_CALL UnsupportedControlDeclare(
    void*, const TyeAbiControlAccessRequest*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.control_service_unavailable",
        "Control access requires a World Command callback execution context.");
    return 0;
}

std::uint32_t TYE_ABI_CALL UnsupportedControlResolve(
    void*, TyeAbiOpaqueHandle, const TyeAbiExecutionIdentity*,
    TyeAbiControlAccessView*, TyeAbiModuleError* error) {
    return UnsupportedControlDeclare(nullptr, nullptr, nullptr, error);
}

std::uint32_t TYE_ABI_CALL UnsupportedControlRelease(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    return UnsupportedControlDeclare(nullptr, nullptr, nullptr, error);
}

std::uint32_t TYE_ABI_CALL UnsupportedControlOwner(
    void*, TyeAbiOpaqueHandle, TyeAbiGenerationOwner*, TyeAbiModuleError* error) {
    return UnsupportedControlDeclare(nullptr, nullptr, nullptr, error);
}

void TYE_ABI_CALL UnsupportedControlEnd(
    void*, const TyeAbiExecutionIdentity*) {}

TyeAbiControlAccessHostApi MakeUnsupportedControls() noexcept {
    TyeAbiControlAccessHostApi result{};
    result.StructSize = sizeof(result);
    result.InterfaceVersion = 1;
    result.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    result.ProviderIdentity = 1;
    result.Context = reinterpret_cast<void*>(1);
    result.Declare = &UnsupportedControlDeclare;
    result.Resolve = &UnsupportedControlResolve;
    result.Release = &UnsupportedControlRelease;
    result.QueryOwner = &UnsupportedControlOwner;
    result.EndExecution = &UnsupportedControlEnd;
    return result;
}

std::uint32_t TYE_ABI_CALL UnsupportedPortRegister(
    void*, const TyeAbiHostPortRegistration*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.port_service_unavailable",
        "Host Port registration requires a World object Host context.");
    return 0;
}

std::uint32_t TYE_ABI_CALL UnsupportedPortUnregister(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    return UnsupportedPortRegister(nullptr, nullptr, nullptr, error);
}

std::uint32_t TYE_ABI_CALL UnsupportedPortConnect(
    void*, const TyeAbiHostPortConnection*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    return UnsupportedPortRegister(nullptr, nullptr, nullptr, error);
}

std::uint32_t TYE_ABI_CALL UnsupportedPortDisconnect(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    return UnsupportedPortRegister(nullptr, nullptr, nullptr, error);
}

}  // namespace

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::Allocate(
    void* context,
    std::uint64_t type,
    TyeAbiHandle* output,
    TyeAbiModuleError* error) {
    auto* bridge = static_cast<ModuleLoadResourceBridge*>(context);
    if (bridge == nullptr || bridge->Source.Allocate == nullptr ||
        output == nullptr) {
        SetCAbiServiceError(
            error, "module.resource_service_unavailable",
            "The load-time Resource service is unavailable.");
        return 0;
    }
    abi::ResourceIdentity handle{};
    abi::ModuleError converted{};
    const auto accepted = bridge->Source.Allocate(
        bridge->Source.Context, static_cast<TypeId>(type), &handle,
        &converted);
    if (accepted == 0) {
        SetCAbiServiceError(error, converted.Code, converted.Message);
        return 0;
    }
    *output = TyeAbiHandle{handle.Index, handle.Generation};
    return 1;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::Release(
    void* context,
    std::uint64_t type,
    TyeAbiHandle handle,
    TyeAbiModuleError* error) {
    auto* bridge = static_cast<ModuleLoadResourceBridge*>(context);
    if (bridge == nullptr || bridge->Source.Release == nullptr) {
        SetCAbiServiceError(
            error, "module.resource_service_unavailable",
            "The load-time Resource service is unavailable.");
        return 0;
    }
    abi::ModuleError converted{};
    const auto accepted = bridge->Source.Release(
        bridge->Source.Context, static_cast<TypeId>(type),
        abi::ResourceIdentity{handle.Index, handle.Generation},
        &converted);
    if (accepted == 0) SetCAbiServiceError(error, converted.Code, converted.Message);
    return accepted;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::RetainForReload(
    void* context,
    std::uint64_t type,
    TyeAbiHandle handle,
    TyeAbiModuleError* error) {
    auto* bridge = static_cast<ModuleLoadResourceBridge*>(context);
    if (bridge == nullptr || bridge->Source.RetainForReload == nullptr) {
        SetCAbiServiceError(
            error, "module.resource_service_unavailable",
            "The load-time Resource service is unavailable.");
        return 0;
    }
    abi::ModuleError converted{};
    const auto accepted = bridge->Source.RetainForReload(
        bridge->Source.Context, static_cast<TypeId>(type),
        abi::ResourceIdentity{handle.Index, handle.Generation},
        &converted);
    if (accepted == 0) SetCAbiServiceError(error, converted.Code, converted.Message);
    return accepted;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::IsActive(
    void* context,
    std::uint64_t type,
    TyeAbiHandle handle) {
    auto* bridge = static_cast<ModuleLoadResourceBridge*>(context);
    return bridge == nullptr || bridge->Source.IsActive == nullptr
               ? 0u
               : bridge->Source.IsActive(
                     bridge->Source.Context, static_cast<TypeId>(type),
                     abi::ResourceIdentity{handle.Index, handle.Generation});
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::Unsupported(
    void*, const TyeAbiResourceRequest*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.resource_lease_service_unavailable",
        "Resource leases require a Command callback execution context.");
    return 0;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::UnsupportedBorrow(
    void*, TyeAbiOpaqueHandle, const TyeAbiResourceRequest*,
    TyeAbiResourceView*, TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.resource_lease_service_unavailable",
        "Resource leases require a Command callback execution context.");
    return 0;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::UnsupportedQuery(
    void*, TyeAbiOpaqueHandle, TyeAbiResourceView*,
    TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.resource_lease_service_unavailable",
        "Resource leases require a Command callback execution context.");
    return 0;
}

std::uint32_t TYE_ABI_CALL ModuleLoadResourceBridge::UnsupportedRelease(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    SetCAbiServiceError(
        error, "module.resource_lease_service_unavailable",
        "Resource leases require a Command callback execution context.");
    return 0;
}

void TYE_ABI_CALL ModuleLoadResourceBridge::EndExecution(
    void*, const TyeAbiExecutionIdentity*) {}

TyeAbiResourceHostApi ModuleLoadResourceBridge::Api() noexcept {
    TyeAbiResourceHostApi result{};
    result.StructSize = sizeof(result);
    result.InterfaceVersion = 1;
    result.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    result.ProviderIdentity = reinterpret_cast<std::uintptr_t>(this);
    result.Context = this;
    result.Allocate = &Allocate;
    result.Release = &Release;
    result.RetainForReload = &RetainForReload;
    result.IsActive = &IsActive;
    result.Declare = &Unsupported;
    result.Borrow = &UnsupportedBorrow;
    result.ReleaseBorrow = &UnsupportedRelease;
    result.QueryBorrow = &UnsupportedQuery;
    result.EndExecution = &EndExecution;
    return result;
}

void SetUnsupportedLoadTables(
    TyeAbiModuleLoadHost& host,
    void* context) noexcept {
    host.Controls = MakeUnsupportedControls();
    host.Controls.Context = context;
    host.Ports = TyeAbiHostPortHostApi{
        sizeof(TyeAbiHostPortHostApi),
        1,
        TYE_ABI_MODULE_HOST_CONTRACT_HASH,
        context,
        &UnsupportedPortRegister,
        &UnsupportedPortUnregister,
        &UnsupportedPortConnect,
        &UnsupportedPortDisconnect,
        {0, 0, 0, 0},
    };
}

std::uint32_t TYE_ABI_CALL ModuleLoadHostServices::QueryProtocol(
    void* opaque, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t bytes, TyeAbiModuleError*) noexcept {
    if (!opaque || !request || !output ||
        request->StructSize != sizeof(*request) || request->MinimumVersion != 1 ||
        request->MinimumStructSize != sizeof(TyeModuleLoadServicesV1) ||
        request->Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
        request->InterfaceId != TYE_MODULE_LOAD_SERVICES_ID ||
        request->ContractHash != TYE_MODULE_LOAD_SERVICES_HASH ||
        request->Reserved[0] || request->Reserved[1] ||
        bytes < sizeof(TyeModuleLoadServicesV1)) return 0;
    const auto* services = HostCallbackContext<ModuleLoadHostServices>::Resolve(opaque);
    if (!services) return 0;
    std::memcpy(output, &services->Protocol, sizeof(services->Protocol));
    return 1;
}

}  // namespace tye::detail

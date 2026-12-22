#include "LocationObjectFixture.hpp"
#include <cstring>
#include <stdexcept>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
namespace {
LocationObjectEvidence* Evidence = nullptr;
struct Unload { ~Unload() { if (Evidence) ++Evidence->Unloads; } } OnUnload;
uint32_t TYE_ABI_CALL Construct(void* p, void* storage, uint64_t bytes,
    const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    auto& e = *static_cast<LocationObjectEvidence*>(p); ++e.Constructs;
    if (e.OwnerThread != std::this_thread::get_id()) ++e.WrongThread;
    e.SavedQuery = host->Extensions;
    if (e.FailConstruct) { std::strcpy(error->Code, "fixture.construct_declined"); return 0; }
    if (bytes != sizeof(uint64_t)) return 0;
    *static_cast<uint64_t*>(storage) = 123;
    if (e.CloseConstruct) e.Close(e.CloseContext);
    return 1;
}
uint32_t TYE_ABI_CALL Bind(void* p, void*, const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    auto& e = *static_cast<LocationObjectEvidence*>(p); ++e.Binds;
    if (e.OwnerThread != std::this_thread::get_id()) ++e.WrongThread;
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = 1;
    request.Scope = TYE_ABI_HOST_SCOPE_OBJECT; request.InterfaceId = TYE_ACCESS_PROVIDER_INTERFACE_ID;
    request.ContractHash = TYE_ACCESS_PROVIDER_CONTRACT_HASH; request.MinimumStructSize = sizeof(TyeAccessProviderV1);
    TyeAccessProviderV1 provider{}; TyeAbiModuleError queryError{};
    const auto queried = host->Extensions.QueryExtension(host->Extensions.Context, &request, &provider, sizeof(provider), &queryError);
    // No grant is installed by this fixture. The actual BindWindow must route
    // to the original session checker, not grant capability because of Claim.
    if (!queried && std::strcmp(queryError.Code, "access.session_closed") == 0) ++e.WindowOpen;
    TyeAbiControlAccessRequest control{}; TyeAbiOpaqueHandle token{1, 2, 3};
    // Object Bind is not a Command binding/execution window. J replaced the
    // unavailable placeholder with these two precise authorization failures.
    if (!host->Controls.Declare(host->Controls.Context, &control, &token, &queryError) &&
        std::strcmp(queryError.Code, "control.location_binding_mismatch") == 0 &&
        !token.Index && !token.Generation && !token.Provider) ++e.ControlDenied;
    TyeAbiExecutionIdentity execution{}; TyeAbiControlAccessView view{};
    view.StructSize = sizeof(view); view.Borrow = {4, 5, 6};
    view.Interface = &e; view.Instance = &e;
    if (!host->Controls.Resolve(host->Controls.Context, token, &execution, &view, &queryError) &&
        std::strcmp(queryError.Code, "control.location_execution_mismatch") == 0 &&
        !view.Borrow.Index && !view.Borrow.Generation && !view.Borrow.Provider &&
        !view.Interface && !view.Instance) ++e.ControlDenied;
    if (host->Capabilities.Acquire || host->Capabilities.AcquireForOwner) return 0;
    if (e.CloseBind) e.Close(e.CloseContext);
    if (e.ThrowBind) throw std::runtime_error("fixture Bind rejection by exception");
    if (e.FailBind) { std::strcpy(error->Code, "fixture.bind_declined"); return 0; }
    return 1;
}
void TYE_ABI_CALL Destroy(void* p, void*) {
    auto& e = *static_cast<LocationObjectEvidence*>(p); ++e.Destroys;
    if (e.OwnerThread != std::this_thread::get_id()) ++e.WrongThread;
    TyeAbiHostExtensionRequest request{}; TyeAccessProviderV1 provider{}; TyeAbiModuleError error{};
    if (!e.SavedQuery.QueryExtension(e.SavedQuery.Context, &request, &provider, sizeof(provider), &error) &&
        std::strcmp(error.Code, "host.extension_unavailable") == 0) ++e.WindowClosed;
}
}
extern "C" TYE_ABI_EXPORT TyeObjectLifecycleV2 GetLocationObjectLifecycle(LocationObjectEvidence* e) {
    Evidence = e;
    TyeObjectLifecycleV2 table{}; table.StructSize = sizeof(table); table.InterfaceVersion = 2;
    table.ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH; table.Context = e;
    table.Construct = Construct; table.Bind = Bind; table.Destroy = Destroy; return table;
}

#ifndef TYE_TEST_RUNTIME_GRANT_FIXTURE_HPP
#define TYE_TEST_RUNTIME_GRANT_FIXTURE_HPP

#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

// Test-only capability: configure the next candidate before object preparation.
// The backing still passes through the real CommandBind authorization path.
struct RuntimeGrantFixtureApi {
    static constexpr tye::TypeId TyeCapabilityId = tye::MakeTypeId("test.runtime.grant.configure");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash = 0x36fbea7197021245ull;
    void (*Configure)(TyeAbiOpaqueHandle, unsigned*) noexcept;
};

#ifdef TYE_RUNTIME_FIXTURE_GRANT
namespace {
TyeAbiOpaqueHandle GrantFixtureBacking{};
unsigned* GrantFixtureRuns = nullptr;
const RuntimeGrantFixtureApi GrantFixtureApi{[](TyeAbiOpaqueHandle backing, unsigned* runs) noexcept {
    GrantFixtureBacking = backing; GrantFixtureRuns = runs;
}};
struct RuntimeGrantObject {
    TyeAbiOpaqueHandle Backing = GrantFixtureBacking;
    unsigned* Runs = GrantFixtureRuns;
    TyePlanHostV1 Host{};
    TyePlanCommandV2 Command{};
    explicit RuntimeGrantObject(const tye::abi::ObjectHostContext&) {}
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& source, TyeAbiModuleError*) noexcept {
        source = {};
        source.Header = {sizeof(source), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};
        source.Snapshot = [](void* opaque, std::uint32_t version, std::uint64_t hash,
            TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || bytes < sizeof(*out) || version != 1 || hash != TYE_PLAN_VIEW_HASH) return 0;
            auto& self = *static_cast<RuntimeGrantObject*>(opaque);
            self.Host = {}; self.Host.StructSize = sizeof(self.Host); self.Host.Version = 1;
            self.Host.ContractHash = TYE_PLAN_HOST_HASH; self.Host.LocalHost = 1;
            self.Host.Name = {"Grant.Candidate", 15};
            self.Command = {}; self.Command.StructSize = sizeof(self.Command);
            self.Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION; self.Command.ContractHash = TYE_PLAN_COMMAND_HASH;
            self.Command.Identity = {1, 1, 1}; self.Command.Name = {"Grant.Read", 10};
            self.Command.Context = &self;
            self.Command.Bind = [](void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) -> std::uint32_t {
                auto& object = *static_cast<RuntimeGrantObject*>(p);
                TyeAccessBindV1 access{};
                TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(access), TYE_ABI_HOST_SCOPE_COMMAND_BIND,
                    TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, {}};
                if (!host->Extensions.QueryExtension(host->Extensions.Context, &query, &access, sizeof(access), error)) return 0;
                TyeAccessRequestV1 request{}; request.StructSize = sizeof(request);
                request.Backing = object.Backing; request.LayoutRevision = 1; request.Mode = TYE_ABI_ACCESS_READ;
                TyeAccessGrant grant{};
                return access.Bind(access.Header.Context, &request, &grant, error);
            };
            self.Command.Run = [](void* p, const TyeAbiCommandRunHostApi*) -> TyeAbiCommandResult {
                auto& object = *static_cast<RuntimeGrantObject*>(p);
                if (object.Runs) ++*object.Runs;
                TyeAbiCommandResult result{}; result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
            };
            *out = {}; out->StructSize = sizeof(*out); out->InterfaceVersion = 1;
            out->ContractHash = TYE_PLAN_VIEW_HASH; out->Revision = 1; out->Name = self.Host.Name;
            out->Hosts = &self.Host; out->HostCount = 1; out->Commands = &self.Command; out->CommandCount = 1;
            return 1;
        };
        source.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {};
        return 1;
    }
};
}
#endif
#endif

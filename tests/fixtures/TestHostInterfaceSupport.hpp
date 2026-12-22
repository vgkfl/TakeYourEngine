#pragma once
#include <Executor/include/coreOnly/tye/executor/AsyncHostExtensionRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <ModuleManager/include/Support/tye/module/HostRequest.hpp>
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <stdexcept>
// Test composition roots use the same actual descriptors as Bootstrapper.
inline const std::vector<tye::HostInterfaceContract>& TestHostInterfaceSupport() {
    static const auto contracts = [] {
        std::vector<tye::HostInterfaceContract> result;
        tye::detail::AppendExecutorHostInterfaces(result);
        tye::AppendAccessHostInterfaces(result);
        return result;
    }();
    return contracts;
}
inline std::vector<tye::abi::HostRequest> TestDeclaredHostRequests(
    const std::vector<std::string>& required, const std::vector<std::string>& optional) {
    std::vector<tye::abi::HostRequest> result;
    const auto append = [&](const auto& features, std::uint32_t flags) {
        for (const auto& feature : features) {
            TyeHostRequestV1 rows[7];
            auto count = TyeAuthorHostRequestsV1({feature.data(), feature.size()}, flags, rows, 7);
            if (!count) throw std::runtime_error("Unknown test feature needs an explicit request");
            for (std::uint32_t i = 0; i < count; ++i) result.push_back(tye::abi::HostRequest::Copy(rows[i]));
        }
    };
    append(required, TYE_PROTOCOL_REQUIRED); append(optional, TYE_PROTOCOL_OPTIONAL);
    if (!tye::abi::NormalizeHostRequests(result, required, optional, true))
        throw std::runtime_error("Invalid test declaration");
    return result;
}
template<class Grant> void TestAttachHostSelection(Grant& grant) {
    auto selection = std::make_shared<tye::HostContractSelection>();
    for (const std::string feature : {"access-grant", "completion-adapter", "local-state", "result-borrow",
            "structured-task", "trigger", "trigger-occurrence", "work-token"}) {
        const auto bit = tye::service::AsyncFeatureBit(feature);
        if (!(grant.GrantedFeatures & bit)) continue;
        const auto requests = TestDeclaredHostRequests({feature}, {});
        for (const auto& request : requests) {
            const auto& support = TestHostInterfaceSupport();
            const auto found = std::find_if(support.begin(), support.end(), [&](const auto& h) {
                return h.Id == request.InterfaceId && h.Hash == request.ContractHash &&
                    h.Version == request.InterfaceVersion && h.Scope == request.Scope && h.Lifetime == request.Lifetime &&
                    h.AcceptsPrefix(request.MinimumPrefixSize) && (h.Operations & bit);
            });
            if (found == support.end()) throw std::runtime_error("Test requires an unimplemented Host contract");
            selection->Contracts.push_back({bit, tye::service::HashAsyncText(feature), *found, request.MinimumPrefixSize});
        }
    }
    grant.SelectionFingerprint = selection->Fingerprint();
    grant.Selection = std::move(selection);
}

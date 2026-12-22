#pragma once
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

namespace tye::abi {
// Owned declaration values; neither selected Host contracts nor permissions.
struct HostRequest final {
    std::string Feature;
    std::uint32_t Flags = 0, Scope = 0;
    std::uint64_t InterfaceId = 0, ContractHash = 0;
    std::uint32_t InterfaceVersion = 0, MinimumPrefixSize = 0, Lifetime = 0;
    TyeHostRequestV1 Record() const noexcept {
        return {sizeof(TyeHostRequestV1), 1, TYE_HOST_REQUEST_HASH,
            {Feature.data(), Feature.size()}, Flags, Scope, InterfaceId, ContractHash,
            InterfaceVersion, MinimumPrefixSize, Lifetime, 0};
    }
    static HostRequest Copy(const TyeHostRequestV1& r) {
        return {std::string(r.Feature.Data, r.Feature.Size), r.Flags, r.Scope,
            r.InterfaceId, r.ContractHash, r.InterfaceVersion, r.MinimumPrefixSize, r.Lifetime};
    }
    friend bool operator==(const HostRequest&, const HostRequest&) = default;
};
inline bool HostRequestLess(const HostRequest& a, const HostRequest& b) {
    const auto ar = a.Record(), br = b.Record();
    const auto text = TyeDeclarationCompareText(ar.Feature, br.Feature);
    return text ? text < 0 : std::tie(a.InterfaceId, a.Scope) < std::tie(b.InterfaceId, b.Scope);
}
inline bool NormalizeHostRequests(std::vector<HostRequest>& requests,
    const std::vector<std::string>& required, const std::vector<std::string>& optional,
    bool present) {
    if (!present && !requests.empty()) return false;
    std::sort(requests.begin(), requests.end(), HostRequestLess);
    // Borrowed indexes only: O(R + F) storage, no copied feature strings.
    // Load's existing metadata conversion estimate reserves 512 bytes per
    // record (in addition to 4x source bytes); these entries use <=16 each.
    struct FeatureEntry { const std::string* Name; std::uint32_t Flags; };
    static_assert(sizeof(FeatureEntry) <= 16 && sizeof(const HostRequest*) <= 16);
    std::vector<FeatureEntry> features;
    features.reserve(required.size() + optional.size());
    for (const auto& f : required) features.push_back({&f, TYE_PROTOCOL_REQUIRED});
    for (const auto& f : optional) features.push_back({&f, TYE_PROTOCOL_OPTIONAL});
    const auto compareText = [](const std::string& a, const std::string& b) {
        return TyeDeclarationCompareText({a.data(), a.size()}, {b.data(), b.size()});
    };
    std::sort(features.begin(), features.end(), [&](const auto& a, const auto& b) {
        return compareText(*a.Name, *b.Name) < 0;
    });
    // Merge feature groups with request groups. Repeated entries in the same
    // feature list retain their old meaning; overlap between the lists rejects.
    std::size_t requestIndex = 0;
    for (std::size_t i = 0; i < features.size();) {
        const auto& name = *features[i].Name;
        auto flags = features[i++].Flags;
        while (i < features.size() && *features[i].Name == name) flags |= features[i++].Flags;
        if (flags == (TYE_PROTOCOL_REQUIRED | TYE_PROTOCOL_OPTIONAL) ||
            requestIndex == requests.size() || requests[requestIndex].Feature != name) return false;
        do {
            if (requests[requestIndex].Flags != flags) return false;
            ++requestIndex;
        } while (requestIndex < requests.size() && requests[requestIndex].Feature == name);
    }
    if (requestIndex != requests.size()) return false;
    std::vector<const HostRequest*> contracts;
    contracts.reserve(requests.size());
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& a = requests[i]; const auto record = a.Record();
        if (!TyeValidateHostRequestV1(&record)) return false;
        if (i && !HostRequestLess(requests[i-1], a)) return false;
        contracts.push_back(&a);
    }
    std::sort(contracts.begin(), contracts.end(), [](const auto* a, const auto* b) {
        return std::tie(a->InterfaceId, a->Scope) < std::tie(b->InterfaceId, b->Scope);
    });
    for (std::size_t i = 1; i < contracts.size(); ++i) {
        const auto& a = *contracts[i]; const auto& b = *contracts[i-1];
        if (a.InterfaceId == b.InterfaceId && a.Scope == b.Scope &&
            (a.InterfaceVersion != b.InterfaceVersion || a.ContractHash != b.ContractHash ||
             a.Lifetime != b.Lifetime)) return false;
    }
    return true;
}
}

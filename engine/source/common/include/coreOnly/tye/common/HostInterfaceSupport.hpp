#pragma once
#include <cstdint>
#include <span>
#include <vector>
#include <memory>
#include <string_view>
namespace tye {
// Host implementation evidence, never module declaration content.
struct HostInterfaceContract final {
    std::uint64_t Id = 0, Hash = 0;
    std::uint32_t Version = 0, Size = 0, Scope = 0;
    std::uint32_t Lifetime = 0, MinimumPrefix = 0, PrefixStep = 0;
    enum class Acquisition : std::uint32_t { Query, Returned };
    Acquisition Via = Acquisition::Query;
    std::uint64_t Operations = 0;
    bool AcceptsPrefix(std::uint32_t prefix) const noexcept {
        return prefix >= MinimumPrefix && prefix <= Size &&
            (PrefixStep ? (prefix - MinimumPrefix) % PrefixStep == 0 : prefix == Size);
    }
    friend bool operator==(const HostInterfaceContract&, const HostInterfaceContract&) = default;
};
struct SelectedHostInterface final {
    std::uint64_t Feature = 0, FeatureIdentity = 0;
    HostInterfaceContract Actual;
    std::uint32_t RequestedPrefix = 0;
    friend bool operator==(const SelectedHostInterface&, const SelectedHostInterface&) = default;
};
struct HostContractSelection final {
    // Keep the generation metadata reservation alive with the immutable values.
    std::shared_ptr<const void> MetadataBudgetLifetime;
    std::vector<SelectedHostInterface> Contracts;
    std::uint64_t Fingerprint() const noexcept {
        std::uint64_t hash = 1469598103934665603ull;
        const auto add = [&](std::uint64_t v) { hash = (hash ^ v) * 1099511628211ull; };
        for (const unsigned char c : std::string_view{"tye.host-contract-selection/1"}) add(c);
        add(Contracts.size());
        for (const auto& r : Contracts) {
            add(r.FeatureIdentity); add(r.Feature); add(r.Actual.Id); add(r.Actual.Hash);
            add(r.Actual.Version); add(r.Actual.Scope); add(r.Actual.Lifetime);
            add(r.Actual.Size); add(r.Actual.MinimumPrefix); add(r.Actual.PrefixStep);
            add(r.Actual.Operations);
            add(static_cast<std::uint32_t>(r.Actual.Via)); add(r.RequestedPrefix);
        }
        return hash ? hash : 1;
    }
    bool Allows(std::uint64_t id, std::uint64_t hash, std::uint32_t version,
        std::uint32_t scope, std::uint32_t lifetime) const noexcept {
        for (const auto& r : Contracts)
            if (r.Actual.Id == id && r.Actual.Hash == hash && r.Actual.Version == version &&
                r.Actual.Scope == scope && r.Actual.Lifetime == lifetime &&
                r.Actual.Via == HostInterfaceContract::Acquisition::Query) return true;
        return false;
    }
};
inline bool SupportsHostInterface(std::span<const HostInterfaceContract> entries,
    std::uint64_t id, std::uint64_t hash, std::uint32_t version, std::uint32_t size, std::uint32_t scope) noexcept {
    for (const auto& entry : entries)
        if (entry.Id == id && entry.Hash == hash && entry.Version == version && entry.Size >= size && entry.Scope == scope) return true;
    return false;
}
}

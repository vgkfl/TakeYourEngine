#ifndef TYE_MODULE_CLIENT_RETIREMENT_TOKEN_HPP
#define TYE_MODULE_CLIENT_RETIREMENT_TOKEN_HPP

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <type_traits>

namespace tye::module {

// Only data crosses a module boundary. Every module compiles the atomic and
// free operations locally, so retirement never calls back into an unloaded DSO.
struct ClientRetirementToken final {
    alignas(std::uint64_t) std::uint64_t References;
    std::uint32_t Retired;
};

static_assert(std::is_trivial_v<ClientRetirementToken> &&
              std::is_standard_layout_v<ClientRetirementToken>);

inline ClientRetirementToken* CreateClientRetirementToken() noexcept {
    auto* token = static_cast<ClientRetirementToken*>(
        std::malloc(sizeof(ClientRetirementToken)));
    if (token) {
        token->References = 1;
        token->Retired = 0;
    }
    return token;
}

inline void RetainClientRetirementToken(ClientRetirementToken* token) noexcept {
    if (token) std::atomic_ref(token->References).fetch_add(1, std::memory_order_relaxed);
}

inline void RetireClientRetirementToken(ClientRetirementToken* token) noexcept {
    if (token) std::atomic_ref(token->Retired).store(1, std::memory_order_release);
}

inline bool IsClientRetirementTokenRetired(
    ClientRetirementToken* token) noexcept {
    return token &&
           std::atomic_ref(token->Retired).load(std::memory_order_acquire) != 0;
}

inline void ReleaseClientRetirementToken(ClientRetirementToken* token) noexcept {
    if (token && std::atomic_ref(token->References).fetch_sub(
                     1, std::memory_order_acq_rel) == 1)
        std::free(token);
}

} // namespace tye::module

#endif

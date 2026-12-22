#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#if defined(_WIN32)
#define TYE_ABI11_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#define TYE_ABI11_FIXTURE_EXPORT \
    extern "C" __attribute__((visibility("default")))
#endif

namespace {

struct ModuleError final {
    char Code[64]{};
    char Message[384]{};
};

void CopyText(char* destination, std::size_t capacity, std::string_view text) {
    const auto size = std::min(capacity - 1, text.size());
    std::memcpy(destination, text.data(), size);
    destination[size] = '\0';
}

}  // namespace

TYE_ABI11_FIXTURE_EXPORT std::uint32_t TYE_LoadModule(
    std::uint32_t hostAbiVersion,
    const void*,
    void*,
    ModuleError* error) noexcept {
    if (error != nullptr) {
        *error = {};
        CopyText(
            error->Code,
            sizeof(error->Code),
            "runtime_module.host_abi_mismatch");
        CopyText(
            error->Message,
            sizeof(error->Message),
            hostAbiVersion == 11
                ? "The frozen ABI 11 fixture rejected an invalid host context."
                : "The frozen ABI 11 fixture cannot load into an ABI 13 host.");
    }
    return 0;
}

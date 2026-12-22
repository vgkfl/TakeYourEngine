#ifndef TYE_MODULE_MANAGER_SERVICE_MODULE_SHADOW_CACHE_HPP
#define TYE_MODULE_MANAGER_SERVICE_MODULE_SHADOW_CACHE_HPP

#include <filesystem>
#include <optional>
#include <string_view>
#include <utility>

namespace tye::service {

// The caller owns destination cleanup as soon as exclusive creation succeeds,
// including a subsequent copy failure or exception. Existing files stay foreign.
bool CopyModuleShadowFile(const std::filesystem::path& source,
    const std::filesystem::path& destination, bool& created, std::error_code& error);

// Private disk optimization. A lease protects one immutable image until after
// dlclose and shadow retirement. No slot is issued twice in one process.
class ModuleShadowCacheLease final {
public:
    ~ModuleShadowCacheLease();
    ModuleShadowCacheLease(const ModuleShadowCacheLease&) = delete;
    ModuleShadowCacheLease& operator=(const ModuleShadowCacheLease&) = delete;
    ModuleShadowCacheLease(ModuleShadowCacheLease&&) noexcept;
    ModuleShadowCacheLease& operator=(ModuleShadowCacheLease&&) noexcept;
    // Called after the generation and its mapped image are retired.
    bool RemoveCachedImage(std::error_code& error) noexcept;
    const std::filesystem::path& Path() const noexcept { return _path; }
    static std::optional<ModuleShadowCacheLease> TryAcquire(
        const std::filesystem::path& source, const std::filesystem::path& shadowRoot,
        std::string_view name) noexcept;

private:
    ModuleShadowCacheLease(std::filesystem::path path, int descriptor)
        : _path(std::move(path)), _descriptor(descriptor) {}
    std::filesystem::path _path;
    int _descriptor = -1;
};

} // namespace tye::service
#endif

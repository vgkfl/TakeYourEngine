#ifndef TYE_CORE_MODULEMANAGER_SHAREDLIBRARY_HPP
#define TYE_CORE_MODULEMANAGER_SHAREDLIBRARY_HPP
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
namespace tye::service {
class SharedLibrary final {
public:
    SharedLibrary() noexcept = default;
    ~SharedLibrary() = default;
    SharedLibrary(const SharedLibrary&) = delete;
    SharedLibrary& operator=(const SharedLibrary&) = delete;
    SharedLibrary(SharedLibrary&&) noexcept = default;
    SharedLibrary& operator=(SharedLibrary&& other) noexcept;
    static Result<SharedLibrary> Open(const std::filesystem::path& path);
    Result<void*> FindSymbol(std::string_view name) const;
    bool IsOpen() const noexcept { return _library.IsOpen(); }
    std::shared_ptr<const void> CodeLifetime() const noexcept { return _library.CodeLifetime(); }
    bool Close() noexcept { return _library.Close(); }
    void Abandon() noexcept { _library.RetainUntilProcessExit(); }
private:
    explicit SharedLibrary(NativeLibrary library) noexcept : _library(std::move(library)) {}
    NativeLibrary _library;
};
} // namespace tye::service
#endif

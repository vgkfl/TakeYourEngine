#ifndef TYE_CORE_BOOTSTRAPPER_DYNAMICLIBRARY_HPP
#define TYE_CORE_BOOTSTRAPPER_DYNAMICLIBRARY_HPP
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
namespace tye::bootstrap {
class DynamicLibrary final {
public:
    DynamicLibrary() noexcept = default;
    ~DynamicLibrary() = default;
    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;
    DynamicLibrary(DynamicLibrary&&) noexcept = default;
    DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;
    static Result<DynamicLibrary> Open(const std::filesystem::path& path);
    Result<void*> FindSymbol(std::string_view name) const;
    bool IsOpen() const noexcept { return _library.IsOpen(); }
    std::shared_ptr<const void> CodeLifetime() const noexcept { return _library.CodeLifetime(); }
    void Close() noexcept { _library.Release(); }
    void RetainUntilProcessExit() noexcept { _library.RetainUntilProcessExit(); }
private:
    explicit DynamicLibrary(NativeLibrary library) noexcept : _library(std::move(library)) {}
    NativeLibrary _library;
};
} // namespace tye::bootstrap
#endif

#ifndef TYE_CORE_COMMON_NATIVE_LIBRARY_HPP
#define TYE_CORE_COMMON_NATIVE_LIBRARY_HPP
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string_view>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
namespace tye {
struct NativeLibraryErrors {
    const char* EmptyPath = "library.path_empty";
    const char* OpenFailed = "library.open_failed";
    const char* AllocationFailed = "library.owner_allocation_failed";
    const char* Closed = "library.closed";
    const char* EmptySymbol = "library.symbol_empty";
    const char* MissingSymbol = "library.symbol_missing";
};
enum class NativeLibraryRetention { Explicit, CloseFailed };
struct NativeLibraryResidency {
    std::size_t Explicit = 0;
    std::size_t CloseFailed = 0;
};
// Common platform handle and code-lifetime owner. Domain instances and their
// drain barriers stay with ModuleManager, ResourceManager and Bootstrapper.
class NativeLibrary final {
public:
    NativeLibrary() noexcept = default;
    ~NativeLibrary();
    NativeLibrary(NativeLibrary&&) noexcept;
    NativeLibrary& operator=(NativeLibrary&&) noexcept;
    NativeLibrary(const NativeLibrary&) = delete;
    NativeLibrary& operator=(const NativeLibrary&) = delete;
    static Result<NativeLibrary> Open(const std::filesystem::path&, NativeLibraryErrors = {});
    Result<void*> FindSymbol(std::string_view, NativeLibraryErrors = {}) const;
    bool IsOpen() const noexcept;
    // Explicit physical close requires exclusive ownership. Failure keeps the
    // handle available to the domain for a later retirement attempt.
    bool Close() noexcept;
    // Release this owner; remaining code pins defer the final physical close.
    void Release() noexcept;
    void RetainUntilProcessExit() noexcept;
    std::shared_ptr<const void> CodeLifetime() const noexcept;
    static NativeLibraryResidency Residency() noexcept;
    using ResidencyVisitor = void (*)(void*, const std::filesystem::path&, NativeLibraryRetention) noexcept;
    static void VisitResidency(ResidencyVisitor, void*) noexcept;
private:
    struct State;
    explicit NativeLibrary(std::shared_ptr<State> state) noexcept;
    std::shared_ptr<State> _state;
};
} // namespace tye
#endif

#include "DynamicLibrary.hpp"
#include <utility>
namespace tye::bootstrap {
namespace {
constexpr NativeLibraryErrors Errors{
    "bootstrap.dynamic_library_path_empty",
    "bootstrap.dynamic_library_open_failed",
    "bootstrap.dynamic_library_owner_allocation_failed",
    "bootstrap.dynamic_library_closed",
    "bootstrap.dynamic_library_symbol_empty",
    "bootstrap.dynamic_library_symbol_missing"};
}
DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
    if (this != &other) _library = std::move(other._library);
    return *this;
}
Result<DynamicLibrary> DynamicLibrary::Open(const std::filesystem::path& path) {
    auto library = NativeLibrary::Open(path, Errors);
    if (!library) return Result<DynamicLibrary>::Failure(library.GetError());
    return Result<DynamicLibrary>::Success(DynamicLibrary(std::move(library).Value()));
}
Result<void*> DynamicLibrary::FindSymbol(std::string_view name) const {
    return _library.FindSymbol(name, Errors);
}
} // namespace tye::bootstrap

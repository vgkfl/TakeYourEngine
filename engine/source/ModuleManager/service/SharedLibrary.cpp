#include "SharedLibrary.hpp"
#include <utility>
namespace tye::service {
namespace {
constexpr NativeLibraryErrors Errors{
    "hot_reload.library_open_failed",
    "hot_reload.library_open_failed",
    "hot_reload.library_owner_allocation_failed",
    "hot_reload.library_closed",
    "hot_reload.empty_symbol",
    "hot_reload.symbol_not_found"};
}
SharedLibrary& SharedLibrary::operator=(SharedLibrary&& other) noexcept {
    if (this != &other && Close()) _library = std::move(other._library);
    return *this;
}
Result<SharedLibrary> SharedLibrary::Open(const std::filesystem::path& path) {
    auto library = NativeLibrary::Open(path, Errors);
    if (!library) return Result<SharedLibrary>::Failure(library.GetError());
    return Result<SharedLibrary>::Success(SharedLibrary(std::move(library).Value()));
}
Result<void*> SharedLibrary::FindSymbol(std::string_view name) const {
    return _library.FindSymbol(name, Errors);
}
} // namespace tye::service

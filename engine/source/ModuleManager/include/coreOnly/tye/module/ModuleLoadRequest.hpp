#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_LOAD_REQUEST_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_LOAD_REQUEST_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

struct ModuleLoadRequest {
    std::string Name;
    std::filesystem::path SourceLibrary;
    std::filesystem::path ShadowDirectory;
    TypeId InterfaceId = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t MinimumInterfaceSize = 0;
    bool WatchSource = true;
    std::filesystem::path ManifestPath;
    // The Host supplies this only for immutable code in a leased release.
    std::shared_ptr<const void> ImmutableSourceLease;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_LOAD_REQUEST_HPP

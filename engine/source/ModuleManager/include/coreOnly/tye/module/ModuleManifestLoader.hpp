#ifndef TYE_CORE_MODULE_MANAGER_SERVICE_MODULE_MANIFEST_LOADER_HPP
#define TYE_CORE_MODULE_MANAGER_SERVICE_MODULE_MANIFEST_LOADER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <filesystem>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifest.hpp>

namespace tye::service {

Result<ModuleManifest> LoadModuleManifest(
    const std::filesystem::path& manifestPath);
Result<void> ValidateModuleManifest(const ModuleManifest& manifest);

}  // namespace tye::service

#endif  // TYE_CORE_MODULE_MANAGER_SERVICE_MODULE_MANIFEST_LOADER_HPP

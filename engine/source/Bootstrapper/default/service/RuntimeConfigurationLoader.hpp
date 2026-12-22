#ifndef TYE_BOOTSTRAPPER_DEFAULT_SERVICE_RUNTIME_CONFIGURATION_LOADER_HPP
#define TYE_BOOTSTRAPPER_DEFAULT_SERVICE_RUNTIME_CONFIGURATION_LOADER_HPP

#include <filesystem>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include "../base/RuntimeConfiguration.hpp"

namespace tye::service {

Result<RuntimeBootstrapConfiguration> LoadRuntimeConfiguration(
    const std::filesystem::path& path, const std::filesystem::path& executable = {},
    int inheritedEngineLease = -1);

}  // namespace tye::service

#endif  // TYE_BOOTSTRAPPER_DEFAULT_SERVICE_RUNTIME_CONFIGURATION_LOADER_HPP

#pragma once

#include "PackageInstallation.hpp"

namespace tye::package::detail {

// Project-scoped package storage has its own service boundary. Its operations
// use the package-directory lock and never own project sessions, profile edits,
// builds, World instances or runtime publication.
class PackageManager final {
public:
    package_abi::PackageLifecycleApi Lifecycle() noexcept {
        return {sizeof(package_abi::PackageLifecycleApi),0,this,&UpdateLocalPackage,&UninstallPackage};
    }
    package_abi::PackageManagerApi Interface() noexcept {
        return {sizeof(package_abi::PackageManagerApi), 0, this,
            &InstallLocalPlugin, &ListInstalledPlugins};
    }
};

} // namespace tye::package::detail

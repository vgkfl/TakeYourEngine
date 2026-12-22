// Reuse the production package owner in source-level Hub state tests.
#define TYE_LoadModuleBootstrap_v1 TYE_TestHubPackageBootstrap
#include "../../modules/ordinary/ProjectManager/module.cpp"
extern "C" const tye::package::abi::PackageManagerApi* TYE_TestHubPackages() {
    static const auto api=Packages.Interface();return &api;
}

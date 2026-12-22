#include <ProjectManager/include/Interface/tye/package/PackageManagerApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
static_assert(tye::project::abi::ProjectSettingsApi::TyeCapabilityVersion==2);
#include <ProjectManager/include/Interface/tye/project/ProjectSourcePlanApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetIndexApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorFileApi.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <type_traits>

using Api = tye::package::abi::PackageManagerApi;
static_assert(tye::CapabilityInterface<Api>);
static_assert(tye::CapabilityInterface<tye::package::abi::PackageLifecycleApi>);
static_assert(tye::project::abi::ProjectProfileEditApi::TyeCapabilityVersion==8);
static_assert(std::is_standard_layout_v<Api> && std::is_trivially_copyable_v<Api>);
static_assert(sizeof(Api) == 16 + 2 * sizeof(void*));
static_assert(std::is_standard_layout_v<tye::package::abi::PackageInfoView>);
static_assert(std::is_standard_layout_v<tye::package::abi::PackageSink>);
static_assert(Api::TyeCapabilityVersion == 3);
static_assert(tye::CapabilityInterface<tye::project::abi::ProjectSourcePlanApi>);
static_assert(tye::CapabilityInterface<tye::project::abi::ProjectAssetApi>);
static_assert(tye::project::abi::ProjectAssetApi::TyeCapabilityVersion==4);
static_assert(tye::CapabilityInterface<tye::project::abi::ProjectAssetIndexApi>);
static_assert(tye::project::abi::ProjectAssetIndexApi::TyeCapabilityVersion==1);
static_assert(tye::project::abi::ProjectAuthorFileApi::TyeCapabilityVersion==3);
static_assert(std::is_standard_layout_v<tye::project::abi::AuthorFileChange> && std::is_trivially_copyable_v<tye::project::abi::AuthorFileChange>);
static_assert(std::is_standard_layout_v<tye::project::abi::ProjectSourcePlanApi>);
static_assert(std::is_same_v<Api, tye::project::abi::ProjectPluginInstallApi>);

int main() {
    Api api;
    return api.StructSize == sizeof(Api) && !api.Context &&
        !api.InstallLocal && !api.ListInstalled ? 0 : 1;
}

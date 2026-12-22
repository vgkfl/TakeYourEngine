#pragma once

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <cstddef>
#include <cstdint>

namespace tye::package::abi {

struct StringView final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

struct PackageInfoView final {
    std::uint32_t StructSize = sizeof(PackageInfoView);
    std::uint32_t Reserved = 0;
    StringView Id;
    StringView Version;
    // Relative to Source/Assets/Packages; borrowed during AddPlugin.
    StringView Manifest;
};

struct PackageSink final {
    std::uint32_t StructSize = sizeof(PackageSink);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*AddPlugin)(void*, const PackageInfoView*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
};

// Package management is a separate service of the ProjectManager module.
// Installation does not enable a package; profile selection and runtime
// adoption remain separate. Version 3 fixes the canonical package layout.
struct PackageManagerApi final {
    static constexpr TypeId TyeCapabilityId = MakeTypeId("tye.project.plugin_install");
    static constexpr std::uint32_t TyeCapabilityVersion = 3;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.plugin_install.v3;canonical-assets-packages;catalog-v2");

    std::uint32_t StructSize = sizeof(PackageManagerApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*InstallLocal)(void*, StringView projectRoot,
        StringView packageRoot, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*ListInstalled)(void*, StringView projectRoot,
        PackageSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
};

// Separate lifecycle capability, using the same canonical package layout.
// ExpectedVersion prevents stale author actions. Selected profiles and active
// sessions must release the package before mutation; old directories recover
// under .tye/Backups/Packages during publication.
struct PackageLifecycleApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.project.package_lifecycle");
    static constexpr std::uint32_t TyeCapabilityVersion=2;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.package.lifecycle.v2;canonical-assets-packages;exact-version;inactive-only;recoverable-directory");
    std::uint32_t StructSize=sizeof(PackageLifecycleApi),Reserved=0;
    void* Context=nullptr;
    std::uint32_t (*UpdateLocal)(void*,StringView projectRoot,StringView packageRoot,
        StringView expectedVersion,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*Uninstall)(void*,StringView projectRoot,StringView id,
        StringView expectedVersion,::tye::abi::ModuleError*) noexcept=nullptr;
};

} // namespace tye::package::abi

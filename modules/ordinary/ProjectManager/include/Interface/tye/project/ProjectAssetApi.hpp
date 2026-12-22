#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>

namespace tye::project::abi {
struct ProjectAssetId final {
    static constexpr const char* TyeStableTypeName="tye.project.asset_identity";
    std::uint64_t High=0,Low=0;
    constexpr bool IsValid()const noexcept{return High || Low;}
    friend bool operator==(const ProjectAssetId&,const ProjectAssetId&)=default;
};
struct ProjectAssetLocation final {
    ProjectAssetId Asset;
    char ProjectPath[4096]{};
    char ResourcePath[4096]{};
};
struct ProjectWorldFileRoute final {char Key[128]{};char Path[4096]{};};
struct ProjectAssetPath final {char ProjectPath[4096]{};char ResourcePath[4096]{};};
struct ProjectAssetApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.project.assets");
    static constexpr std::uint32_t TyeCapabilityVersion=4;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.project.assets.v4;metadata-identity;bounded-batch-resolution;copied-logical-paths;world-file-route;indexed-root-candidate-path;existing-import-source-identity-registration;atomic-create-only-metadata;retained-opaque-import-settings-object");
    std::uint32_t StructSize=sizeof(ProjectAssetApi),Reserved=0;
    void* Context=nullptr;
    // Generate proposes an identity. It becomes persistent only when its
    // metadata is saved. Resolve rejects duplicate identities in the catalog.
    std::uint32_t (*Generate)(void*,ProjectSessionHandle,ProjectAssetId*,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*Resolve)(void*,ProjectSessionHandle,const ProjectAssetId*,std::uint32_t,
        ProjectAssetLocation*,std::uint32_t,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*WorldFile)(void*,ProjectSessionHandle,ProjectPlanCandidateHandle,StringView,ProjectWorldFileRoute*,::tye::abi::ModuleError*) noexcept=nullptr;
    // Validate an existing or proposed project-relative asset path against the
    // committed asset root and the metadata resolver's visible path rules.
    // Does not create directories, files, metadata or an asset identity.
    std::uint32_t (*LocatePath)(void*,ProjectSessionHandle,StringView,ProjectAssetPath*,::tye::abi::ModuleError*) noexcept=nullptr;
    // Explicit registration of an existing PNG/FBX/WAV source. Source bytes
    // remain owned by their importer. Creates only missing .tyemeta using the
    // original author transaction, never replaces malformed/existing metadata.
    // Existing unique identity is returned unchanged. Rejections retain output.
    std::uint32_t (*EnsureIdentity)(void*,ProjectSessionHandle,StringView,ProjectAssetLocation*,::tye::abi::ModuleError*) noexcept=nullptr;
};
} // namespace tye::project::abi

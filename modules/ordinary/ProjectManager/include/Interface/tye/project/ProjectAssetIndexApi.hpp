#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>

namespace tye::project::abi {
inline constexpr std::uint32_t MaxAssetIndexPage=32;
struct ProjectAssetIndexPage final {
    std::uint32_t StructSize=sizeof(ProjectAssetIndexPage),First=0,Count=0,Total=0;
    // Fingerprint of the ordered identity→logical-path projection. Source
    // content revisions remain owned by the original resource pipeline.
    std::uint64_t Revision=0;
};
struct ProjectAssetIndexApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.project.asset_index");
    static constexpr std::uint32_t TyeCapabilityVersion=1;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.project.asset_index.v1;original-author-file-owner;metadata-identity;ordered-copied-location-pages;expected-projection-revision;no-source-content-version");
    std::uint32_t StructSize=sizeof(ProjectAssetIndexApi),Reserved=0;
    void* Context=nullptr;
    // ExpectedRevision=0 starts a new observation. Later pages reject a
    // different projection; refused calls preserve both rows and page.
    std::uint32_t (*Read)(void*,ProjectSessionHandle,std::uint64_t expectedRevision,
        std::uint32_t first,ProjectAssetLocation*,std::uint32_t capacity,
        ProjectAssetIndexPage*,::tye::abi::ModuleError*)noexcept=nullptr;
};
}

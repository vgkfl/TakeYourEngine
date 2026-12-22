#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>

namespace tye::project::abi {
inline constexpr std::uint64_t MaxAuthorFileBytes=16ull*1024*1024;
struct AuthorFileObservation final {std::uint64_t Value=0,Session=0;};
struct AuthorFileDraft final {std::uint64_t Value=0,Session=0;};
struct AuthorFileInfo final {
    std::uint32_t StructSize=sizeof(AuthorFileInfo);
    std::uint32_t Exists=0;
    std::uint64_t Bytes=0;
};
struct AuthorFileObservationInfo final {
    std::uint32_t StructSize=sizeof(AuthorFileObservationInfo),Exists=0;
    std::uint64_t Bytes=0;
    char ProjectPath[4097]{};
};
struct AuthorFileSink final {
    std::uint32_t StructSize=sizeof(AuthorFileSink);
    std::uint32_t Reserved=0;
    void* Context=nullptr;
    // Bytes are borrowed only for Capture; an empty non-existing file is a
    // valid creation observation. The caller copies/decodes domain data.
    std::uint32_t (*Capture)(void*,const AuthorFileInfo*,const std::uint8_t*,std::uint64_t,::tye::abi::ModuleError*) noexcept=nullptr;
};
enum class AuthorFileWriteStatus:std::uint32_t {Committed,Conflict,RetryableFailure};
struct AuthorFileCommit final {
    std::uint32_t StructSize=sizeof(AuthorFileCommit);
    AuthorFileWriteStatus Status=AuthorFileWriteStatus::RetryableFailure;
    std::uint32_t DraftLive=0;
    std::uint32_t Reserved=0;
};
enum class AuthorFileChangeKind:std::uint32_t {Write,Remove};
struct AuthorFileChange final {
    AuthorFileObservation Expected;
    AuthorFileChangeKind Kind=AuthorFileChangeKind::Write;
    std::uint32_t Reserved=0;
    const std::uint8_t* Bytes=nullptr;
    std::uint64_t Count=0;
};
struct ProjectAuthorFileApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.project.author_file");
    static constexpr std::uint32_t TyeCapabilityVersion=3;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.project.author_file.v3;session-scoped-observation;bounded-bytes;prepare-commit-cancel;conflict-keeps-source;bounded-asset-pair-batch;durable-recovery;referenced-removal-refused;unchanged-identity-pair-relocation;copied-observation-path");
    std::uint32_t StructSize=sizeof(ProjectAuthorFileApi),Reserved=0;
    void* Context=nullptr;
    std::uint32_t (*Read)(void*,ProjectSessionHandle,StringView,AuthorFileSink*,AuthorFileObservation*,::tye::abi::ModuleError*) noexcept=nullptr;
    // Domain owners validate their candidate before Prepare. This API owns
    // only filesystem publication; it does not publish runtime content.
    std::uint32_t (*Prepare)(void*,ProjectSessionHandle,AuthorFileObservation,const std::uint8_t*,std::uint64_t,AuthorFileDraft*,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*Commit)(void*,ProjectSessionHandle,AuthorFileDraft,AuthorFileCommit*,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*Cancel)(void*,ProjectSessionHandle,AuthorFileDraft,::tye::abi::ModuleError*) noexcept=nullptr;
    std::uint32_t (*Release)(void*,ProjectSessionHandle,AuthorFileObservation,::tye::abi::ModuleError*) noexcept=nullptr;
    // At most four original observations. Removal requires a complete content
    // source + metadata pair, and refuses references in other author files.
    // Optional World writes participate in the same recoverable file batch.
    // Failure retains original files or a durable rollback responsibility;
    // later file operations recover it before admitting new author IO.
    // An unchanged Scene/Prefab/Material/Shader pair may relocate to an unused
    // path of the same source type. Its identity and references survive. World
    // route changes and destructive Render asset deletion are not supported.
    std::uint32_t (*ApplyBatch)(void*,ProjectSessionHandle,const AuthorFileChange*,std::uint32_t,AuthorFileCommit*,::tye::abi::ModuleError*) noexcept=nullptr;
    // Describes the retained original observation, without re-reading it or
    // claiming it is still current on disk. Rejections retain caller output.
    std::uint32_t (*Describe)(void*,ProjectSessionHandle,AuthorFileObservation,AuthorFileObservationInfo*,::tye::abi::ModuleError*) noexcept=nullptr;
};
} // namespace tye::project::abi

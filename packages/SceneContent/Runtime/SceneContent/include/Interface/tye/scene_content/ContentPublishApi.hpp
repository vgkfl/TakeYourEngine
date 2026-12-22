#pragma once
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorFileApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>

namespace tye::scene_content {
struct ContentPublishTicket final {
    std::uint64_t Value=0,Provider=0;
    bool IsValid()const noexcept{return Value && Provider;}
};
enum class ContentPublishPhase:std::uint32_t {
    Queued,Preparing,SourceSaved,InstancesPending,Completed,Failed,Cancelled
};
struct ContentPublishRequest final {
    std::uint32_t StructSize=sizeof(ContentPublishRequest),Reserved=0;
    ModuleGenerationOwner Producer;
    WorldHandle OriginWorld;
    std::uint64_t ExpectedRevision=0;
    ContentSourceCandidate Candidate;
};
struct ContentPublishResult final {
    std::uint32_t StructSize=sizeof(ContentPublishResult);
    ContentPublishPhase Phase=ContentPublishPhase::Queued;
    std::uint32_t SourceSaved=0,Worlds=0,AdoptedWorlds=0,Reserved=0;
    abi::ModuleError Error{};
    std::uint32_t AffectedInstances=0,Reserved1=0;
};
struct ContentPublishImpact final {
    WorldHandle World;
    std::uint64_t Instance=0;
    std::uint32_t Ordinal=0,Reserved=0;
    char WorldName[257]{},SourceName[257]{};
};
struct ContentPublishImpactPage final {
    std::uint32_t StructSize=sizeof(ContentPublishImpactPage),First=0,Count=0,Total=0;
};
struct AssetRelocateRequest final {
    std::uint32_t StructSize=sizeof(AssetRelocateRequest),Reserved=0;
    ModuleGenerationOwner Producer;
    project::abi::ProjectAssetId Asset;
    // Original source, original metadata, destination source, destination
    // metadata. Caller retains these observations until the terminal receipt.
    project::abi::AuthorFileObservation Inputs[4]{};
    char Source[4097]{},Destination[4097]{};
    const std::uint8_t* Bytes=nullptr;
    std::uint64_t Count=0;
    const std::uint8_t* Metadata=nullptr;
    std::uint64_t MetadataCount=0;
};
struct AssetDependencyPublishRequest final {
    std::uint32_t StructSize=sizeof(AssetDependencyPublishRequest),Reserved=0;
    ModuleGenerationOwner Producer;
    project::abi::ProjectAssetId Asset;
    TypeId ResourceType=0;
    // The caller keeps its original observation until the terminal receipt.
    project::abi::AuthorFileObservation Observation;
    const char* Expected=nullptr;
    std::uint64_t ExpectedBytes=0;
    const char* Candidate=nullptr;
    std::uint64_t CandidateBytes=0;
};
struct ContentInstancePublishRequest final {
    std::uint32_t StructSize=sizeof(ContentInstancePublishRequest),Reserved=0;
    ModuleGenerationOwner Producer;
    WorldHandle World;
    ContentInstanceIntent Intent;
    project::abi::ProjectAssetId Asset;
    project::abi::AuthorFileObservation WorldObservation;
    const char* WorldText=nullptr;
    std::uint64_t WorldBytes=0;
};
// A copied Host context for project author commands. Submission owns a bounded
// copy; the original Host safe point prepares all World owners before the PM
// file transaction publishes. A saved source only moves forward to adoption.
struct ContentPublishApi final {
    static constexpr const char* TyeStableTypeName="tye.project.content_publish.context";
    static constexpr std::uint32_t Version=7;
    static constexpr std::uint64_t ContractHash=MakeTypeId("tye.project.content_publish.v7;copied-bounded-source;expected-input;focused-override-directives;paged-impact-report;original-world-gates;source-saved-adoption-receipt;original-project-catalog-validation;static-unchanged-asset-pair-relocation;loaded-world-refusal;static-portable-asset-dependency-publication;complete-original-owner-preparation;world-instance-load-with-exact-original-file-observation;saved-owner-binding-refresh");
    std::uint32_t StructSize=sizeof(ContentPublishApi),InterfaceVersion=Version;
    std::uint64_t InterfaceHash=ContractHash;
    void* Context=nullptr;
    std::uint32_t (*Submit)(void*,const ContentPublishRequest*,ContentPublishTicket*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*Poll)(void*,ContentPublishTicket,ContentPublishResult*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*Cancel)(void*,ContentPublishTicket,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*Release)(void*,ContentPublishTicket,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*ReadImpacts)(void*,ContentPublishTicket,std::uint32_t,ContentPublishImpact*,std::uint32_t,ContentPublishImpactPage*,abi::ModuleError*)noexcept=nullptr;
    // Same copied queue and cancellation/receipt owner. Host revalidates the
    // original PM observations and refuses while any World is loaded; live
    // resource-path rebinding is a separate author operation.
    std::uint32_t (*Relocate)(void*,const AssetRelocateRequest*,ContentPublishTicket*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*PublishAsset)(void*,const AssetDependencyPublishRequest*,ContentPublishTicket*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*PublishInstance)(void*,const ContentInstancePublishRequest*,ContentPublishTicket*,abi::ModuleError*)noexcept=nullptr;
    // The original World command already saved/adopted a local edit and
    // republished native definitions. Keep its binding adoption on this queue.
    std::uint32_t (*RefreshSource)(void*,ModuleGenerationOwner,WorldHandle,ContentPublishTicket*,abi::ModuleError*)noexcept=nullptr;
};
inline bool ContentPublishTerminal(ContentPublishPhase phase)noexcept{
    return phase==ContentPublishPhase::Completed || phase==ContentPublishPhase::Failed || phase==ContentPublishPhase::Cancelled;
}
} // namespace tye::scene_content

#pragma once
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentResourcePrepareApi.hpp>

namespace tye::ecs {struct EcsControlApi;}
namespace tye::transform {struct TransformControlApi;}
namespace tye::ecs_script {struct EcsScriptControlApi;}

namespace tye::scene_content {
struct EntityAssociation final {
    std::uint64_t Instance=0,SourceRevision=0;
    std::uint64_t EntityHigh=0,EntityLow=0,AssetHigh=0,AssetLow=0;
    std::uint32_t Linked=0,Exempt=0,Overridden=0,IsPrefab=0; // Includes nested Prefab members.
    std::uint64_t Controller=0;
    ModuleGenerationOwner ControllerOwner;
};
enum class AssociationAction:std::uint32_t {EditLocal,ExemptAndEdit,ApplyToSource,Dissolve,SaveAs,ResetLocal,ApplyCurrentComponent,AddDefaultComponent,RemoveComponent,SetComponentEnabled};
struct ContentEditIntent final {
    TyeEcsEntityV1 Entity;
    std::uint64_t ExpectedSourceRevision=0,Type=0,Field=0;
    AssociationAction Action=AssociationAction::EditLocal;
    std::uint32_t ValueBytes=0;
    char Value[257]{};
    char NewAssetPath[4097]{};
    std::uint32_t NumericCount=0,Reserved=0;
    std::uint64_t NumericFields[4]{};
    float NumericValues[4]{};
    std::uint64_t Controller=0;
    ModuleGenerationOwner ControllerOwner;
};
enum class ContentInstanceAction:std::uint32_t {
    LoadScene,UnloadScene,Undo,Redo,ClearHistory,CreateWorldMember,RenameWorldMember,
    ReparentWorldMember,DeleteWorldMember,DuplicateWorldMember,SaveWorldScene
};
enum class ContentInstanceOperationState:std::uint32_t {Idle,Queued,Completed,Rejected};
struct ContentInstanceIntent final {
    std::uint32_t StructSize=sizeof(ContentInstanceIntent),Reserved=0;
    std::uint64_t Controller=0,Instance=0,ExpectedSourceRevision=0;
    ModuleGenerationOwner ControllerOwner;
    ContentInstanceAction Action=ContentInstanceAction::LoadScene;
    char SourcePath[4097]{}; // Initial project-relative locator; the saved route uses AssetId.
    std::uint64_t ExpectedHistoryRevision=0;
    TyeEcsEntityV1 Parent{};
    std::uint32_t ComponentCount=0,Reserved1=0;
    std::uint64_t ComponentTypes[8]{}; // Defaults come from the original author adapters.
    char MemberName[257]{};
    TyeEcsEntityV1 Entity{}; // Exact current member; author IDs are resolved by the original owner.
};
struct ContentInstanceReceipt final {
    std::uint64_t Request=0,Instance=0;
    std::uint64_t Controller=0;
    ModuleGenerationOwner Owner;
    ContentInstanceOperationState State=ContentInstanceOperationState::Idle;
    std::uint32_t Reserved=0;
    abi::ModuleError Error{};
    TyeEcsEntityV1 CreatedEntity{}; // Current generation only; undo never revives it.
};
struct ContentInstanceRow final {
    std::uint64_t Instance=0,SourceRevision=0,AssetHigh=0,AssetLow=0;
    std::uint32_t WorldOwned=0,Members=0,Overrides=0,IsPrefab=0; // Top-level source kind. World-owned rows stay ungrouped.
    char Name[256]{};
};
struct ContentInstanceSnapshot final {
    std::uint32_t StructSize=sizeof(ContentInstanceSnapshot),First=0,Count=0,Total=0;
    std::uint64_t Controller=0;
    ModuleGenerationOwner Owner;
    std::uint32_t CanAuthor=0,WorldDirty=0;
    ContentInstanceReceipt Last;
    std::uint64_t HistoryRevision=0;
    std::uint32_t UndoCount=0,RedoCount=0;
    abi::ModuleError SourceError{}; // Author source error; an unsaved World-file retry takes precedence.
    std::uint32_t SourceImpactCount=0,Reserved1=0;
    std::uint32_t AuthorPending=0,Reserved2=0;
};
struct ContentInstanceAuthorApi final {
    std::uint32_t (*Read)(const void*,std::uint32_t,ContentInstanceRow*,std::uint32_t,ContentInstanceSnapshot*)noexcept=nullptr;
    std::uint32_t (*Request)(void*,const ContentInstanceIntent*,ContentInstanceReceipt*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*Acknowledge)(void*,const ContentInstanceReceipt*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*ReadOwnership)(const void*,const TyeEcsEntityV1*,EntityAssociation*,std::uint32_t)noexcept=nullptr;
};
struct ContentSourceUsage final {
    std::uint32_t StructSize=sizeof(ContentSourceUsage),Instances=0,Seeded=0,MixedRevisions=0;
    std::uint64_t Revision=0;
};
struct ContentSourceLocalChange final {
    std::uint32_t StructSize=sizeof(ContentSourceLocalChange),Reserved=0;
    WorldHandle World;
    std::uint64_t Controller=0,Instance=0,ExpectedRevision=0,EntityHigh=0,EntityLow=0;
    TyeEcsEntityV1 ExpectedEntity{};
    const char* Record=nullptr;
    std::uint64_t Bytes=0;
    enum class Operation:std::uint32_t {SetOverride,ResetOverride};
    Operation Action=Operation::SetOverride;
    std::uint32_t Reserved1=0;
    std::uint64_t ComponentType=0;
};
struct ContentSourceCandidate final {
    std::uint32_t StructSize=sizeof(ContentSourceCandidate),Reserved=0;
    std::uint64_t AssetHigh=0,AssetLow=0;
    const char* Text=nullptr;
    std::uint64_t Bytes=0;
    const ContentSourceLocalChange* Local=nullptr;
    // Zero selects the content document. A domain dependency publication uses
    // its stable resource type and portable bytes in Text/Bytes instead.
    TypeId ResourceType=0;
    const ContentInstanceIntent* Instance=nullptr;
    const char* WorldText=nullptr;
    std::uint64_t WorldBytes=0;
};
struct ContentSourceOwners final {
    std::uint32_t StructSize=sizeof(ContentSourceOwners),Reserved=0;
    WorldHandle World;
    std::uint64_t Provider=0;
    abi::QuiesceTransactionHandle Gate;
    const ecs::EcsControlApi* Ecs=nullptr;
    void* EcsInstance=nullptr;
    const transform::TransformControlApi* Transform=nullptr;
    void* TransformInstance=nullptr;
    const ecs_script::EcsScriptControlApi* Scripts=nullptr;
    void* ScriptsInstance=nullptr;
    const ContentResourcePrepareApi* Resources=nullptr;
    ContentDomainOwner Render;
};
struct ContentSourceToken final {std::uint64_t Value=0,Instance=0;};
struct ContentSourceImpact final {std::uint64_t Instance=0;std::uint32_t Ordinal=0,Reserved=0;};
// Host author transactions only. Every original provider remains protected by
// its exact prepared WorldManager gate and actual user drain. Prepare through
// Finish/Abort is lexical; native interfaces never escape that access scope.
struct ContentSourceAuthorApi final {
    std::uint32_t (*Usage)(const void*,std::uint64_t,std::uint64_t,ContentSourceUsage*)noexcept=nullptr;
    std::uint32_t (*Prepare)(void*,const ContentSourceOwners*,const ContentSourceCandidate*,ContentSourceToken*,abi::ModuleError*)noexcept=nullptr;
    std::uint32_t (*Ready)(const void*,ContentSourceToken)noexcept=nullptr;
    std::uint32_t (*Adopt)(void*,ContentSourceToken)noexcept=nullptr;
    std::uint32_t (*Abort)(void*,ContentSourceToken)noexcept=nullptr;
    std::uint32_t (*Finish)(void*,ContentSourceToken)noexcept=nullptr;
    std::uint32_t (*Impacts)(const void*,ContentSourceImpact*,std::uint32_t,std::uint32_t*)noexcept=nullptr;
    std::uint32_t (*Publication)(const void*,ContentSourceToken,void*,std::uint32_t(*)(void*,const char*,std::uint64_t)noexcept,abi::ModuleError*)noexcept=nullptr;
};
struct SceneContentControlApi final {
    static constexpr TypeId TyeControlType=MakeTypeId("tye.scene_content.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion=14;
    static constexpr std::uint64_t TyeContractHash=MakeTypeId("tye.scene_content.world.control.v14;controller-owner-and-revision-checked-intents;apply-effective-component;focused-source-override-directives;component-reset;copied-instance-lifecycle;bounded-author-history;world-author-dirty;copied-source-errors;acknowledged-receipt;batch-membership;source-impact-list;quiesced-source-authoring;world-member-defaults;copied-created-entity;world-component-membership;copied-author-pending;world-member-name-parent-subtree;exact-member-generation;scoped-domain-component-membership;author-script-enable;duplicate-world-subtree-with-internal-reference-remap;source-resource-and-render-owner-preparation;typed-portable-domain-dependency-candidate;instance-load-prepare-with-copied-world-publication;nested-source-closure-usage-with-raw-revisions;single-native-candidate-for-affected-roots;retained-original-source-input-service;origin-directed-source-component-and-history;root-revision-focused-local-directive");
    std::uint32_t (*Inspect)(const void*,TyeEcsEntityV1,std::uint64_t,EntityAssociation*)noexcept=nullptr;
    std::uint32_t (*Edit)(void*,const ContentEditIntent*)noexcept=nullptr;
    const ContentSourceAuthorApi* Source=nullptr;
    const ContentInstanceAuthorApi* Instances=nullptr;
};
} // namespace tye::scene_content

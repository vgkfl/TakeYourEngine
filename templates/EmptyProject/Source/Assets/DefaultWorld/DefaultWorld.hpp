#pragma once
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
namespace workspace {
inline constexpr auto SeedPort = tye::MakeTypeId("tye.project.default_world.seed");
inline constexpr auto InitializePort = tye::MakeTypeId("tye.project.default_world.initialize");
inline constexpr auto PublishPort = tye::MakeTypeId("tye.project.default_world.publish");
inline constexpr auto ViewsPort = tye::MakeTypeId("tye.project.default_world.views");
struct SceneState;
std::shared_ptr<SceneState> CreateSceneState(const std::shared_ptr<tye::WorldCommandSystemHost>&);
void InitializeContentAuthor(SceneState&,const tye::abi::ObjectHostContext&);
std::uint32_t BeginContentAuthorGate(SceneState&,const tye::abi::ObjectQuiesceContext&)noexcept;
std::uint32_t EndContentAuthorGate(SceneState&,tye::abi::QuiesceTransactionHandle)noexcept;
std::uint32_t CaptureContentState(const SceneState&,tye::abi::ObjectStateWriter&,tye::abi::ModuleError*)noexcept;
std::uint32_t RestoreContentState(SceneState&,const tye::abi::ObjectStateReader&,tye::abi::ModuleError*)noexcept;
std::uint32_t ReadContentSourceUsage(const SceneState&,std::uint64_t,std::uint64_t,tye::scene_content::ContentSourceUsage*)noexcept;
std::uint32_t PrepareContentSource(SceneState&,const tye::scene_content::ContentSourceOwners*,const tye::scene_content::ContentSourceCandidate*,tye::scene_content::ContentSourceToken*,tye::abi::ModuleError*)noexcept;
std::uint32_t ContentSourceReady(const SceneState&,tye::scene_content::ContentSourceToken)noexcept;
std::uint32_t AdoptContentSource(SceneState&,tye::scene_content::ContentSourceToken)noexcept;
std::uint32_t AbortContentSource(SceneState&,tye::scene_content::ContentSourceToken)noexcept;
std::uint32_t FinishContentSource(SceneState&,tye::scene_content::ContentSourceToken)noexcept;
std::uint32_t ReadContentSourceImpacts(const SceneState&,tye::scene_content::ContentSourceImpact*,std::uint32_t,std::uint32_t*)noexcept;
std::uint32_t ReadContentPublication(const SceneState&,tye::scene_content::ContentSourceToken,void*,std::uint32_t(*)(void*,const char*,std::uint64_t)noexcept,tye::abi::ModuleError*)noexcept;
std::uint32_t InspectContent(const SceneState&,TyeEcsEntityV1,std::uint64_t,tye::scene_content::EntityAssociation*)noexcept;
std::uint32_t EditContent(SceneState&,const tye::scene_content::ContentEditIntent*)noexcept;
std::uint32_t ReadContentInstances(const SceneState&,std::uint32_t,tye::scene_content::ContentInstanceRow*,std::uint32_t,tye::scene_content::ContentInstanceSnapshot*)noexcept;
std::uint32_t QueueContentInstance(SceneState&,const tye::scene_content::ContentInstanceIntent*,tye::scene_content::ContentInstanceReceipt*,tye::abi::ModuleError*)noexcept;
std::uint32_t AcknowledgeContentInstance(SceneState&,const tye::scene_content::ContentInstanceReceipt*,tye::abi::ModuleError*)noexcept;
std::uint32_t ReadContentOwnership(const SceneState&,const TyeEcsEntityV1*,tye::scene_content::EntityAssociation*,std::uint32_t)noexcept;
void RegisterDefaultWorld(tye::WorldCommandSystemHost&,std::shared_ptr<SceneState>);
void RegisterDefaultViews(tye::WorldCommandSystemHost&);
}

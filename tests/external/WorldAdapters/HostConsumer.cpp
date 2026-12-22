#include <ProjectComponentTraits.generated.hpp>
#include <WorldAdapters/include/Support/tye/world_adapters/Systems.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include "HostProbe.hpp"

namespace {
using namespace tye;using namespace world_adapters;
struct State {TyeEcsEntityV1 Entity{};audio::ClipHandle Clip{};bool Ready=false;std::uint32_t Runs=0;float Height=10;};
struct Setup {
    std::shared_ptr<State> S;ControlBinding<ecs::EcsControlApi> Ecs;ControlBinding<audio::AudioControlApi> Audio;transform::TransformDataBinding Trs;
    explicit Setup(std::shared_ptr<State> s):S(std::move(s)){}
    Result<void> Bind(CommandBindContext& c){
        auto& w=c.Get<WorldContext>();auto e=c.Write(w.Get<ecs::EcsControlApi>());if(!e)return Result<void>::Failure(e.GetError());Ecs=std::move(e).Value();
        auto a=c.Write(w.Get<audio::AudioControlApi>());if(!a)return Result<void>::Failure(a.GetError());Audio=std::move(a).Value();return Trs.Bind(c,true);
    }
    CommandResult Run(CommandRunContext& c){
        if(S->Ready)return CommandResult::Success();
        auto e=c.Write(Ecs);auto a=c.Write(Audio);auto t=Trs.Borrow(c);
        if(!e || !a || !t)return CommandResult::Fatal("test.setup","Setup leases");
        auto& api=e.Value().Api();void* world=api.GetWorld(e.Value().Instance());
        if(!S->Entity.Generation){Require(api.Write.QueueCreate(world,{},&S->Entity),TYE_ECS_OK_V1,"Create entity");return CommandResult::Success();}
        if(!api.Read.Alive(world,S->Entity))return CommandResult::Success();
        const TyeTransformTrsV3 pose{{0,10,0},{0,0,0,1},{1,1,1}};Require(t.Value().SetLocal(e.Value(),S->Entity,pose),TYE_TRANSFORM_OK_V3,"Initialize pose");
        const std::array samples{.1f,.1f,.1f,.1f};Require(a.Value().Api().CreateClip(a.Value().Instance(),samples.data(),samples.size(),&S->Clip),audio::Ok,"Create test clip");
        PhysicsBody body;AudioSource source;source.Clip=1;source.Loop=1;AudioListener listener;
        const auto put=[&]<class T>(const T& value){Require(api.Write.QueueSetComponent(world,ecs::EcsComponentTraits<T>::Type,S->Entity,&value,sizeof(T)),TYE_ECS_OK_V1,"Set adapter component");};
        put(body);put(source);put(listener);S->Ready=true;return CommandResult::Success();
    }
};
struct Inspect {
    std::shared_ptr<State> S;ControlBinding<ecs::EcsControlApi> Ecs;ControlBinding<physics::PhysicsControlApi> Physics;ControlBinding<audio::AudioControlApi> Audio;transform::TransformDataBinding Trs;
    explicit Inspect(std::shared_ptr<State> s):S(std::move(s)){}
    Result<void> Bind(CommandBindContext& c){
        auto& w=c.Get<WorldContext>();auto e=c.Read(w.Get<ecs::EcsControlApi>());if(!e)return Result<void>::Failure(e.GetError());Ecs=std::move(e).Value();
        auto p=c.Write(w.Get<physics::PhysicsControlApi>());if(!p)return Result<void>::Failure(p.GetError());Physics=std::move(p).Value();
        auto a=c.Write(w.Get<audio::AudioControlApi>());if(!a)return Result<void>::Failure(a.GetError());Audio=std::move(a).Value();return Trs.Bind(c);
    }
    CommandResult Run(CommandRunContext& c){
        if(!S->Ready)return CommandResult::Success();
        auto e=c.Read(Ecs);auto p=c.Write(Physics);auto a=c.Write(Audio);auto t=Trs.Borrow(c);if(!e||!p||!a||!t)return CommandResult::Fatal("test.inspect","Inspect leases");
        TyeTransformTrsV3 pose{};Require(t.Value().GetLocal(e.Value(),S->Entity,pose),TYE_TRANSFORM_OK_V3,"Read physics writeback");
        physics::SnapshotInfo physics{};audio::AudioStats audio{};
        Require(p.Value().Api().DescribeSnapshot(p.Value().Instance(),&physics),physics::Ok,"Describe bodies");Require(a.Value().Api().Describe(a.Value().Instance(),&audio),audio::Ok,"Describe voices");
        if(physics.Count!=1 || audio.Voices!=1 || audio.Clips!=1)return CommandResult::Fatal("test.adapter_counts","Unexpected body/voice ownership");
        ++S->Runs;S->Height=pose.Position.Y;return CommandResult::Success();
    }
};
class Control {
    std::shared_ptr<State> S=std::make_shared<State>();WorldCommandSystemHost Host;
public:
    explicit Control(const abi::ObjectHostContext& c):Host("World adapter test",{c.Owner,c.CodeGeneration}) {
        auto update=Host.BeginUpdate();auto setup=update.Bind<Setup>(CommandSpec{.Name="Adapter.Setup"},S);
        auto physics=update.Bind<PhysicsSystem<>>(CommandSpec{.Name="Adapter.Physics"},16667u,1.f);
        std::function<Result<audio::ClipHandle>(std::uint64_t)> resolve=[s=S](std::uint64_t id){return id==1 && s->Clip.Serial?Result<audio::ClipHandle>::Success(s->Clip):Result<audio::ClipHandle>::Failure("test.clip","Clip not prepared");};
        auto audio=update.Bind<AudioSystem<>>(CommandSpec{.Name="Adapter.Audio"},1.f,std::move(resolve));auto inspect=update.Bind<Inspect>(CommandSpec{.Name="Adapter.Inspect"},S);
        if(!setup || !physics || !audio || !inspect || !update.Export(MakeTypeId("test.adapter.setup"),setup.Value()) || !update.Export(PhysicsPort,physics.Value()) || !update.Export(AudioPort,audio.Value()) || !update.Export(MakeTypeId("test.adapter.inspect"),inspect.Value()) || !update.Commit())throw std::runtime_error("Register adapter commands");
    }
    ISystemHost& GetSystemHost()noexcept{return Host;}
    std::uint32_t BindControl(const abi::ControlBindContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
    void Read(std::uint32_t& runs,float& height)const{runs=S->Runs;height=S->Height;}
};
const WorldAdapterProbe Api{[](void* c,std::uint32_t* r,float* y)noexcept{if(!c||!r||!y)return 0u;static_cast<Control*>(c)->Read(*r,*y);return 1u;}};
const std::array Controls{abi::MakeHostInjectedTypedControlDescriptor<Control>(WorldAdapterProbe::TyeControlType,{"Adapter probe",13},abi::ObjectScope::World,abi::ControlAccessRead,1,sizeof(Api),WorldAdapterProbe::TyeContractHash,&Api)};
const std::array Dependencies{abi::ModuleDependencyDescriptor{{"tye.ecs",7},{"2.0.0",5},{"3.0.0",5}},abi::ModuleDependencyDescriptor{{"tye.transform",13},{"4.0.0",5},{"5.0.0",5}},abi::ModuleDependencyDescriptor{{"tye.physics",11},{"0.2.0",5},{"1.0.0",5}},abi::ModuleDependencyDescriptor{{"tye.audio",9},{"0.2.0",5},{"1.0.0",5}}};
constexpr std::array<abi::StringView,0> Services{};constexpr std::array<abi::DataTypeDescriptor,0> Data{};constexpr std::array<abi::LauncherDescriptor,0> Launchers{};constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
const auto Descriptor=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,{"test.world_adapters",19},{"World adapter test",18},{"1.0.0",5},Dependencies,Services,Data,Controls,Launchers,Loaders,Capabilities);
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

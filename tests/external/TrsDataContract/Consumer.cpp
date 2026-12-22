#include "ConsumerApi.hpp"
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <array>
#include <optional>

namespace {
using namespace tye;
struct State {TrsConsumerStats Stats;TyeEcsEntityV1 Entity{},Transient{};bool ProbeEscapes=true;std::optional<transform::TransformDataLease> Escaped;};
struct Command {
    std::shared_ptr<State> S;
    transform::TransformDataBinding Trs;
    ControlBinding<ecs::EcsControlApi> Ecs;
    explicit Command(std::shared_ptr<State> state):S(std::move(state)){}
    Result<void> Bind(CommandBindContext& context) {
        auto result=Trs.Bind(context,true);
        if(!result)return result;
        auto target=context.Write(context.Get<WorldContext>().Get<ecs::EcsControlApi>());
        if(!target)return Result<void>::Failure(target.GetError());
        Ecs=std::move(target).Value();++S->Stats.Binds;return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        ++S->Stats.Runs;
        auto trs=Trs.Borrow(context);auto ecs=context.Write(Ecs);
        const auto fail=[&](){++S->Stats.Failures;return CommandResult::Fatal("test.trs.failed","TRS fixture access failed.");};
        if(!trs || !ecs)return fail();
        auto borrowed=std::move(trs).Value();
        auto e=std::move(ecs).Value();void* world=e.Api().GetWorld(e.Instance());
        if(S->Escaped) {
            TyeTransformTrsV3 untouched{{99,98,97},{0,0,0,1},{1,1,1}};
            if(S->Escaped->GetLocal(e,S->Entity,untouched)!=TYE_TRANSFORM_STALE_V3 || untouched.Position.X!=99)return fail();
            ++S->Stats.StaleRejected;S->Escaped.reset();
        }
        if(!S->Entity.Generation) {
            if(e.Api().Write.QueueCreate(world,{},&S->Entity)!=TYE_ECS_OK_V1)return fail();
            return CommandResult::Success();
        }
        if(!e.Api().Read.Alive(world,S->Entity))return CommandResult::Success();
        // Grow and compact the real ECS storage while retaining the binding.
        if(S->Stats.Runs%4==0) {
            TyeEcsEntityV1 transient{};
            if(S->Transient.Generation && e.Api().Read.Alive(world,S->Transient) &&
                e.Api().Write.QueueDestroy(world,S->Transient)!=TYE_ECS_OK_V1)return fail();
            if(e.Api().Write.QueueCreate(world,{},&transient)!=TYE_ECS_OK_V1)return fail();
            S->Transient=transient;
        }
        TyeTransformTrsV3 input{{float(S->Stats.Runs),2,3},{0,0,0,1},{1,1,1}},output{};
        if(borrowed.SetLocal(e,S->Entity,input)!=TYE_TRANSFORM_OK_V3 ||
            borrowed.GetLocal(e,S->Entity,output)!=TYE_TRANSFORM_OK_V3 || output.Position.X!=input.Position.X)return fail();
        if(S->ProbeEscapes)S->Escaped.emplace(std::move(borrowed));
        return CommandResult::Success();
    }
};
class Control {
public:
    explicit Control(const abi::ObjectHostContext& context):_host("TRS Consumer",{context.Owner,context.CodeGeneration}) {
        auto update=_host.BeginUpdate();
        auto command=update.Bind<Command>(CommandSpec{.Name="TRS.BoundAccess"},_state);
        if(!command || !update.Export(TrsConsumerCommandPort,command.Value()) || !update.Commit())throw std::runtime_error("Cannot register TRS consumer.");
    }
    ISystemHost& GetSystemHost() noexcept {return _host;}
    std::uint32_t BindControl(const abi::ControlBindContext&,abi::ModuleError*) noexcept{return 1;}
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*) noexcept{return 1;}
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*) noexcept{_state->Escaped.reset();return 1;}
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*) noexcept{return 1;}
    TrsConsumerStats Stats() const noexcept{return _state->Stats;}
    void StopEscapeProbe() noexcept{_state->Escaped.reset();_state->ProbeEscapes=false;}
private:
    std::shared_ptr<State> _state=std::make_shared<State>();
    WorldCommandSystemHost _host;
};
const TrsConsumerApi Api{[](void* instance,TrsConsumerStats* output) noexcept {
    if(!instance || !output)return 0u;*output=static_cast<Control*>(instance)->Stats();return 1u;},
    [](void* instance) noexcept {if(instance)static_cast<Control*>(instance)->StopEscapeProbe();}};
const std::array Controls{abi::MakeHostInjectedTypedControlDescriptor<Control>(TrsConsumerApi::TyeControlType,
    {"TRS consumer",12},abi::ObjectScope::World,abi::ControlAccessRead,1,sizeof(Api),TrsConsumerApi::TyeContractHash,&Api)};
const std::array Dependencies{
    abi::ModuleDependencyDescriptor{{"tye.ecs",7},{"2.0.0",5},{"3.0.0",5}},
    abi::ModuleDependencyDescriptor{{"tye.transform",13},{"4.0.0",5},{"5.0.0",5}}};
constexpr std::array<abi::StringView,0> Services{};
constexpr std::array<abi::DataTypeDescriptor,0> Data{};
constexpr std::array<abi::LauncherDescriptor,0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
const auto Descriptor=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,
    {"test.trs.consumer",17},{"TRS consumer",12},{"1.0.0",5},Dependencies,Services,Data,Controls,Launchers,Loaders,Capabilities);
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

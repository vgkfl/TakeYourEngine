#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <array>
namespace {
using namespace tye;
struct PropagateCommand {
    ControlBinding<transform::TransformControlApi> Transform;ControlBinding<ecs::EcsControlApi> Ecs;
    Result<void> Bind(CommandBindContext& c) {
        auto& w=c.Get<WorldContext>();auto t=c.Write(w.Get<transform::TransformControlApi>());if(!t)return Result<void>::Failure(t.GetError());
        auto e=c.Read(w.Get<ecs::EcsControlApi>());if(!e)return Result<void>::Failure(e.GetError());
        Transform=std::move(t).Value();Ecs=std::move(e).Value();return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& c) {
        auto t=c.Write(Transform);auto e=c.Read(Ecs);if(!t || !e)return CommandResult::Fatal("transform.adapter_stale","Rebuild Transform propagation binding.");
        const auto& api=t.Value().Api();const auto& ecs=e.Value().Api();std::uint32_t changed=0;
        const auto code=transform_ecs::WorldApi(api.World).Propagate(api.GetWorld(t.Value().Instance()),&ecs.Read,ecs.GetWorld(e.Value().Instance()),&changed);
        return code==TYE_TRANSFORM_OK_V3?CommandResult::Success():CommandResult::Failure(Severity::RecoverableError,"transform.propagation_rejected","Transform rejected the current hierarchy.");
    }
};
struct Control {
    WorldCommandSystemHost Host;
    explicit Control(const abi::ObjectHostContext& c):Host("Transform.EcsPropagate",{c.Owner,c.CodeGeneration}) {
        auto u=Host.BeginUpdate();auto command=u.Bind<PropagateCommand>(CommandSpec{.Name="Transform.Propagate"});
        if(!command || !u.Export(transform::PropagateCommandPort,command.Value()) || !u.Commit())throw std::runtime_error("Register Transform propagation adapter");
    }
    ISystemHost& GetSystemHost()noexcept{return Host;}
    std::uint32_t BindControl(const abi::ControlBindContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
};
struct AdapterApi {static constexpr TypeId TyeControlType=MakeTypeId("tye.transform.ecs.control");static constexpr std::uint64_t TyeContractHash=0x374cef01ull;std::uint32_t Reserved=0;};
const AdapterApi Api{};
const std::array Controls{abi::MakeHostInjectedTypedControlDescriptor<Control>(AdapterApi::TyeControlType,{"ECS Transform adapter",21},abi::ObjectScope::World,abi::ControlAccessRead,1,sizeof(Api),AdapterApi::TyeContractHash,&Api)};
const std::array Dependencies{abi::ModuleDependencyDescriptor{{"tye.ecs",7},{"2.0.0",5},{"3.0.0",5}},abi::ModuleDependencyDescriptor{{"tye.transform",13},{"4.0.0",5},{"5.0.0",5}}};
constexpr std::array<abi::StringView,0> Services{};constexpr std::array<abi::DataTypeDescriptor,0> Data{};constexpr std::array<abi::LauncherDescriptor,0> Launchers{};constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
const auto Descriptor=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,{"tye.transform.ecs",17},{"ECS Transform adapter",21},{"1.0.0",5},Dependencies,Services,Data,Controls,Launchers,Loaders,Capabilities);
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

#include <InputWindow/include/Support/tye/input_window/WindowInput.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSnapshotApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <array>
namespace {
using namespace tye;
struct CaptureCommand {
    ControlBinding<window::WindowSnapshotApi> Window;ControlBinding<input::InputCaptureApi> Input;
    Result<void> Bind(CommandBindContext& c){auto& w=c.Get<WorldContext>();auto a=c.Read(w.Get<window::WindowSnapshotApi>());if(!a)return Result<void>::Failure(a.GetError());auto b=c.Write(w.Get<input::InputCaptureApi>());if(!b)return Result<void>::Failure(b.GetError());Window=std::move(a).Value();Input=std::move(b).Value();return Result<void>::Success();}
    CommandResult Run(CommandRunContext& c){
        auto window=c.Read(Window);auto input=c.Write(Input);if(!window||!input)return CommandResult::Fatal("input.adapter_stale","Rebuild Input window binding.");
        window::InputSnapshot snapshot{};input::SourceFrame source{};
        const bool available=window.Value().Api().ReadInput && window.Value().Api().ReadInput(window.Value().Instance(),&snapshot);
        if(available && !input_window::Convert(snapshot,source))return CommandResult::Fatal("input.source_invalid","Window input contains invalid source values.");
        if(!input.Value().Api().Capture || !input.Value().Api().Capture(input.Value().Instance(),available?&source:nullptr))return CommandResult::Fatal("input.capture_failed","Input rejected the source frame.");
        return CommandResult::Success();
    }
};
struct Control {
    static constexpr std::uint64_t ExecutionLocationRole=window::ProcessMainLocationRole;
    WorldCommandSystemHost Host;
    explicit Control(const abi::ObjectHostContext& c):Host("Input.WindowCapture",{c.Owner,c.CodeGeneration}) {
        auto u=Host.BeginUpdate();auto command=u.Bind<CaptureCommand>(CommandSpec{.Name="Input.Capture"});
        if(!command||!u.Export(input::CaptureCommandPort,command.Value())||!u.Commit())throw std::runtime_error("Register Input window adapter");
    }
    ISystemHost& GetSystemHost()noexcept{return Host;}
    std::uint32_t BindControl(const abi::ControlBindContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
};
struct AdapterApi {static constexpr TypeId TyeControlType=MakeTypeId("tye.input.window.control");static constexpr std::uint64_t TyeContractHash=0x3545ce01ull;std::uint32_t Reserved=0;};
const AdapterApi Api{};
const std::array Controls{abi::MakeHostInjectedTypedControlDescriptor<Control>(AdapterApi::TyeControlType,{"Window Input adapter",20},abi::ObjectScope::World,abi::ControlAccessRead,1,sizeof(Api),AdapterApi::TyeContractHash,&Api)};
const std::array Dependencies{abi::ModuleDependencyDescriptor{{"tye.input",9},{"2.0.0",5},{"3.0.0",5}},abi::ModuleDependencyDescriptor{{"tye.window.sdl3",15},{"1.0.0",5},{"2.0.0",5}}};
constexpr std::array<abi::StringView,0> Services{};constexpr std::array<abi::DataTypeDescriptor,0> Data{};constexpr std::array<abi::LauncherDescriptor,0> Launchers{};constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
constexpr TyeLocationSourceDeclarationV1 Location{sizeof(TyeLocationSourceDeclarationV1),1,TYE_LOCATION_SOURCE_DECLARATION_HASH,TYE_LOCATION_PLAN_SOURCE_ID,TYE_LOCATION_PLAN_SOURCE_HASH,1,sizeof(TyeLocationPlanSourceV1),TYE_LOCATION_PLAN_VIEW_HASH,1,sizeof(TyeLocationPlanViewV1),1024,8192,4,32};
const auto Descriptor=[]{auto d=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,{"tye.input.window",16},{"Window Input adapter",20},{"1.0.0",5},Dependencies,Services,Data,Controls,Launchers,Loaders,Capabilities);d.LocationSourceDeclaration=&Location;return d;}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

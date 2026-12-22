#include "base/UiWorld.hpp"
#include "base/GameUiWorld.hpp"

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <array>
#include <stdexcept>

namespace {

using namespace tye;

class UiControl final {
public:
    explicit UiControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World,
                  ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid()) throw std::invalid_argument("Ui requires a World");
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept {
        _domain.Reset();
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

    ui::World& Domain() noexcept { return _domain; }

private:
    WorldHandle _world;
    ui::World _domain;
};

class GameUiControl final {
public:
    explicit GameUiControl(const abi::ObjectHostContext& context)
        : _world(context.World), _domain(context.World,
            ModuleGenerationOwner{context.Owner,context.CodeGeneration}) {}
    std::uint32_t BindControl(const abi::ControlBindContext& context,abi::ModuleError*) noexcept {
        return context.Scope==abi::ObjectScope::World && context.World==_world;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*) noexcept { _domain.Reset();return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*) noexcept { return 1; }
    ui::GameWorld& Domain() noexcept { return _domain; }
private:
    WorldHandle _world;
    ui::GameWorld _domain;
};

const ui::GameUiControlApi GameInterface{
    [](void* p,const ui::DocumentDesc* d,ui::DocumentHandle* out) noexcept {
        return p && d && out?static_cast<GameUiControl*>(p)->Domain().Load(*d,*out):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h) noexcept {
        return p?static_cast<GameUiControl*>(p)->Domain().Close(h):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,const ui::UiUpdate* u) noexcept {
        return p && u?static_cast<GameUiControl*>(p)->Domain().Update(h,*u):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes text) noexcept {
        return p?static_cast<GameUiControl*>(p)->Domain().SetText(h,id,text):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes name,ui::UiBytes value) noexcept {
        return p?static_cast<GameUiControl*>(p)->Domain().SetProperty(h,id,name,value):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,ui::UiFrameInfo* out) noexcept {
        return p && out?static_cast<GameUiControl*>(p)->Domain().Describe(h,*out):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,std::uint64_t rev,const ui::UiFrameBuffer* b,ui::UiFrameInfo* out) noexcept {
        return p && b && out?static_cast<GameUiControl*>(p)->Domain().Read(h,rev,*b,*out):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,std::uint64_t after,ui::UiAction* out,std::uint32_t cap,
       std::uint32_t* count,std::uint64_t* latest) noexcept {
        return p && count && latest?static_cast<GameUiControl*>(p)->Domain().Actions(h,after,out,cap,*count,*latest):ui::GameUiResult::Invalid;
    },
    [](void* p,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes name,ui::UiBytes value) noexcept {
        return p?static_cast<GameUiControl*>(p)->Domain().SetAttribute(h,id,name,value):ui::GameUiResult::Invalid;
    },
};

const ui::UiControlApi UiInterface{
    [](void* instance, ui::NodeHandle parent, const ui::NodeDesc* desc,
       ui::NodeHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Create(
                              parent, desc, output) : ui::Invalid;
    },
    [](void* instance, ui::NodeHandle handle,
       const ui::NodeDesc* desc) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Update(
                              handle, desc) : ui::Invalid;
    },
    [](void* instance, ui::NodeHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Destroy(handle)
                        : ui::Invalid;
    },
    [](void* instance, float x, float y,
       ui::NodeHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Hit(x, y, output)
                        : ui::Invalid;
    },
    [](void* instance, ui::NodeHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Focus(handle)
                        : ui::Invalid;
    },
    [](void* instance, float x, float y,
       ui::PointerResult* output) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().PointerDown(
                              x, y, output) : ui::Invalid;
    },
    [](void* instance, ui::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Describe(info)
                        : ui::Invalid;
    },
    [](void* instance, ui::NodeSnapshot* output, std::uint32_t capacity,
       ui::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<UiControl*>(instance)->Domain().Read(
                              output, capacity, info) : ui::Invalid;
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<UiControl>(
        ui::UiControlApi::TyeControlType,
        {"Ui World Control", sizeof("Ui World Control") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        ui::UiControlApi::TyeInterfaceVersion, sizeof(ui::UiControlApi),
        ui::UiControlApi::TyeContractHash, &UiInterface),
    abi::MakeHostInjectedTypedControlDescriptor<GameUiControl>(
        ui::GameUiControlApi::TyeControlType,
        {"RmlUi Game UI Control",sizeof("RmlUi Game UI Control")-1},
        abi::ObjectScope::World,abi::ControlAccessWrite,
        ui::GameUiControlApi::TyeInterfaceVersion,sizeof(ui::GameUiControlApi),
        ui::GameUiControlApi::TyeContractHash,&GameInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.ui", sizeof("tye.ui") - 1},
    {"Ui", sizeof("Ui") - 1},
    {"0.2.0", sizeof("0.2.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

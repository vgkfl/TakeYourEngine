#include "base/InputWorld.hpp"

#include <Input/include/Interface/tye/input/InputControlApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using namespace tye;

class InputControl;

struct SharedInputWorldEntry final {
    WorldHandle World;
    ModuleGenerationOwner Owner;
    std::weak_ptr<input::InputWorld> State;
};

std::mutex SharedWorldsMutex;
std::vector<SharedInputWorldEntry> SharedWorlds;

std::shared_ptr<input::InputWorld> SharedWorld(
    const abi::ObjectHostContext& context) {
    if (!context.World.IsValid())
        throw std::invalid_argument("Input requires a World");
    const ModuleGenerationOwner owner{context.Owner, context.CodeGeneration};
    if (!owner.IsValid())
        throw std::invalid_argument("Input requires a module generation");
    std::lock_guard lock(SharedWorldsMutex);
    std::erase_if(SharedWorlds, [](const auto& entry) {
        return entry.State.expired();
    });
    for (const auto& entry : SharedWorlds) {
        if (entry.World == context.World && entry.Owner == owner) {
            if (auto state = entry.State.lock()) return state;
        }
    }
    auto state = std::make_shared<input::InputWorld>(context.World.Generation);
    SharedWorlds.push_back({context.World, owner, state});
    return state;
}

class InputControl final {
public:
    explicit InputControl(const abi::ObjectHostContext& context)
        : _world(context.World), _domain(SharedWorld(context)) {}

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
               context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }
    bool Capture(const input::SourceFrame* snapshot) noexcept {
        if (!_domain->Capture(snapshot)) return false;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_INPUT_TRACE")) {
            input::ActionFrame frame{};
            if (!_domain->Read(&frame)) return false;
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%u %u %llu\n", _world.Index,
                             _world.Generation,
                             static_cast<unsigned long long>(frame.FrameSequence));
                std::fclose(trace);
            }
        }
        return true;
    }

private:
    WorldHandle _world;
    std::shared_ptr<input::InputWorld> _domain;
};

class InputReadControl final {
public:
    explicit InputReadControl(const abi::ObjectHostContext& context)
        : _world(context.World), _domain(SharedWorld(context)) {}

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
               context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }
    std::uint32_t ReadAction(input::ActionFrame* output) const noexcept {
        return _domain->Read(output) ? 1u : 0u;
    }

private:
    WorldHandle _world;
    std::shared_ptr<input::InputWorld> _domain;
};

const input::InputControlApi InputInterface{
    [](void* instance, input::ActionFrame* output) noexcept {
        return static_cast<InputReadControl*>(instance)->ReadAction(output);
    },
};
const input::InputCaptureApi CaptureInterface{[](void* instance,const input::SourceFrame* source)noexcept{return instance && static_cast<InputControl*>(instance)->Capture(source)?1u:0u;}};

constexpr std::array<abi::ModuleDependencyDescriptor,0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<InputControl>(
        input::InputCaptureApi::TyeControlType,
        {"Input Capture Control", sizeof("Input Capture Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessWrite,
        input::InputCaptureApi::TyeInterfaceVersion,
        sizeof(input::InputCaptureApi),
        input::InputCaptureApi::TyeContractHash,
        &CaptureInterface),
    abi::MakeHostInjectedTypedControlDescriptor<InputReadControl>(
        input::InputControlApi::TyeControlType,
        {"Input ActionFrame Read Control", sizeof("Input ActionFrame Read Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead,
        input::InputControlApi::TyeInterfaceVersion,
        sizeof(input::InputControlApi),
        input::InputControlApi::TyeContractHash,
        &InputInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = [] {
    auto result = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"tye.input", sizeof("tye.input") - 1},
        {"Input", sizeof("Input") - 1},
        {"2.0.0", sizeof("2.0.0") - 1},
        Dependencies, HostServices, DataTypes, Controls,
        Launchers, ResourceLoaders, Capabilities);
    return result;
}();

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

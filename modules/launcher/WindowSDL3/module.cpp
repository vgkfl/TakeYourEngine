#include "base/WindowService.hpp"
#include "base/PresentCommand.hpp"

#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSnapshotApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#include <ModuleSdk/include/Interface/tye/module/HostExitIntentApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#include <array>
#include <atomic>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace tye;

std::mutex RegistryMutex;
std::weak_ptr<window::WindowService> CurrentWindow;
ModuleGenerationOwner CurrentWindowOwner{};

std::shared_ptr<window::WindowService> CreateWindow(
    const abi::ObjectHostContext& context) {
    if (context.World.IsValid() || context.LauncherBinding != nullptr ||
        context.Ports.Context == nullptr || context.Ports.Register == nullptr)
        throw std::invalid_argument("SDL3 launcher requires Static scope and a Port host");
    std::lock_guard lock(RegistryMutex);
    if (!CurrentWindow.expired())
        throw std::runtime_error("SDL3 launcher already has a live Static instance");
    return std::make_shared<window::WindowService>();
}

struct PumpEvents final {
    std::shared_ptr<window::WindowService> Window;

    explicit PumpEvents(std::shared_ptr<window::WindowService> window)
        : Window(std::move(window)) {}

    Result<void> Bind(CommandBindContext&) {
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) noexcept {
        return Window->Pump()
            ? CommandResult::Success()
            : CommandResult::Fatal("window.sdl3.pump_failed",
                                   "SDL3 event pump requires the process main thread and a live window.");
    }
};

struct EnsureInputRoute final {
    std::weak_ptr<window::WindowService> Window;
    window::WorldKey World;

    EnsureInputRoute(std::weak_ptr<window::WindowService> window,
                     window::WorldKey world)
        : Window(std::move(window)), World(world) {}

    Result<void> Bind(CommandBindContext&) {
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) noexcept {
        auto window = Window.lock();
        return window && window->EnsureActive(World)
            ? CommandResult::Success()
            : CommandResult::Fatal("window.sdl3.route_unavailable",
                                   "The paired window input route is unavailable.");
    }
};

class WindowLauncher final : public ISystemHostProvider {
public:
    static constexpr std::uint64_t ExecutionLocationRole =
        window::ProcessMainLocationRole;

    explicit WindowLauncher(const abi::ObjectHostContext& context)
        : _owner(context.Owner, context.CodeGeneration),
          _window(CreateWindow(context)),
          _host("WindowSDL3.Events", _owner) {
        auto update = _host.BeginUpdate();
        const auto pump = update.Bind<PumpEvents>(
            CommandSpec{.Name = "WindowSDL3.PumpEvents"}, _window);
        const auto present = update.Bind<window::StaticPresentCommand>(
            CommandSpec{.Name = "WindowSDL3.PresentBatch"}, _window);
        if (!pump || !present ||
            !update.DependsOn(present.Value(), pump.Value()) ||
            !update.Export<window::EventPort>(pump.Value()) ||
            !update.Export(window::PresentationPortType, present.Value()) ||
            !update.Commit())
            throw std::runtime_error("SDL3 launcher could not publish Static commands");
        const abi::HostPortRegistrationRequest request{
            .StructSize = sizeof(request),
            .Scope = abi::ObjectScope::Static,
            .Port = window::EventPortType,
            .ProviderObject = window::LauncherType,
            .ContractVersion = window::EventContractVersion,
            .CommandFormatVersion = window::EventFormatVersion,
            .ContractHash = window::EventContractHash,
            .CommandFormatHash = window::EventFormatHash,
            .ProviderOwner = _owner,
        };
        abi::ModuleError error{};
        if (context.Ports.Register(context.Ports.Context, &request,
                                   &_port, &error) == 0)
            throw std::runtime_error(std::string("SDL3 Port registration failed: ") +
                                     error.Code);
        auto presentationRequest = request;
        presentationRequest.Port = window::PresentationPortType;
        presentationRequest.ContractVersion = window::PresentationContractVersion;
        presentationRequest.CommandFormatVersion = window::PresentationFormatVersion;
        presentationRequest.ContractHash = window::PresentationContractHash;
        presentationRequest.CommandFormatHash = window::PresentationFormatHash;
        if (context.Ports.Register(context.Ports.Context, &presentationRequest,
                                   &_presentationPort, &error) == 0)
            throw std::runtime_error(std::string("SDL3 Presentation Port registration failed: ") +
                                     error.Code);

        std::lock_guard lock(RegistryMutex);
        CurrentWindow = _window;
        CurrentWindowOwner = _owner;
    }

    ~WindowLauncher() {
        {
            std::lock_guard lock(RegistryMutex);
            if (CurrentWindow.lock() == _window) {
                CurrentWindow.reset();
                CurrentWindowOwner = {};
            }
        }
        if (!_window->Shutdown()) std::terminate();
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError*) noexcept {
        if (!_window->BeginQuiesce()) return 0;
        _transaction = context.Transaction;
        _prepared.store(true, std::memory_order_release);
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle transaction,
                                abi::ModuleError*) noexcept {
        if (!_prepared.load(std::memory_order_acquire) ||
            transaction != _transaction || !_window->Shutdown()) return 0;
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle transaction,
                               abi::ModuleError*) noexcept {
        if (transaction != _transaction) return 0;
        if (!_window->Pause(false)) return 0;
        _transaction = {};
        _prepared.store(false, std::memory_order_release);
        return 1;
    }

private:
    ModuleGenerationOwner _owner;
    std::shared_ptr<window::WindowService> _window;
    SchedulerSystemHost _host;
    abi::HostPortIdentity _port{};
    abi::HostPortIdentity _presentationPort{};
    abi::QuiesceTransactionHandle _transaction{};
    std::atomic<bool> _prepared{false};
};

class WindowControl final : public ISystemHostProvider {
public:
    static constexpr std::uint64_t ExecutionLocationRole =
        window::ProcessMainLocationRole;

    explicit WindowControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _owner(context.Owner, context.CodeGeneration),
          _host("WindowSDL3.Control", _owner) {
        if (!_world.IsValid() || context.LauncherBinding == nullptr ||
            context.LauncherBinding->Binding.World != _world ||
            context.LauncherBinding->Binding.Launcher != window::LauncherType ||
            context.LauncherBinding->Binding.Control != window::ControlType ||
            context.LauncherBinding->Binding.Owner != _owner ||
            context.Ports.Context == nullptr || context.Ports.Connect == nullptr)
            throw std::invalid_argument("SDL3 World Control has no matching Launcher binding");

        {
            std::lock_guard lock(RegistryMutex);
            if (CurrentWindowOwner == _owner) _window = CurrentWindow;
        }
        if (_window.expired())
            throw std::runtime_error("SDL3 Static launcher is unavailable");

        auto update = _host.BeginUpdate();
        auto route = update.Bind<EnsureInputRoute>(
            CommandSpec{.Name = "WindowSDL3.EnsureInputRoute"},
            _window, Key());
        auto present = update.Bind<window::QueuePresentCommand>(
            CommandSpec{.Name = "WindowSDL3.QueuePresent"}, _window);
        if (!route || !present ||
            !update.DependsOn(present.Value(), route.Value()) ||
            !update.Export<window::EventPort>(route.Value()) ||
            !update.Export(window::PresentCommandPort, present.Value()) ||
            !update.Export(window::PresentationPortType, present.Value()) ||
            !update.Commit())
            throw std::runtime_error("SDL3 Control could not publish its World commands");

        const abi::HostPortConnectionRequest request{
            .StructSize = sizeof(request),
            .Port = window::EventPortType,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = window::EventContractVersion,
            .CommandFormatVersion = window::EventFormatVersion,
            .ContractHash = window::EventContractHash,
            .CommandFormatHash = window::EventFormatHash,
            .ConsumerOwner = _owner,
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(context.Ports.Context, &request,
                                  &_connection, &error) == 0)
            throw std::runtime_error(std::string("SDL3 Port connection failed: ") +
                                     error.Code);
        auto presentationRequest = request;
        presentationRequest.Port = window::PresentationPortType;
        presentationRequest.ContractVersion = window::PresentationContractVersion;
        presentationRequest.CommandFormatVersion = window::PresentationFormatVersion;
        presentationRequest.ContractHash = window::PresentationContractHash;
        presentationRequest.CommandFormatHash = window::PresentationFormatHash;
        if (context.Ports.Connect(context.Ports.Context, &presentationRequest,
                                  &_presentationConnection, &error) == 0)
            throw std::runtime_error(std::string("SDL3 Presentation Port connection failed: ") +
                                     error.Code);
        auto service = _window.lock();
        if (!service || !service->RegisterWorld(Key()))
            throw std::runtime_error("SDL3 Static launcher could not register the World");
        _registered = true;
    }

    ~WindowControl() {
        if (_registered)
            if (auto service = _window.lock()) service->UnregisterWorld(Key());
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError*) noexcept {
        _transaction = context.Transaction;
        _prepared.store(true, std::memory_order_release);
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle transaction,
                                abi::ModuleError*) noexcept {
        if (!_prepared.load(std::memory_order_acquire) ||
            transaction != _transaction) return 0;
        if (_registered) {
            auto service = _window.lock();
            if (!service || !service->UnregisterWorld(Key())) return 0;
            _registered = false;
        }
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle transaction,
                               abi::ModuleError*) noexcept {
        if (transaction != _transaction) return 0;
        _transaction = {};
        _prepared.store(false, std::memory_order_release);
        return 1;
    }

    std::uint32_t ReadInput(window::InputSnapshot* output) noexcept {
        if (!output || output->StructSize < sizeof(*output) ||
            _prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->Read(Key(), *output) ? 1u : 0u;
    }
    std::uint32_t SetActive() noexcept {
        if (_prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->Activate(Key()) ? 1u : 0u;
    }
    std::uint32_t ReadPresentationTarget(
        window::PresentationTarget* output) noexcept {
        if (!output || output->StructSize < sizeof(*output) ||
            _prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->ReadTarget(Key(), *output) ? 1u : 0u;
    }
    std::uint32_t OpenView(std::uint64_t identity, const char* title,
                           std::uint32_t titleBytes, std::uint32_t width,
                           std::uint32_t height) noexcept {
        if (_prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->OpenView(Key(), identity, title, titleBytes,
                                           width, height) ? 1u : 0u;
    }
    std::uint32_t OpenEmbeddedView(std::uint64_t identity) noexcept {
        if (_prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->OpenEmbeddedView(Key(), identity) ? 1u : 0u;
    }
    std::uint32_t ReadViewInput(std::uint64_t identity,
                                window::InputSnapshot* output) noexcept {
        if (!output || output->StructSize < sizeof(*output) ||
            _prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->ReadView(Key(), identity, *output) ? 1u : 0u;
    }
    std::uint32_t ReadViewTarget(std::uint64_t identity,
                                 window::PresentationTarget* output) noexcept {
        if (!output || output->StructSize < sizeof(*output) ||
            _prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->ReadViewTarget(Key(), identity, *output) ? 1u : 0u;
    }
    std::uint32_t CloseView(std::uint64_t identity) noexcept {
        if (_prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->CloseView(Key(), identity) ? 1u : 0u;
    }
    std::uint32_t QueuePresentation(std::uint64_t identity,
                                    std::uint32_t closeView, const void* source,
                                    std::uint32_t sourceBytes) noexcept {
        if (_prepared.load(std::memory_order_acquire) || closeView > 1) return 0;
        auto service = _window.lock();
        return service && service->QueuePresentation(Key(), identity,
            closeView ? window::PresentationAction::Close
                      : window::PresentationAction::Present,
            source, sourceBytes) ? 1u : 0u;
    }

private:
    window::WorldKey Key() const noexcept {
        return {_world.Index, _world.Generation};
    }

    WorldHandle _world;
    ModuleGenerationOwner _owner;
    WorldCommandSystemHost _host;
    std::weak_ptr<window::WindowService> _window;
    abi::HostPortConnectionIdentity _connection{};
    abi::HostPortConnectionIdentity _presentationConnection{};
    abi::QuiesceTransactionHandle _transaction{};
    std::atomic<bool> _prepared{false};
    bool _registered = false;
};

class WindowUiHostControl final {
public:
    static constexpr std::uint64_t ExecutionLocationRole =
        window::ProcessMainLocationRole;

    explicit WindowUiHostControl(const abi::ObjectHostContext& context)
        : _owner(context.Owner, context.CodeGeneration) {
        if (context.World.IsValid())
            throw std::invalid_argument("SDL3 UI Host requires Static scope");
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::Static &&
               !context.World.IsValid() ? 1u : 0u;
    }

    std::uint32_t BorrowMainWindow(void** output,
                                   std::uint64_t* identity) noexcept {
        if (!output || !identity) return 0;
        auto service = Service();
        void* borrowed = nullptr;
        std::uint64_t id = 0;
        if (!service || !service->BorrowMainWindow(borrowed, id)) return 0;
        *output = borrowed;
        *identity = id;
        return 1;
    }

    std::uint32_t AttachUi(void** output, std::uint64_t* identity,
                           std::uint64_t* leaseId) noexcept {
        if (!output || !identity || !leaseId) return 0;
        auto service = Service();
        void* window = nullptr;
        std::uint64_t id = 0, lease = 0;
        if (!service || !service->AttachUi(window, id, lease)) return 0;
        *output = window;
        *identity = id;
        *leaseId = lease;
        return 1;
    }

    std::uint32_t SetTextInputEnabled(std::uint64_t leaseId,
                                      std::uint32_t enabled) noexcept {
        if (enabled > 1) return 0;
        auto service = Service();
        return service && service->SetTextInputEnabled(leaseId, enabled != 0)
            ? 1u : 0u;
    }
    std::uint32_t ReadExitRequest(std::uint64_t lease,std::uint64_t* request)noexcept{
        if(!request)return 0;auto service=Service();return service && service->ReadExitRequest(lease,*request)?1u:0u;
    }
    std::uint32_t ResolveExitRequest(std::uint64_t lease,std::uint64_t request,std::uint32_t confirm)noexcept{
        if(confirm>1)return 0;auto service=Service();return service && service->ResolveExitRequest(lease,request,confirm!=0)?1u:0u;
    }

    std::uint32_t OpenUiViewport(std::uint64_t leaseId, const char* title,
                                  std::uint32_t titleBytes,
                                  std::uint32_t width, std::uint32_t height,
                                  std::uint32_t flags, void** window,
                                  std::uint64_t* windowId) noexcept {
        if (!window || !windowId) return 0;
        auto service = Service();
        void* created = nullptr;
        std::uint64_t id = 0;
        if (!service || !service->OpenUiViewport(leaseId, title, titleBytes,
                width, height, flags, created, id)) return 0;
        *window = created;
        *windowId = id;
        return 1;
    }

    window::UiEventReadResult ReadEvents(
        std::uint64_t after, window::WindowUiEvent* output,
        std::uint32_t capacity, window::WindowUiEventBatch* info) noexcept {
        if (!info) return window::UiEventReadResult::Invalid;
        auto service = Service();
        return service ? service->ReadUiEvents(after, output, capacity, *info)
                       : window::UiEventReadResult::Inactive;
    }

    std::uint32_t SetPanelLayout(WorldHandle world, std::uint64_t identity,
                                  std::uint64_t windowId,
                                  std::int32_t x, std::int32_t y,
                                  std::uint32_t width, std::uint32_t height,
                                  std::uint32_t visible,
                                  std::uint32_t focused) noexcept {
        if (!world.IsValid() || visible > 1 || focused > 1) return 0;
        auto service = Service();
        return service && service->SetPanelLayout(
            {world.Index, world.Generation}, identity, x, y, width, height,
            visible != 0, focused != 0, windowId) ? 1u : 0u;
    }

    std::uint32_t SelectWorld(std::uint64_t leaseId, WorldHandle world) noexcept {
        auto service = Service();
        return service && service->SelectUiWorld(leaseId,
            {world.Index, world.Generation}) ? 1u : 0u;
    }

private:
    std::shared_ptr<window::WindowService> Service() const noexcept {
        std::lock_guard lock(RegistryMutex);
        return CurrentWindowOwner == _owner ? CurrentWindow.lock() : nullptr;
    }

    ModuleGenerationOwner _owner;
};

class WindowSnapshotControl final {
public:
    explicit WindowSnapshotControl(const abi::ObjectHostContext& context)
        : _world(context.World) {
        if (!_world.IsValid())
            throw std::invalid_argument("SDL3 snapshot requires a World");
        std::lock_guard lock(RegistryMutex);
        _window = CurrentWindow;
        if (_window.expired())
            throw std::runtime_error("SDL3 Static launcher is unavailable");
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError*) noexcept {
        _transaction = context.Transaction;
        _prepared.store(true, std::memory_order_release);
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle transaction,
                                abi::ModuleError*) noexcept {
        return _prepared.load(std::memory_order_acquire) &&
                       transaction == _transaction ? 1u : 0u;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle transaction,
                               abi::ModuleError*) noexcept {
        if (!_prepared.load(std::memory_order_acquire) ||
            transaction != _transaction) return 0;
        _transaction = {};
        _prepared.store(false, std::memory_order_release);
        return 1;
    }

    std::uint32_t ReadInput(window::InputSnapshot* output) noexcept {
        if (!output || output->StructSize < sizeof(*output) ||
            _prepared.load(std::memory_order_acquire)) return 0;
        auto service = _window.lock();
        return service && service->Read({_world.Index, _world.Generation}, *output)
                   ? 1u : 0u;
    }

private:
    WorldHandle _world;
    std::weak_ptr<window::WindowService> _window;
    abi::QuiesceTransactionHandle _transaction{};
    std::atomic<bool> _prepared{false};
};

class WindowPointerControl final {
public:
    explicit WindowPointerControl(const abi::ObjectHostContext& context)
        : _world(context.World) {
        if (!_world.IsValid())
            throw std::invalid_argument("SDL3 pointer events require a World");
        std::lock_guard lock(RegistryMutex);
        _window = CurrentWindow;
        if (_window.expired())
            throw std::runtime_error("SDL3 Static launcher is unavailable");
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError*) noexcept {
        _transaction = context.Transaction;
        _prepared.store(true, std::memory_order_release);
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle transaction,
                                abi::ModuleError*) noexcept {
        return _prepared.load(std::memory_order_acquire) &&
                       transaction == _transaction ? 1u : 0u;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle transaction,
                               abi::ModuleError*) noexcept {
        if (!_prepared.load(std::memory_order_acquire) ||
            transaction != _transaction) return 0;
        _transaction = {};
        _prepared.store(false, std::memory_order_release);
        return 1;
    }

    window::PointerReadResult ReadEvents(
        std::uint64_t after, window::PointerEvent* output,
        std::uint32_t capacity, window::PointerBatchInfo* info) noexcept {
        if (_prepared.load(std::memory_order_acquire))
            return window::PointerReadResult::Inactive;
        auto service = _window.lock();
        return service
            ? service->ReadPointerEvents({_world.Index, _world.Generation},
                                         after, output, capacity, info)
            : window::PointerReadResult::Inactive;
    }
    window::PointerReadResult ReadGameUiEvents(std::uint64_t after,window::WindowUiEvent* output,std::uint32_t capacity,
        window::PointerBatchInfo* info,std::uint32_t* focused) noexcept {
        if(_prepared.load(std::memory_order_acquire))return window::PointerReadResult::Inactive;
        auto service=_window.lock();return service?service->ReadGameUiEvents({_world.Index,_world.Generation},after,output,capacity,info,focused):window::PointerReadResult::Inactive;
    }
    std::uint32_t SetGameTextInput(std::uint32_t enabled) noexcept {
        if(enabled>1 || _prepared.load(std::memory_order_acquire))return 0;
        auto service=_window.lock();return service && service->SetGameTextInput({_world.Index,_world.Generation},enabled!=0);
    }

private:
    WorldHandle _world;
    std::weak_ptr<window::WindowService> _window;
    abi::QuiesceTransactionHandle _transaction{};
    std::atomic<bool> _prepared{false};
};

const window::WindowControlApi ControlInterface{
    [](void* instance, window::InputSnapshot* output) noexcept {
        return static_cast<WindowControl*>(instance)->ReadInput(output);
    },
    [](void* instance) noexcept {
        return static_cast<WindowControl*>(instance)->SetActive();
    },
    [](void* instance, window::PresentationTarget* output) noexcept {
        return static_cast<WindowControl*>(instance)->ReadPresentationTarget(output);
    },
    [](void* instance, std::uint64_t identity, const char* title,
       std::uint32_t titleBytes, std::uint32_t width,
       std::uint32_t height) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->OpenView(
            identity, title, titleBytes, width, height) : 0u;
    },
    [](void* instance, std::uint64_t identity,
       window::InputSnapshot* output) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->ReadViewInput(
            identity, output) : 0u;
    },
    [](void* instance, std::uint64_t identity,
       window::PresentationTarget* output) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->ReadViewTarget(
            identity, output) : 0u;
    },
    [](void* instance, std::uint64_t identity) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->CloseView(identity) : 0u;
    },
    [](void* instance, std::uint64_t identity, std::uint32_t closeView,
       const void* source, std::uint32_t sourceBytes) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->QueuePresentation(
            identity, closeView, source, sourceBytes) : 0u;
    },
    [](void* instance, std::uint64_t identity) noexcept {
        return instance ? static_cast<WindowControl*>(instance)->OpenEmbeddedView(
            identity) : 0u;
    },
};
static_assert(window::WindowUiHostApi::TyeInterfaceVersion == 7);
const window::WindowUiHostApi UiHostInterface{
    [](void* instance, void** window, std::uint64_t* identity) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->BorrowMainWindow(window, identity) : 0u;
    },
    [](void* instance, std::uint64_t after, window::WindowUiEvent* output,
       std::uint32_t capacity, window::WindowUiEventBatch* info) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->ReadEvents(after, output, capacity, info)
            : window::UiEventReadResult::Inactive;
    },
    [](void* instance, WorldHandle world, std::uint64_t identity,
       std::uint64_t windowId,
       std::int32_t x, std::int32_t y, std::uint32_t width,
       std::uint32_t height, std::uint32_t visible,
       std::uint32_t focused) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->SetPanelLayout(world, identity, windowId, x, y, width, height,
                             visible, focused) : 0u;
    },
    [](void* instance, void** window, std::uint64_t* identity,
       std::uint64_t* leaseId) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->AttachUi(window, identity, leaseId) : 0u;
    },
    [](std::uint64_t leaseId) noexcept {
        std::shared_ptr<window::WindowService> service;
        {
            std::lock_guard lock(RegistryMutex);
            service = CurrentWindow.lock();
        }
        return service && service->DetachUi(leaseId) ? 1u : 0u;
    },
    [](void* instance, std::uint64_t leaseId,
       std::uint32_t enabled) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->SetTextInputEnabled(leaseId, enabled) : 0u;
    },
    [](void* instance, std::uint64_t leaseId, const char* title,
       std::uint32_t titleBytes, std::uint32_t width, std::uint32_t height,
       std::uint32_t flags, void** window,
       std::uint64_t* windowId) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->OpenUiViewport(leaseId, title, titleBytes, width, height,
                             flags, window, windowId) : 0u;
    },
    [](std::uint64_t leaseId, std::uint64_t windowId) noexcept {
        std::shared_ptr<window::WindowService> service;
        {
            std::lock_guard lock(RegistryMutex);
            service = CurrentWindow.lock();
        }
        return service && service->CloseUiViewport(leaseId, windowId)
            ? 1u : 0u;
    },
    [](void* instance, std::uint64_t leaseId, WorldHandle world) noexcept {
        return instance ? static_cast<WindowUiHostControl*>(instance)
            ->SelectWorld(leaseId, world) : 0u;
    },
    [](void* instance,std::uint64_t lease,std::uint64_t* request)noexcept{return instance?static_cast<WindowUiHostControl*>(instance)->ReadExitRequest(lease,request):0u;},
    [](void* instance,std::uint64_t lease,std::uint64_t request,std::uint32_t confirm)noexcept{return instance?static_cast<WindowUiHostControl*>(instance)->ResolveExitRequest(lease,request,confirm):0u;},
};
const window::WindowSnapshotApi SnapshotInterface{
    [](void* instance, window::InputSnapshot* output) noexcept {
        return static_cast<WindowSnapshotControl*>(instance)->ReadInput(output);
    },
};
const window::WindowPointerApi PointerInterface{
    [](void* instance, std::uint64_t after, window::PointerEvent* output,
       std::uint32_t capacity, window::PointerBatchInfo* info) noexcept {
        return instance
            ? static_cast<WindowPointerControl*>(instance)->ReadEvents(
                  after, output, capacity, info)
            : window::PointerReadResult::Invalid;
    },
    [](void* instance,std::uint64_t after,window::WindowUiEvent* output,std::uint32_t capacity,
       window::PointerBatchInfo* info,std::uint32_t* focused) noexcept {
        return instance?static_cast<WindowPointerControl*>(instance)->ReadGameUiEvents(after,output,capacity,info,focused):window::PointerReadResult::Invalid;
    },
    [](void* instance,std::uint32_t enabled) noexcept {
        return instance?static_cast<WindowPointerControl*>(instance)->SetGameTextInput(enabled):0u;
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<WindowUiHostControl>(
        window::UiHostControlType,
        {"SDL3 Static UI Host", sizeof("SDL3 Static UI Host") - 1},
        abi::ObjectScope::Static,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        window::WindowUiHostApi::TyeInterfaceVersion,
        sizeof(window::WindowUiHostApi),
        window::WindowUiHostApi::TyeContractHash,
        &UiHostInterface),
    abi::MakeHostInjectedTypedControlDescriptor<WindowControl>(
        window::ControlType,
        {"SDL3 Window Control", sizeof("SDL3 Window Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        window::WindowControlApi::TyeInterfaceVersion,
        sizeof(window::WindowControlApi),
        window::WindowControlApi::TyeContractHash,
        &ControlInterface),
    abi::MakeHostInjectedTypedControlDescriptor<WindowSnapshotControl>(
        window::WindowSnapshotApi::TyeControlType,
        {"SDL3 Window Snapshot", sizeof("SDL3 Window Snapshot") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead,
        window::WindowSnapshotApi::TyeInterfaceVersion,
        sizeof(window::WindowSnapshotApi),
        window::WindowSnapshotApi::TyeContractHash,
        &SnapshotInterface),
    abi::MakeHostInjectedTypedControlDescriptor<WindowPointerControl>(
        window::WindowPointerApi::TyeControlType,
        {"SDL3 Pointer Events", sizeof("SDL3 Pointer Events") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        window::WindowPointerApi::TyeInterfaceVersion,
        sizeof(window::WindowPointerApi),
        window::WindowPointerApi::TyeContractHash,
        &PointerInterface),
};
constexpr std::array Ports{
    abi::HostPortDescriptor{
        window::EventPortType,
        {"SDL3 Event Port", sizeof("SDL3 Event Port") - 1},
        window::LauncherType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        window::EventContractVersion,
        window::EventFormatVersion,
        window::EventContractHash,
        window::EventFormatHash,
    },
    abi::HostPortDescriptor{
        window::PresentationPortType,
        {"SDL3 Presentation Port", sizeof("SDL3 Presentation Port") - 1},
        window::LauncherType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        window::PresentationContractVersion,
        window::PresentationFormatVersion,
        window::PresentationContractHash,
        window::PresentationFormatHash,
    },
};
constexpr std::array RequiredPorts{
    abi::HostPortRequirementDescriptor{
        window::EventPortType,
        {"SDL3 Event Port", sizeof("SDL3 Event Port") - 1},
        window::ControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        window::EventContractVersion,
        window::EventFormatVersion,
        window::EventContractHash,
        window::EventFormatHash,
    },
    abi::HostPortRequirementDescriptor{
        window::PresentationPortType,
        {"SDL3 Presentation Port", sizeof("SDL3 Presentation Port") - 1},
        window::ControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        window::PresentationContractVersion,
        window::PresentationFormatVersion,
        window::PresentationContractHash,
        window::PresentationFormatHash,
    },
};
const std::array Launchers{
    abi::MakeLauncherDescriptor<WindowLauncher>(
        window::LauncherType,
        window::ControlType,
        window::EventPortType,
        {"SDL3 Desktop Window", sizeof("SDL3 Desktop Window") - 1},
        1, 1,
        0x69cc30b4bc34a56dull,
        0x87555ff1abe3a449ull,
        abi::LauncherActivation::AlwaysActive),
};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const abi::HostExitIntentApi ExitIntentProvider{
    sizeof(abi::HostExitIntentApi), 0, &RegistryMutex,
    [](void* context) noexcept {
        if (context != &RegistryMutex) return 0u;
        std::shared_ptr<window::WindowService> service;
        {
            std::lock_guard lock(RegistryMutex);
            service = CurrentWindow.lock();
        }
        return service && service->ExitRequested() ? 1u : 0u;
    },
};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        abi::HostExitIntentApi::TyeCapabilityId,
        {"Host exit intent", sizeof("Host exit intent") - 1},
        abi::HostExitIntentApi::TyeCapabilityVersion,
        sizeof(abi::HostExitIntentApi),
        abi::HostExitIntentApi::TyeCapabilityContractHash,
        &ExitIntentProvider,
    },
};

constexpr TyeLocationSourceDeclarationV1 LocationSourceDeclaration{
    sizeof(TyeLocationSourceDeclarationV1), 1,
    TYE_LOCATION_SOURCE_DECLARATION_HASH,
    TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
    1, sizeof(TyeLocationPlanSourceV1),
    TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1),
    1024, 8192, 4, 32,
};

const auto Descriptor = [] {
    auto result = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Launcher,
        {"tye.window.sdl3", sizeof("tye.window.sdl3") - 1},
        {"SDL3 Window", sizeof("SDL3 Window") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        Dependencies, HostServices, DataTypes, Controls,
        Ports, RequiredPorts, Launchers, ResourceLoaders, Capabilities);
    result.LocationSourceDeclaration = &LocationSourceDeclaration;
    return result;
}();

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

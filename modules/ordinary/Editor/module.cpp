#include "base/EditorWorld.hpp"
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
#include "base/EditorUiService.hpp"
#include "base/LiveImGuiHost.hpp"

#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorUiFrameApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectBuildPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorConsolePanelApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#endif

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#endif

#include <array>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace tye;

#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
std::mutex UiRegistryMutex;
std::weak_ptr<editor::UiService> CurrentUiService;
std::shared_ptr<editor::UiService> PlaybackService(void* context)noexcept{
    if(context!=&UiRegistryMutex)return {};std::lock_guard lock(UiRegistryMutex);return CurrentUiService.lock();
}
const editor::EditorPlaybackHostApi PlaybackProvider{
    sizeof(editor::EditorPlaybackHostApi),0,&UiRegistryMutex,
    [](void* p)noexcept{const auto service=PlaybackService(p);return service && service->EnablePlaybackHost()?1u:0u;},
    [](void* p,editor::PlaybackHostRequest* out)noexcept{const auto service=PlaybackService(p);return service && out && service->TakePlayback(*out)?1u:0u;},
    [](void* p,const editor::PlaybackHostRequest* expected,editor::PlaybackHostRequest* out)noexcept{const auto service=PlaybackService(p);return service && expected && out && service->ReadPlayback(*expected,*out)?1u:0u;},
    [](void* p,const editor::PlaybackHostOutcome* result)noexcept{const auto service=PlaybackService(p);return service && result && service->PublishPlayback(*result)?1u:0u;}
};

const editor::SceneProbeSetApi ProbeSetProvider{
    [](WorldHandle world,const editor::ProbeSet* probes,editor::ProbeSetRequest* out) noexcept {
        auto service=PlaybackService(&UiRegistryMutex);
        return service && service->PollProbeSet(world,probes,out);
    },
    [](WorldHandle world,const editor::ProbeSet* probes,editor::DirectoryPanelText text,bool dirty) noexcept {
        if(auto service=PlaybackService(&UiRegistryMutex))service->ReportProbeSet(world,probes,text,dirty);
    }
};
const editor::SceneProbeApi ProbeProvider{
    [](WorldHandle world,const editor::LocalProbe* probe,editor::ProbeRequest* out) noexcept {
        auto service=PlaybackService(&UiRegistryMutex);
        return service && service->PollProbe(world,probe,out);
    },
    [](WorldHandle world,const editor::LocalProbe* probe,editor::DirectoryPanelText text,bool dirty) noexcept {
        if(auto service=PlaybackService(&UiRegistryMutex))service->ReportProbe(world,probe,text,dirty);
    }
};
const editor::SceneChannelsApi ChannelProvider{
    [](WorldHandle world) noexcept -> std::uint32_t {
        auto service=PlaybackService(&UiRegistryMutex);
        return service ? service->SceneChannel(world,true) : 0;
    }
};
const editor::PassAuthorApi PassProvider{
    [](const editor::DirectoryPanelText* names,std::uint32_t count) noexcept -> std::uint32_t {
        try {
            auto service=PlaybackService(&UiRegistryMutex);
            if (!service || count>256 || (count && !names)) return 0;
            std::vector<std::string> types;
            for (std::uint32_t i=0;i<count;++i) {
                if (!names[i].Data || !names[i].Size || names[i].Size>=96) return 0;
                types.emplace_back(names[i].Data,names[i].Size);
            }
            auto& state=service->Passes;
            std::lock_guard lock(state.Mutex);
            state.Types.swap(types);
            return 1;
        } catch (...) { return 0; }
    },
    [](editor::PassRequest* out) noexcept -> std::uint32_t {
        auto service=PlaybackService(&UiRegistryMutex);
        if (!service || !out) return 0;
        auto& state=service->Passes;
        std::lock_guard lock(state.Mutex);
        if (!state.Pending) return 0;
        *out=*state.Pending;
        state.Pending.reset();
        return 1;
    },
    [](editor::DirectoryPanelText message) noexcept {
        try {
            auto service=PlaybackService(&UiRegistryMutex);
            if (!service || !message.Data || message.Size>4096) return;
            auto& state=service->Passes;
            std::lock_guard lock(state.Mutex);
            state.Status.assign(message.Data,message.Size);
        } catch (...) {}
    },
    [](editor::DirectoryPanelText name,const editor::PassSource* entries,std::uint32_t count) noexcept -> std::uint32_t {
        try {
            auto service=PlaybackService(&UiRegistryMutex);
            if (!service || !name.Data || !name.Size || name.Size>1024 || count>256 || !entries) return 0;
            std::vector<std::pair<std::string,std::string>> data;
            std::size_t bytes=0;
            for (std::uint32_t i=0;i<count;++i) {
                auto [key,value]=entries[i];
                if (!key.Data || !key.Size || key.Size>1024 || !value.Data || value.Size>65536 ||
                    (bytes+=value.Size)>1048576) return 0;
                data.emplace_back(std::string(key.Data,key.Size),std::string(value.Data,value.Size));
            }
            auto& state=service->Passes;
            std::lock_guard lock(state.Mutex);
            state.Pipeline.assign(name.Data,name.Size);
            state.Sources.swap(data);
            ++state.Version;
            return 1;
        } catch (...) { return 0; }
    },
    [](editor::DirectoryPanelText name,std::uint64_t last,void* context,
       void (*copy)(void*,const editor::PassSource*,std::uint32_t) noexcept) noexcept -> std::uint64_t {
        try {
            auto service=PlaybackService(&UiRegistryMutex);
            if (!service || !name.Data || !copy) return last;
            auto& state=service->Passes;
            std::unique_lock lock(state.Mutex);
            if (last>=state.Version || state.Pipeline!=std::string_view(name.Data,name.Size)) return last;
            const auto version=state.Version;
            auto data=state.Sources;
            lock.unlock();
            std::vector<editor::PassSource> entries;
            for (const auto& [k,v]:data) entries.push_back({{k.data(),k.size()},{v.data(),v.size()}});
            copy(context,entries.data(),entries.size());
            return version;
        } catch (...) { return last; }
    }
};

const editor::EditorDirectoryPanelApi DirectoryPanelProvider{
    sizeof(editor::EditorDirectoryPanelApi), 0, &UiRegistryMutex,
    [](void* context, editor::DirectoryPanelRequest* request) noexcept {
        if (context != &UiRegistryMutex || !request) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        return service && service->TakeDirectoryPanelRequest(*request)
            ? 1u : 0u;
    },
    [](void* context, const editor::DirectoryPanelInput* input) noexcept {
        if (context != &UiRegistryMutex || !input) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        if (!service || !service->PublishDirectoryPanel(*input)) return 0u;
        if (const auto* file = std::getenv("TYE_TEST_STAGE2_EDITOR_OPEN_FILE"))
            if (!service->ReadProjectFileOpenStatus()) service->RequestOpenProjectFile(file);
        return 1u;
    },
    [](void* context, editor::ProjectFileOpenRequest* request) noexcept {
        if (context != &UiRegistryMutex || !request) return 0u;
        std::shared_ptr<editor::UiService> service;
        { std::lock_guard lock(UiRegistryMutex); service = CurrentUiService.lock(); }
        return service && service->TakeProjectFileOpen(*request) ? 1u : 0u;
    },
    [](void* context, const editor::ProjectFileOpenOutcome* outcome) noexcept {
        if (context != &UiRegistryMutex || !outcome) return 0u;
        std::shared_ptr<editor::UiService> service;
        { std::lock_guard lock(UiRegistryMutex); service = CurrentUiService.lock(); }
        return service && service->PublishProjectFileOpen(*outcome) ? 1u : 0u;
    },
};

const editor::EditorProjectBuildPanelApi ProjectBuildPanelProvider{
    sizeof(editor::EditorProjectBuildPanelApi), 0, &UiRegistryMutex,
    [](void* context, editor::BuildPanelAction* action) noexcept {
        if (context != &UiRegistryMutex || !action) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        return service && service->TakeProjectBuildAction(*action) ? 1u : 0u;
    },
    [](void* context, const editor::BuildPanelInput* input) noexcept {
        if (context != &UiRegistryMutex || !input) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        return service && service->PublishProjectBuildPanel(*input) ? 1u : 0u;
    },
    [](void* context, const editor::BuildPanelAction* action) noexcept {
        if (context != &UiRegistryMutex || !action || action->StructSize < sizeof(*action)) return 0u;
        const auto* end = static_cast<const char*>(std::memchr(action->Description, 0, sizeof(action->Description)));
        if (!end) return 0u;
        std::shared_ptr<editor::UiService> service;
        { std::lock_guard lock(UiRegistryMutex); service = CurrentUiService.lock(); }
        if (!service) return 0u;
        if (action->Kind == editor::BuildPanelActionKind::Cancel)
            return service->RequestProjectBuildCancel() ? 1u : 0u;
        if (action->Kind == editor::BuildPanelActionKind::WorldFocus ||
            action->Kind == editor::BuildPanelActionKind::WorldBuild)
            return end == action->Description &&
                service->RequestWorldBuild(action->World, action->Kind) ? 1u : 0u;
        return action->Kind == editor::BuildPanelActionKind::Start &&
            service->RequestProjectBuild({action->Description, static_cast<std::size_t>(end - action->Description)}) ? 1u : 0u;
    },
    [](void* context, editor::BuildPanelSnapshotSink* sink) noexcept {
        if (context != &UiRegistryMutex || !sink) return 0u;
        std::shared_ptr<editor::UiService> service;
        { std::lock_guard lock(UiRegistryMutex); service = CurrentUiService.lock(); }
        return service && service->ReadProjectBuildPanel(*sink) ? 1u : 0u;
    },
    [](void* context, WorldHandle world) noexcept {
        if (context != &UiRegistryMutex) return 0u;
        std::shared_ptr<editor::UiService> service;
        { std::lock_guard lock(UiRegistryMutex); service = CurrentUiService.lock(); }
        editor::SimulationState state;
        return service && service->ReadSimulationState(world, state) &&
            state.Mode == editor::SimulationMode::Stopped &&
            !state.StepPending && !state.AuthoringBlocked ? 1u : 0u;
    },
};

const editor::EditorConsolePanelApi ConsolePanelProvider{
    sizeof(editor::EditorConsolePanelApi), 0, &UiRegistryMutex,
    [](void* context, editor::ConsolePanelRequest* request) noexcept {
        if (context != &UiRegistryMutex || !request) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        return service && service->ReadConsolePanelRequest(*request) ? 1u : 0u;
    },
    [](void* context, const editor::ConsolePanelBatchInput* input) noexcept {
        if (context != &UiRegistryMutex || !input) return 0u;
        std::shared_ptr<editor::UiService> service;
        {
            std::lock_guard lock(UiRegistryMutex);
            service = CurrentUiService.lock();
        }
        return service && service->PublishConsolePanel(*input) ? 1u : 0u;
    },
};

struct UiFrameCommand final {
    UiFrameCommand(std::shared_ptr<editor::UiService> service,
                   std::shared_ptr<editor::LiveImGuiHost> host)
        : Service(std::move(service)), Host(std::move(host)) {}

    Result<void> Bind(CommandBindContext& context) {
        auto& statics = context.Get<StaticContext>();
        auto window = context.Write(statics.Get<window::WindowUiHostApi>());
        if (!window) return Result<void>::Failure(window.GetError());
        Window = std::move(window).Value();
        auto render = context.Write(statics.Get<render::RenderDispatchApi>());
        if (!render && render.GetError().Code() != "control.provider_unavailable")
            return Result<void>::Failure(render.GetError());
        HasRender = static_cast<bool>(render);
        if (render) Render = std::move(render).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto window = context.Write(Window);
        if (!window) return CommandResult::Fatal(window.GetError().Code(),
                                                 window.GetError().Message());
        auto lease = std::move(window).Value();
        const auto& api = lease.Api();
        if (!api.AttachUi || !api.DetachUi || !api.BorrowMainWindow ||
            !api.ReadEvents || !api.SetPanelLayout ||
            !api.OpenUiViewport || !api.CloseUiViewport)
            return CommandResult::Fatal("editor.ui_contract_invalid",
                                        "The Window UI Host contract is incomplete.");
        if (!Host->AttachUi(api, lease.Instance()))
            return CommandResult::Fatal("editor.ui_attach_failed",
                                        "The main UI window lease was rejected.");
        std::array<window::WindowUiEvent, window::MaxUiEvents> events{};
        window::WindowUiEventBatch batch{};
        const auto read = api.ReadEvents(lease.Instance(), Cursor,
            events.data(), static_cast<std::uint32_t>(events.size()), &batch);
        if (read == window::UiEventReadResult::Overrun) {
            Cursor = batch.LatestSequence;
            Host->ResetInput();
            batch.EventCount = 0;
        } else if (read != window::UiEventReadResult::Ok) {
            return CommandResult::Fatal("editor.ui_event_read_failed",
                                        "The Window UI event journal could not be read.");
        } else Cursor = batch.LatestSequence;
        void* borrowedWindow = nullptr;
        std::uint64_t windowId = 0;
        if (!api.BorrowMainWindow(lease.Instance(), &borrowedWindow, &windowId) ||
            !borrowedWindow || !windowId)
            return CommandResult::Fatal("editor.ui_window_unavailable",
                                        "The main window is unavailable on ProcessMain.");
        const bool closing = std::any_of(events.begin(), events.begin() + batch.EventCount,
            [windowId](const auto& event) {
                return event.Kind == window::UiEventKind::Quit ||
                    (event.Kind == window::UiEventKind::Close && event.WindowId == windowId);
            });
        const auto frame = [&](const render::RenderDispatchApi* previewApi, void* previewInstance) {
            return Host->Frame(borrowedWindow, windowId,
                std::span<const window::WindowUiEvent>(events.data(), batch.EventCount),
                *Service, api, lease.Instance(), previewApi, previewInstance);
        };
        bool drawn = false;
        if (HasRender) {
            auto renderer = context.Write(Render);
            if (renderer) {
                auto borrowed = std::move(renderer).Value();
                drawn = frame(&borrowed.Api(), borrowed.Instance());
                const auto* capture=std::getenv("TYE_TEST_EDITOR_CAPTURE_VIEW");
                const auto* captureAt=capture ? std::getenv("TYE_TEST_EDITOR_CAPTURE_EPOCH") : nullptr;
                if (drawn && capture && Epochs==(captureAt ? std::strtoul(captureAt,nullptr,10) : 20u) &&
                    (std::string_view(capture)=="Scene" || std::string_view(capture)=="Game")) {
                    WorldHandle selected{};
                    editor::SimulationMode mode{};
                    if (Service->Active(selected,mode)) {
                        unsigned width=1024,height=576;
                        editor::LiveImGuiHost::GameCaptureSize(width,height);
                        std::vector<std::uint8_t> rgba(width*height*4);
                        const render::ImageReadback image{sizeof(image),width,height,width*4,rgba.data(),rgba.size()};
                        const auto view=std::string_view(capture)=="Scene" ? 2u : 1u;
                        if (borrowed.Api().CapturePreparedWorld &&
                            borrowed.Api().CapturePreparedWorld(borrowed.Instance(),selected,view,&image)==render::Status::Ok) {
                            if (auto* output=std::fopen("capture.rgba","wbx")) {
                                std::fwrite(rgba.data(),1,rgba.size(),output);
                                std::fclose(output);
                            }
                        }
                    }
                }
                if (drawn && closing) {
                    WorldHandle selected{};
                    editor::SimulationMode mode{};
                    if (Service->Active(selected, mode))
                        Host->SaveWorldPreview(borrowed.Api(), borrowed.Instance(), selected);
                }
            } else drawn = frame(nullptr, nullptr);
        } else drawn = frame(nullptr, nullptr);
        if (!drawn)
            return CommandResult::Fatal("editor.ui_frame_failed",
                                        "The live Editor UI frame failed.");
        ++Epochs;
        for (const auto& hook : std::array{
                 std::pair{"TYE_TEST_STAGE2_EDITOR_PAUSE_EPOCH", editor::SimulationAction::Pause},
                 std::pair{"TYE_TEST_STAGE2_EDITOR_STEP_EPOCH", editor::SimulationAction::Step},
                 std::pair{"TYE_TEST_STAGE2_EDITOR_PLAY_EPOCH", editor::SimulationAction::Play},
                 std::pair{"TYE_TEST_STAGE2_EDITOR_STOP_EPOCH", editor::SimulationAction::Stop}}) {
            const auto* value = std::getenv(hook.first);
            if (!value) continue;
            char* end = nullptr;
            errno = 0;
            const auto selected = std::strtoull(value, &end, 10);
            if (errno || end == value || *end || selected == 0)
                return CommandResult::Fatal("editor.ui_test_action_invalid",
                                            "A scripted UI Epoch is invalid.");
            if (selected != Epochs) continue;
            if (const auto* all=std::getenv("TYE_TEST_STAGE2_EDITOR_ACTION_ALL_WORLDS");all && std::string_view(all)=="1") {
                const auto worlds=Service->RegisteredWorlds();
                if(worlds.empty())return CommandResult::Fatal("editor.ui_test_action_failed","The scripted UI action had no registered Worlds.");
                WorldHandle original{};editor::SimulationMode mode{};Service->Active(original,mode);
                for(const auto world:worlds)if(!Service->Select(world) || !Service->SetAction(world,hook.second))
                    return CommandResult::Fatal("editor.ui_test_action_failed","A registered World rejected the scripted UI action.");
                if(original.IsValid())Service->Select(original);
                continue;
            }
            WorldHandle world{};
            editor::SimulationMode mode{};
            if (!Service->Active(world, mode))
                return CommandResult::Fatal("editor.ui_test_action_failed",
                                            "The scripted UI action had no selected World.");
            if (!Service->SetAction(world, hook.second))
                return CommandResult::Fatal("editor.ui_test_action_failed",
                                            "The selected World rejected the scripted simulation action.");
        }
        return CommandResult::Success();
    }

    ControlBinding<window::WindowUiHostApi> Window;
    ControlBinding<render::RenderDispatchApi> Render;
    bool HasRender = false;
    std::shared_ptr<editor::UiService> Service;
    std::shared_ptr<editor::LiveImGuiHost> Host;
    std::uint64_t Cursor = 0;
    std::uint64_t Epochs = 0;
};

struct EnsureUiRoute final {
    std::weak_ptr<editor::UiService> Service;
    WorldHandle World;

    EnsureUiRoute(std::weak_ptr<editor::UiService> service, WorldHandle world)
        : Service(std::move(service)), World(world) {}

    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) noexcept {
        auto service = Service.lock();
        return service && service->IsRegistered(World)
            ? CommandResult::Success()
            : CommandResult::Fatal("editor.ui_route_unavailable",
                                   "The WorldLocal UI route is no longer registered.");
    }
};

class EditorUiFrameControl final : public ISystemHostProvider {
public:
    static constexpr std::uint64_t ExecutionLocationRole =
        window::ProcessMainLocationRole;

    explicit EditorUiFrameControl(const abi::ObjectHostContext& context)
        : _service(std::make_shared<editor::UiService>(
              ModuleGenerationOwner{context.Owner, context.CodeGeneration})),
          _host("Editor.UiFrame", {context.Owner, context.CodeGeneration}),
          _renderer(std::make_shared<editor::LiveImGuiHost>()) {
        if (context.World.IsValid())
            throw std::invalid_argument("Editor UI requires Static scope.");
        if (const auto* file = std::getenv("TYE_TEST_STAGE2_EDITOR_OPEN_FILE")) {
            const std::string_view path(file);
            const auto slash = path.find_last_of('/');
            _service->RequestDirectoryPanel(slash == path.npos ? std::string_view{} : path.substr(0, slash));
        }
        auto update = _host.BeginUpdate();
        auto frame = update.Bind<UiFrameCommand>(
            CommandSpec{.Name = "Editor.UiFrame"}, _service, _renderer);
        if (!frame || !update.Export(editor::UiFrameCommandPort, frame.Value()) ||
            !update.Export(window::PresentationPortType, frame.Value()) ||
            !update.Commit())
            throw std::runtime_error("Editor UI command publication failed.");
        const abi::HostPortRegistrationRequest request{
            .StructSize = sizeof(request),
            .Scope = abi::ObjectScope::Static,
            .Port = editor::UiFrameCommandPort,
            .ProviderObject = editor::UiFrameControlType,
            .ContractVersion = editor::UiFramePortContractVersion,
            .CommandFormatVersion = editor::UiFramePortFormatVersion,
            .ContractHash = editor::UiFramePortContractHash,
            .CommandFormatHash = editor::UiFramePortFormatHash,
            .ProviderOwner = {context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Context == nullptr || context.Ports.Register == nullptr ||
            context.Ports.Register(context.Ports.Context, &request, &_port, &error) == 0)
            throw std::runtime_error(std::string("Editor UI Port registration failed: ") +
                                     error.Code);
        // UI layout and close-time offscreen capture finish before Static
        // presentation uses the same Render dispatch instance.
        const abi::HostPortConnectionRequest presentationRequest{
            .StructSize = sizeof(presentationRequest),
            .Port = window::PresentationPortType,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = window::PresentationContractVersion,
            .CommandFormatVersion = window::PresentationFormatVersion,
            .ContractHash = window::PresentationContractHash,
            .CommandFormatHash = window::PresentationFormatHash,
            .ConsumerOwner = {context.Owner, context.CodeGeneration},
        };
        if (context.Ports.Connect == nullptr ||
            context.Ports.Connect(context.Ports.Context, &presentationRequest,
                                  &_presentationConnection, &error) == 0)
            throw std::runtime_error(std::string("Editor presentation Port connection failed: ") +
                                     error.Code);
        std::lock_guard lock(UiRegistryMutex);
        if (!CurrentUiService.expired())
            throw std::runtime_error("An Editor Static UI service is already live.");
        CurrentUiService = _service;
    }

    ~EditorUiFrameControl() {
        _renderer->Shutdown();
        _service->Retire();
        std::lock_guard lock(UiRegistryMutex);
        if (CurrentUiService.lock() == _service) CurrentUiService.reset();
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }
    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::Static &&
            !context.World.IsValid();
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError* error) noexcept {
        if(context.Reason!=abi::ObjectQuiesceReason::Stop && !_service->PlaybackRetirementReady()){
            abi::SetModuleError(error,"editor.playback_busy","Stop the original play instance and finish its transition before replacing the Editor provider.");return 0;
        }
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept {
        _renderer->Shutdown();
        _service->Retire();
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }
    std::uint32_t SelectWorld(WorldHandle world) noexcept {
        return _service->Select(world);
    }

private:
    std::shared_ptr<editor::UiService> _service;
    SchedulerSystemHost _host;
    std::shared_ptr<editor::LiveImGuiHost> _renderer;
    abi::HostPortIdentity _port{};
    abi::HostPortConnectionIdentity _presentationConnection{};
};
#endif

class EditorControlBase {
public:
    explicit EditorControlBase(const abi::ObjectHostContext& context)
        : _world(context.World),
          _owner(context.Owner, context.CodeGeneration),
          _domain(editor::SharedWorld(
              context.World,
              _owner)) {
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        std::lock_guard lock(UiRegistryMutex);
        _ui = CurrentUiService;
        if (auto service = _ui.lock()) {
            if (!service->Register(_world, _owner, _domain))
                throw std::runtime_error("Editor World registration failed.");
            _registered = true;
        }
#endif
    }

    ~EditorControlBase() {
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        if (_registered)
            if (auto service = _ui.lock()) service->Unregister(_world, _owner);
#endif
    }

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

    editor::World& Domain() noexcept { return *_domain; }
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
    std::weak_ptr<editor::UiService> UiServiceRef() const noexcept {
        return _registered ? _ui : std::weak_ptr<editor::UiService>{};
    }
    std::uint32_t ReadTickGate(editor::SimulationTickGate* gate) noexcept {
        if (!gate || gate->StructSize < sizeof(*gate)) return 0;
        if (auto service = _ui.lock())
            return service->ReadTickGate(_world, *gate);
        if (_registered) return 0;
        *gate = {};
        return 1;
    }
    std::uint32_t ReadSimulationState(editor::SimulationState* state) const noexcept {
        if (!state || state->StructSize < sizeof(*state)) return 0;
        if (auto service = _ui.lock()) return service->ReadSimulationState(_world, *state);
        return 0;
    }
    std::uint32_t RequestSimulation(editor::SimulationIntent intent,
                                    std::uint64_t revision) noexcept {
        if (auto service = _ui.lock()) return service->RequestSimulation(_world, intent, revision);
        return 0;
    }
#endif

private:
    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::shared_ptr<editor::World> _domain;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
    std::weak_ptr<editor::UiService> _ui;
    bool _registered = false;
#endif
};

class EditorProjectAuthorControl final {
    ModuleGenerationOwner _provider;
    std::map<std::uint64_t,std::shared_ptr<editor::World>> _producers;
    std::uint64_t _active=0;
    std::shared_ptr<editor::World> Find(editor::ProjectAuthorToken token)const noexcept {
        if(token.Provider!=_provider)return {};
        const auto found=_producers.find(token.Value);return found==_producers.end()?nullptr:found->second;
    }
public:
    explicit EditorProjectAuthorControl(const abi::ObjectHostContext& context):_provider{context.Owner,context.CodeGeneration}{
        if(context.World.IsValid())throw std::invalid_argument("Project authoring requires Static scope.");
    }
    std::uint32_t BindControl(const abi::ControlBindContext& c,abi::ModuleError*)noexcept{return c.Scope==abi::ObjectScope::Static && !c.World.IsValid();}
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{return 1;}
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,abi::ModuleError*)noexcept{for(auto& [id,domain]:_producers){(void)id;domain->Reset();}_producers.clear();return 1;}
    std::uint32_t Create(ModuleGenerationOwner producer,editor::ProjectAuthorToken* output)noexcept{
        if(!output || !producer.IsValid())return editor::Invalid;
        // One copied inspector stream per producer module. A new command/code
        // generation retires that module's prior token even without a selection.
        std::erase_if(_producers,[&](const auto& entry){editor::SnapshotInfo info;return entry.second->Describe(&info)==editor::Ok && info.Stamp.Owner.Module==producer.Module;});
        if(_producers.size()>=4)return editor::Full;
        try{auto domain=std::make_shared<editor::World>(WorldHandle{},producer,editor::AuthorScope::Project);editor::SnapshotInfo info;
            if(domain->Describe(&info)!=editor::Ok)return editor::Invalid;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
            std::shared_ptr<editor::UiService> service;{std::lock_guard lock(UiRegistryMutex);service=CurrentUiService.lock();}
            if(service && !service->RegisterProjectAuthorState(domain))return editor::Full;
#endif
            _producers.emplace(info.Stamp.Instance,std::move(domain));*output={info.Stamp.Instance,_provider};return editor::Ok;
        }catch(...){return editor::Full;}
    }
    std::uint32_t Selection(editor::ProjectAuthorSelection* output)const noexcept{
        if(!output || output->StructSize<sizeof(*output))return editor::Invalid;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        std::shared_ptr<editor::UiService> service;{std::lock_guard lock(UiRegistryMutex);service=CurrentUiService.lock();}
        if(service)return service->ReadProjectAuthorSelection(*output)?editor::Ok:editor::Invalid;
#endif
        *output={};output->Revision=1;return editor::Ok;
    }
    std::uint32_t Submit(editor::ProjectAuthorToken token,const editor::ProjectAuthorSelection* selection,const editor::FrameInput* input)noexcept{
        const auto domain=Find(token);
        if(!domain || token.Value<_active || !selection || selection->StructSize<sizeof(*selection) || selection->Reserved)return editor::Invalid;
        const auto status=domain->Submit(input);if(status!=editor::Ok)return status;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        std::shared_ptr<editor::UiService> service;{std::lock_guard lock(UiRegistryMutex);service=CurrentUiService.lock();}
        if(service && !service->PublishProjectAuthor(*selection,domain))return editor::Invalid;
#endif
        _active=token.Value;
        std::erase_if(_producers,[&](const auto& entry){return entry.first<_active;});return editor::Ok;
    }
    std::uint32_t SetAuthorState(editor::ProjectAuthorToken token,const editor::AuthorState* state)noexcept{
        const auto domain=Find(token);if(!domain)return editor::Invalid;const auto result=domain->SetAuthorState(state);if(result!=editor::Ok)return result;
        return editor::Ok;
    }
    std::uint32_t CanWrite(editor::ProjectAuthorToken token)const noexcept{
        if(!Find(token))return editor::Invalid;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        std::shared_ptr<editor::UiService> service;{std::lock_guard lock(UiRegistryMutex);service=CurrentUiService.lock();}
        if(service && !service->PlaybackRetirementReady())return editor::Invalid;
#endif
        return editor::Ok;
    }
    std::uint32_t Pop(editor::ProjectAuthorToken token,editor::ButtonEvent* output)noexcept{const auto domain=Find(token);return domain?domain->PopEvent(output):editor::Invalid;}
    std::uint32_t Describe(editor::ProjectAuthorToken token,editor::SnapshotInfo* output)const noexcept{const auto domain=Find(token);return domain?domain->Describe(output):editor::Invalid;}
    std::uint32_t SelectFile(editor::ProjectAuthorToken token,const editor::ProjectAuthorSelection* expected,editor::TextInput path)noexcept{
        if(!Find(token) || !expected || !path.Bytes || !path.Size)return editor::Invalid;
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        std::shared_ptr<editor::UiService> service;{std::lock_guard lock(UiRegistryMutex);service=CurrentUiService.lock();}
        if(service)return service->SelectAuthorFile(*expected,{path.Bytes,path.Size})?editor::Ok:editor::Invalid;
#endif
        return editor::Missing;
    }
};

class EditorAuthorControl final : public EditorControlBase {
public:
    using EditorControlBase::EditorControlBase;
};

class EditorSnapshotControl final : public EditorControlBase {
public:
    using EditorControlBase::EditorControlBase;
};

class EditorInputControl final : public EditorControlBase {
public:
    using EditorControlBase::EditorControlBase;
};

#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
class EditorSimulationRequestControl final : public EditorControlBase {
public:
    using EditorControlBase::EditorControlBase;
};

class EditorSimulationControl final : public EditorControlBase,
                                      public ISystemHostProvider {
public:
    explicit EditorSimulationControl(const abi::ObjectHostContext& context)
        : EditorControlBase(context),
          _host("Editor.UiRoute", {context.Owner, context.CodeGeneration}) {
        auto service = UiServiceRef();
        if (service.expired() || context.Ports.Context == nullptr ||
            context.Ports.Connect == nullptr)
            throw std::invalid_argument("Editor WorldLocal has no Static UI service or Port host.");
        auto update = _host.BeginUpdate();
        auto route = update.Bind<EnsureUiRoute>(
            CommandSpec{.Name = "Editor.EnsureUiRoute"}, service, context.World);
        if (!route || !update.Export(editor::UiFrameCommandPort, route.Value()) ||
            !update.Commit())
            throw std::runtime_error("Editor WorldLocal UI route publication failed.");
        const abi::HostPortConnectionRequest request{
            .StructSize = sizeof(request),
            .Port = editor::UiFrameCommandPort,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = editor::UiFramePortContractVersion,
            .CommandFormatVersion = editor::UiFramePortFormatVersion,
            .ContractHash = editor::UiFramePortContractHash,
            .CommandFormatHash = editor::UiFramePortFormatHash,
            .ConsumerOwner = {context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(context.Ports.Context, &request,
                                  &_connection, &error) == 0)
            throw std::runtime_error(std::string("Editor UI Port connection failed: ") +
                                     error.Code);
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

private:
    WorldCommandSystemHost _host;
    abi::HostPortConnectionIdentity _connection{};
};
#endif

const editor::EditorProjectAuthorApi ProjectAuthorInterface{
    [](void* p,ModuleGenerationOwner owner,editor::ProjectAuthorToken* out)noexcept{return p?static_cast<EditorProjectAuthorControl*>(p)->Create(owner,out):editor::Invalid;},
    [](const void* p,editor::ProjectAuthorSelection* out)noexcept{return p?static_cast<const EditorProjectAuthorControl*>(p)->Selection(out):editor::Invalid;},
    [](void* p,editor::ProjectAuthorToken token,const editor::ProjectAuthorSelection* selection,const editor::FrameInput* frame)noexcept{return p?static_cast<EditorProjectAuthorControl*>(p)->Submit(token,selection,frame):editor::Invalid;},
    [](void* p,editor::ProjectAuthorToken token,editor::ButtonEvent* out)noexcept{return p?static_cast<EditorProjectAuthorControl*>(p)->Pop(token,out):editor::Invalid;},
    [](const void* p,editor::ProjectAuthorToken token,editor::SnapshotInfo* out)noexcept{return p?static_cast<const EditorProjectAuthorControl*>(p)->Describe(token,out):editor::Invalid;},
    [](void* p,editor::ProjectAuthorToken token,const editor::ProjectAuthorSelection* expected,editor::TextInput path)noexcept{return p?static_cast<EditorProjectAuthorControl*>(p)->SelectFile(token,expected,path):editor::Invalid;},
    [](void* p,editor::ProjectAuthorToken token,const editor::AuthorState* state)noexcept{return p?static_cast<EditorProjectAuthorControl*>(p)->SetAuthorState(token,state):editor::Invalid;},
    [](const void* p,editor::ProjectAuthorToken token)noexcept{return p?static_cast<const EditorProjectAuthorControl*>(p)->CanWrite(token):editor::Invalid;},
};

const editor::EditorAuthorControlApi AuthorInterface{
    [](void* instance, const editor::FrameInput* input) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorAuthorControl*>(instance)->Domain().Submit(input)
                        : editor::Invalid;
    },
    [](void* instance, editor::ButtonEvent* event) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorAuthorControl*>(instance)->Domain().PopEvent(event)
                        : editor::Invalid;
    },
    [](void* instance,const editor::AuthorState* state)noexcept{return instance?static_cast<EditorAuthorControl*>(instance)->Domain().SetAuthorState(state):editor::Invalid;},
};

const editor::EditorSnapshotControlApi SnapshotInterface{
    [](void* instance, editor::SnapshotInfo* info) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorSnapshotControl*>(instance)->Domain().Describe(info)
                        : editor::Invalid;
    },
    [](void* instance, editor::WindowSnapshot* windows,
       std::uint32_t windowCapacity, editor::WidgetSnapshot* widgets,
       std::uint32_t widgetCapacity, editor::SnapshotInfo* info) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorSnapshotControl*>(instance)->Domain().Read(
                              windows, windowCapacity, widgets, widgetCapacity,
                              info)
                        : editor::Invalid;
    },
};

const editor::EditorInputControlApi InputInterface{
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitButton(
                              stamp, windowId, widgetId)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitTreeToggle(
                              stamp, windowId, widgetId)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId, editor::Vec3Value value) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitVec3(
                              stamp, windowId, widgetId, value)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       editor::ButtonEvent::Action action) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitWindowAction(
                              stamp, windowId, action)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t targetLow,
       std::uint64_t targetHigh, std::uint32_t operation,
       std::uint32_t axis, editor::Vec3Value value) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitGizmoVec3(
                              stamp, targetLow, targetHigh, operation,
                              axis, value)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId, editor::TextInput value) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitText(
                              stamp, windowId, widgetId, value)
                        : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId, editor::ButtonEvent::Action action) noexcept {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitTreeSceneAction(
            stamp, windowId, widgetId, action) : editor::Invalid;
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       editor::Vec3Value ndc) noexcept {
        return instance ? static_cast<EditorInputControl*>(instance)->Domain().SubmitViewportPick(
            stamp, windowId, ndc) : editor::Invalid;
    },
    [](void* instance,editor::FrameStamp stamp,std::uint64_t window,std::uint64_t widget,const editor::DragPayload* payload) noexcept {
        return instance?static_cast<EditorInputControl*>(instance)->Domain().SubmitDrop(stamp,window,widget,payload):editor::Invalid;
    },
};

#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
const editor::EditorSimulationControlApi SimulationInterface{
    [](void* instance, editor::SimulationTickGate* gate) noexcept
        -> std::uint32_t {
        return instance ? static_cast<EditorSimulationControl*>(instance)->ReadTickGate(gate)
                        : 0;
    },
};
const editor::EditorSimulationRequestApi SimulationRequestInterface{
    [](void* instance, editor::SimulationState* state) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorSimulationRequestControl*>(instance)->ReadSimulationState(state) : 0;
    },
    [](void* instance, editor::SimulationIntent intent, std::uint64_t revision) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorSimulationRequestControl*>(instance)->RequestSimulation(intent, revision) : 0;
    },
};
const editor::EditorSimulationStateApi SimulationStateInterface{
    [](const void* instance, editor::SimulationState* state) noexcept -> std::uint32_t {
        return instance ? static_cast<const EditorSimulationRequestControl*>(instance)->ReadSimulationState(state) : 0;
    },
};
const editor::EditorUiFrameApi UiFrameInterface{
    [](void* instance, WorldHandle world) noexcept -> std::uint32_t {
        return instance ? static_cast<EditorUiFrameControl*>(instance)->SelectWorld(world)
                        : 0;
    },
};
#endif

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
constexpr std::array Ports{
    abi::HostPortDescriptor{
        editor::UiFrameCommandPort,
        {"Editor UI Frame Port", sizeof("Editor UI Frame Port") - 1},
        editor::UiFrameControlType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        editor::UiFramePortContractVersion,
        editor::UiFramePortFormatVersion,
        editor::UiFramePortContractHash,
        editor::UiFramePortFormatHash,
    },
};
constexpr std::array RequiredPorts{
    abi::HostPortRequirementDescriptor{
        window::PresentationPortType,
        {"Window Presentation Port", sizeof("Window Presentation Port") - 1},
        editor::UiFrameControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        window::PresentationContractVersion,
        window::PresentationFormatVersion,
        window::PresentationContractHash,
        window::PresentationFormatHash,
    },
    abi::HostPortRequirementDescriptor{
        editor::UiFrameCommandPort,
        {"Editor UI Frame Port", sizeof("Editor UI Frame Port") - 1},
        editor::SimulationControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        editor::UiFramePortContractVersion,
        editor::UiFramePortFormatVersion,
        editor::UiFramePortContractHash,
        editor::UiFramePortFormatHash,
    },
};
#endif
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<EditorProjectAuthorControl>(
        editor::EditorProjectAuthorApi::TyeControlType,{"Project author widgets",22},
        abi::ObjectScope::Static,abi::ControlAccessRead|abi::ControlAccessWrite,
        editor::EditorProjectAuthorApi::TyeInterfaceVersion,sizeof(editor::EditorProjectAuthorApi),editor::EditorProjectAuthorApi::TyeContractHash,&ProjectAuthorInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorAuthorControl>(
        editor::EditorAuthorControlApi::TyeControlType,
        {"Editor Author Control", sizeof("Editor Author Control") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        editor::EditorAuthorControlApi::TyeInterfaceVersion,
        sizeof(editor::EditorAuthorControlApi),
        editor::EditorAuthorControlApi::TyeContractHash, &AuthorInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorSnapshotControl>(
        editor::EditorSnapshotControlApi::TyeControlType,
        {"Editor Snapshot Control", sizeof("Editor Snapshot Control") - 1},
        abi::ObjectScope::World, abi::ControlAccessRead,
        editor::EditorSnapshotControlApi::TyeInterfaceVersion,
        sizeof(editor::EditorSnapshotControlApi),
        editor::EditorSnapshotControlApi::TyeContractHash, &SnapshotInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorInputControl>(
        editor::EditorInputControlApi::TyeControlType,
        {"Editor Input Control", sizeof("Editor Input Control") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        editor::EditorInputControlApi::TyeInterfaceVersion,
        sizeof(editor::EditorInputControlApi),
        editor::EditorInputControlApi::TyeContractHash, &InputInterface),
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
    abi::MakeHostInjectedTypedControlDescriptor<EditorSimulationRequestControl>(
        editor::EditorSimulationStateApi::TyeControlType,
        {"Editor Simulation State", sizeof("Editor Simulation State") - 1},
        abi::ObjectScope::World, abi::ControlAccessRead,
        editor::EditorSimulationStateApi::TyeInterfaceVersion,
        sizeof(editor::EditorSimulationStateApi),
        editor::EditorSimulationStateApi::TyeContractHash, &SimulationStateInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorSimulationRequestControl>(
        editor::EditorSimulationRequestApi::TyeControlType,
        {"Editor Simulation Requests", sizeof("Editor Simulation Requests") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        editor::EditorSimulationRequestApi::TyeInterfaceVersion,
        sizeof(editor::EditorSimulationRequestApi),
        editor::EditorSimulationRequestApi::TyeContractHash, &SimulationRequestInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorSimulationControl>(
        editor::EditorSimulationControlApi::TyeControlType,
        {"Editor Simulation Gate", sizeof("Editor Simulation Gate") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        editor::EditorSimulationControlApi::TyeInterfaceVersion,
        sizeof(editor::EditorSimulationControlApi),
        editor::EditorSimulationControlApi::TyeContractHash,
        &SimulationInterface),
    abi::MakeHostInjectedTypedControlDescriptor<EditorUiFrameControl>(
        editor::EditorUiFrameApi::TyeControlType,
        {"Editor Static UI Frame", sizeof("Editor Static UI Frame") - 1},
        abi::ObjectScope::Static, abi::ControlAccessWrite,
        editor::EditorUiFrameApi::TyeInterfaceVersion,
        sizeof(editor::EditorUiFrameApi),
        editor::EditorUiFrameApi::TyeContractHash,
        &UiFrameInterface),
#endif
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
const std::array Capabilities{
    abi::CapabilityDescriptor{editor::SceneProbeSetApi::Id,{"Scene probe set",15},1,
        sizeof(editor::SceneProbeSetApi),editor::SceneProbeSetApi::Contract,&ProbeSetProvider},
    abi::CapabilityDescriptor{editor::SceneProbeApi::Id,{"Scene probe",11},1,
        sizeof(editor::SceneProbeApi),editor::SceneProbeApi::Contract,&ProbeProvider},
    abi::CapabilityDescriptor{editor::SceneChannelsApi::Id,{"Scene channels",14},1,
        sizeof(editor::SceneChannelsApi),editor::SceneChannelsApi::Contract,&ChannelProvider},
    abi::CapabilityDescriptor{editor::PassAuthorApi::Id,{"Pass author",11},1,
        sizeof(editor::PassAuthorApi),editor::PassAuthorApi::Contract,&PassProvider},
    abi::CapabilityDescriptor{editor::EditorPlaybackHostApi::TyeCapabilityId,{"Editor playback host",20},editor::EditorPlaybackHostApi::TyeCapabilityVersion,
        sizeof(editor::EditorPlaybackHostApi),editor::EditorPlaybackHostApi::TyeCapabilityContractHash,&PlaybackProvider},
    abi::CapabilityDescriptor{
        editor::EditorDirectoryPanelApi::TyeCapabilityId,
        {"Editor directory panel", sizeof("Editor directory panel") - 1},
        editor::EditorDirectoryPanelApi::TyeCapabilityVersion,
        sizeof(editor::EditorDirectoryPanelApi),
        editor::EditorDirectoryPanelApi::TyeCapabilityContractHash,
        &DirectoryPanelProvider,
    },
    abi::CapabilityDescriptor{
        editor::EditorProjectBuildPanelApi::TyeCapabilityId,
        {"Editor project build panel", sizeof("Editor project build panel") - 1},
        editor::EditorProjectBuildPanelApi::TyeCapabilityVersion,
        sizeof(editor::EditorProjectBuildPanelApi),
        editor::EditorProjectBuildPanelApi::TyeCapabilityContractHash,
        &ProjectBuildPanelProvider,
    },
    abi::CapabilityDescriptor{
        editor::EditorConsolePanelApi::TyeCapabilityId,
        {"Editor console panel", sizeof("Editor console panel") - 1},
        editor::EditorConsolePanelApi::TyeCapabilityVersion,
        sizeof(editor::EditorConsolePanelApi),
        editor::EditorConsolePanelApi::TyeCapabilityContractHash,
        &ConsolePanelProvider,
    },
};
#else
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
#endif

#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
constexpr TyeLocationSourceDeclarationV1 LocationSourceDeclaration{
    sizeof(TyeLocationSourceDeclarationV1), 1,
    TYE_LOCATION_SOURCE_DECLARATION_HASH,
    TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
    1, sizeof(TyeLocationPlanSourceV1),
    TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1),
    1024, 8192, 4, 32,
};
#endif

const auto Descriptor = [] {
    auto result = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"tye.editor", sizeof("tye.editor") - 1},
        {"Editor", sizeof("Editor") - 1},
        {"0.1.0", sizeof("0.1.0") - 1},
        Dependencies, HostServices, DataTypes, Controls,
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        Ports, RequiredPorts,
#endif
        Launchers, ResourceLoaders, Capabilities);
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
    result.LocationSourceDeclaration = &LocationSourceDeclaration;
#endif
    return result;
}();

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

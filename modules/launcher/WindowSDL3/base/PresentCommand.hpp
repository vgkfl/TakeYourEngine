#ifndef TYE_WINDOW_SDL3_PRESENT_COMMAND_HPP
#define TYE_WINDOW_SDL3_PRESENT_COMMAND_HPP

#include "FrameTimingProbe.hpp"
#include "ScriptedInputTestHook.hpp"
#include "WindowService.hpp"

#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace tye::window {

static_assert(GameViewIdentity == render::DefaultViewIdentity);
static_assert(std::is_trivially_copyable_v<render::RenderDispatchToken>);
static_assert(sizeof(render::RenderDispatchToken) <= 64);

struct QueuePresentCommand final {
    explicit QueuePresentCommand(std::weak_ptr<WindowService> service)
        : Service(std::move(service)) {}

    std::weak_ptr<WindowService> Service;
    ControlBinding<WindowControlApi> Window;
    ControlBinding<render::RenderControlApi> Render;

    Result<void> Bind(CommandBindContext& context) {
        SkipForMeasurement = FrameTimingProbe::LogicOnlyRequested();
        auto& world = context.Get<WorldContext>();
        auto window = context.Write(world.Get<WindowControlApi>());
        auto render = context.Read(world.Get<render::RenderControlApi>());
        if (!window) return Result<void>::Failure(window.GetError());
        Window = std::move(window).Value();
        if (!render) {
            if (render.GetError().Code() != "control.provider_unavailable")
                return Result<void>::Failure(render.GetError());
            HasRender = false;
        } else {
            Render = std::move(render).Value();
            HasRender = true;
        }
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        if (!HasRender || SkipForMeasurement) return CommandResult::Success();
        auto window = context.Write(Window);
        auto render = context.Read(Render);
        if (!window || !render) {
            const auto& error = !window ? window.GetError() : render.GetError();
            return CommandResult::Fatal(error.Code(), error.Message());
        }
        auto lease = std::move(window).Value();
        auto renderLease = std::move(render).Value();
        const auto& api = lease.Api();
        const auto& renderApi = renderLease.Api();
        PresentationTarget target{};
        if (!api.ReadInput || !api.ReadPresentationTarget || !api.QueuePresentation ||
            !renderApi.ReadDispatchToken)
            return CommandResult::Fatal("window.sdl3.presentation_contract_invalid",
                                        "The World request contract is incomplete.");
        auto service = Service.lock();
        if (!service)
            return CommandResult::Fatal("window.sdl3.service_unavailable",
                                        "The Static window service is unavailable.");
        // Runtime activation does not grant ownership of the selected window route.
        InputSnapshot input{};
        if (!api.ReadInput(lease.Instance(), &input))
            return CommandResult::Success();
        if (service->IsUiAttached()) {
            if (!api.OpenEmbeddedView ||
                !api.OpenEmbeddedView(lease.Instance(), GameViewIdentity))
                return CommandResult::Fatal("window.sdl3.embedded_game_open_failed",
                    "The World could not request its embedded Game view.");
        }
        if (!api.ReadPresentationTarget(lease.Instance(), &target))
            return CommandResult::Success();
        render::RenderDispatchToken token{};
        if (renderApi.ReadDispatchToken(renderLease.Instance(), &token) != render::Status::Ok)
            return CommandResult::Fatal("window.sdl3.render_token_unavailable",
                                        "The World Render source is unavailable.");
        return api.QueuePresentation(lease.Instance(), GameViewIdentity, 0,
                                     &token, sizeof(token))
            ? CommandResult::Success()
            : CommandResult::Fatal("window.sdl3.presentation_queue_failed",
                                   "The World request was rejected.");
    }
    bool HasRender = false;
    bool SkipForMeasurement = false;
};

struct StaticPresentCommand final {
    explicit StaticPresentCommand(std::shared_ptr<WindowService> window)
        : Service(std::move(window)) {}

    Result<void> Bind(CommandBindContext& context) {
        auto& statics = context.Get<StaticContext>();
        auto dispatch = context.Write(statics.Get<render::RenderDispatchApi>());
        if (!dispatch && dispatch.GetError().Code() != "control.provider_unavailable")
            return Result<void>::Failure(dispatch.GetError());
        try {
            HasDispatch = static_cast<bool>(dispatch);
            if (HasDispatch) Dispatch = std::move(dispatch).Value();
            Timing = FrameTimingProbe::Create();
            Trace("bind", 0);
        } catch (...) {
            return Result<void>::Failure("window.sdl3.static_present_bind_failed",
                                         "Cannot bind Static presentation state.");
        }
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        ++Epochs;
        const auto batch = Service->TakePresentations();
        Trace("run", batch.Count);
        if (Timing && Timing->IsLogicOnly()) {
            if (batch.Count)
                return CommandResult::Fatal("window.sdl3.logic_measurement_presented",
                    "Logic-only measurement received a presentation request.");
            const auto begin = FrameTimingProbe::Now();
            PresentationTarget target{};
            if (!Service->ReadActiveTarget(target) || !target.Visible ||
                target.DrawableWidth <= 0 || target.DrawableHeight <= 0)
                return CommandResult::Success();
            if (!Timing->Record({Epochs, 0, target.Sequence, 0,
                    static_cast<std::uint32_t>(target.DrawableWidth),
                    static_cast<std::uint32_t>(target.DrawableHeight), 0, 0, 0,
                    begin, FrameTimingProbe::Now()}))
                return CommandResult::Fatal("window.sdl3.frame_timing_failed",
                    "The logic-only timing probe exhausted capacity.");
            return CommandResult::Success();
        }
        if (!HasDispatch)
            return batch.Count == 0 ? CommandResult::Success()
                : CommandResult::Fatal("window.sdl3.render_dispatch_unavailable",
                                       "A World submitted a Render request without Static dispatch.");
        auto dispatch = context.Write(Dispatch);
        if (!dispatch)
            return CommandResult::Fatal(dispatch.GetError().Code(),
                                        dispatch.GetError().Message());
        auto lease = std::move(dispatch).Value();
        const auto& api = lease.Api();
        if (!api.PresentPrepared || !api.DrainPresentation)
            return CommandResult::Fatal("window.sdl3.presentation_contract_invalid",
                                        "Render dispatch is unavailable.");
        for (std::uint32_t index = 0; index < batch.Count; ++index) {
            const auto& request = batch.Requests[index];
            render::RenderDispatchToken token{};
            if (request.SourceBytes != sizeof(token))
                return CommandResult::Fatal("window.sdl3.render_token_invalid",
                                            "The request has no complete Render source.");
            std::memcpy(&token, request.Source.data(), sizeof(token));
            if (!token.IsValid() || token.Id.World.Index != request.Owner.Index ||
                token.Id.World.Generation != request.Owner.Generation)
                return CommandResult::Fatal("window.sdl3.render_token_foreign",
                                            "The Render source belongs to another World.");
            if (request.Action == PresentationAction::Close) {
                if (api.DrainPresentation(lease.Instance(), token) != render::Status::Ok ||
                    !Service->CloseView(request.Owner, request.ViewIdentity))
                    return CommandResult::Fatal("window.sdl3.presentation_close_failed",
                                                "The view could not retire.");
                continue;
            }
            auto result = PresentOne(request, token, api, lease.Instance());
            if (!result.Succeeded) return result;
        }
        return CommandResult::Success();
    }

    CommandResult PresentOne(const PresentationRequest& request,
                             render::RenderDispatchToken token,
                             const render::RenderDispatchApi& renderApi,
                             void* renderInstance) noexcept {
        const bool game = request.ViewIdentity == GameViewIdentity;
        const auto frameBegin = game && Timing ? FrameTimingProbe::Now() : 0;
        InputSnapshot input{};
        if (!Service->ReadView(request.Owner, request.ViewIdentity, input))
            return request.DeferredSurface ? CommandResult::Success()
                : CommandResult::Fatal("window.sdl3.presentation_input_missing",
                                       "The submitted view has no input route.");
        if (input.QuitRequested)
            return renderApi.DrainPresentation(renderInstance, token) == render::Status::Ok
                ? CommandResult::Success()
                : CommandResult::Fatal("window.sdl3.presentation_drain_failed",
                                       "Render could not drain the closing view.");

        PresentationTarget target{};
        if (!Service->ReadViewTarget(request.Owner, request.ViewIdentity, target))
            return request.DeferredSurface ? CommandResult::Success()
                : CommandResult::Fatal("window.sdl3.presentation_target_missing",
                                       "The submitted view has no live target.");
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_PRESENT_ADMISSION_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "target %llu %llu %llu %u %d %d\n",
                    static_cast<unsigned long long>(Epochs),
                    static_cast<unsigned long long>(request.ViewIdentity),
                    static_cast<unsigned long long>(target.Sequence),
                    target.Visible, target.DrawableWidth, target.DrawableHeight);
                std::fclose(trace);
            }
        }
        if (!target.Visible || target.DrawableWidth <= 0 || target.DrawableHeight <= 0)
            return CommandResult::Success();
        if (request.DeferredSurface && request.DeferredSurface != target.SurfaceIdentity)
            return CommandResult::Success();
        if (target.Platform != SurfacePlatform::MacOS || !target.NativeSurface ||
            target.WindowId == 0 || target.SurfaceIdentity == 0 ||
            target.Sequence == 0)
            return CommandResult::Fatal("window.sdl3.presentation_target_invalid",
                                        "The submitted view has no valid target.");

        // Only passive embedded views share this budget. A surface replacement,
        // resize or focus change must be visible immediately. Preserve the newest
        // request even for views published once (e.g. on a property edit).
        BackgroundRefresh* refresh = nullptr;
        bool deferIfFull = false;
        if (request.Background) {
            const auto now = FrameTimingProbe::Now();
            auto slot = std::find_if(Background.begin(), Background.end(),
                [&](const auto& item) { return item.Surface == target.SurfaceIdentity; });
            if (slot == Background.end())
                slot = std::min_element(Background.begin(), Background.end(),
                    [](const auto& a, const auto& b) { return a.Due < b.Due; });
            refresh = &*slot;
            if (refresh->Surface != target.SurfaceIdentity ||
                refresh->Width != target.DrawableWidth || refresh->Height != target.DrawableHeight)
                *refresh = {target.SurfaceIdentity, now, target.DrawableWidth, target.DrawableHeight};
            if (now < refresh->Due) {
                Service->DeferPresentation(request, target.SurfaceIdentity);
                return CommandResult::Success();
            }
            // A continuously busy foreground can claim every free slot. Keep
            // the original deadline on retries, then wait for one normal slot.
            deferIfFull = now - refresh->Due < BackgroundGraceNs;
        }
        if (game && Timing && Timing->SkipsPresentation()) {
            ++Presented;
            if (!Timing->Record({Presented, 0, target.Sequence, 0,
                    static_cast<std::uint32_t>(target.DrawableWidth),
                    static_cast<std::uint32_t>(target.DrawableHeight), 0, 0, 0,
                    frameBegin, FrameTimingProbe::Now()}))
                return CommandResult::Fatal("window.sdl3.frame_timing_failed",
                                            "The timing probe exhausted capacity.");
            return CommandResult::Success();
        }
        if (game && Timing && Timing->CoalescesPresentation() &&
            frameBegin < NextPresentationNs) {
            if (!Timing->Record({Epochs, 0, target.Sequence, 0,
                    static_cast<std::uint32_t>(target.DrawableWidth),
                    static_cast<std::uint32_t>(target.DrawableHeight), 0, 0, 0,
                    frameBegin, FrameTimingProbe::Now()}))
                return CommandResult::Fatal("window.sdl3.frame_timing_failed",
                                            "The coalesced timing probe failed.");
            return CommandResult::Success();
        }

        const render::Surface surface{
            .Kind = render::TargetKind::MacOSLayer,
            .NativeSurface = target.NativeSurface,
            .Identity = target.SurfaceIdentity,
            .Version = target.Sequence,
            .Width = static_cast<std::uint32_t>(target.DrawableWidth),
            .Height = static_cast<std::uint32_t>(target.DrawableHeight),
        };
        render::Presentation presentation{};
        render::Status status = render::Status::Invalid;
        if (deferIfFull) {
            render::DeferredPresentationSurface requestSurface{surface};
            requestSurface.Target.StructSize = sizeof(requestSurface);
            status = renderApi.PresentPrepared(renderInstance, token,
                &requestSurface.Target, request.ViewIdentity, &presentation);
        }
        if (status == render::Status::Invalid)
            status = renderApi.PresentPrepared(renderInstance, token,
                &surface, request.ViewIdentity, &presentation);
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_PRESENT_ADMISSION_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "admit %llu %llu %llu %u %llu\n",
                    static_cast<unsigned long long>(Epochs),
                    static_cast<unsigned long long>(request.ViewIdentity),
                    static_cast<unsigned long long>(token.Snapshot),
                    static_cast<unsigned>(status),
                    static_cast<unsigned long long>(presentation.Snapshot));
                std::fclose(trace);
            }
        }
        if (status == render::Status::Deferred && request.Background) {
            Service->DeferPresentation(request, target.SurfaceIdentity);
            return CommandResult::Success();
        }
        if (status == render::Status::NotFound) return CommandResult::Success();
        if (status != render::Status::Ok)
            return CommandResult::Fatal("window.sdl3.presentation_failed",
                                        "Render could not admit the prepared frame.");
        if (refresh)
            *refresh = {target.SurfaceIdentity, FrameTimingProbe::Now() + BackgroundIntervalNs,
                        target.DrawableWidth, target.DrawableHeight};
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_EMBEDDED_VIEW_TRACE")) {
            if (target.SurfaceIdentity & (std::uint64_t{1} << 63)) {
                auto* trace = std::fopen(path, "a");
                if (!trace)
                    return CommandResult::Fatal("window.sdl3.embedded_trace_open_failed",
                                                "Cannot open the embedded view trace.");
                const auto written = std::fprintf(trace, "%llu %llu %llu %llu %llu %u %u\n",
                    static_cast<unsigned long long>(Epochs),
                    static_cast<unsigned long long>(request.ViewIdentity),
                    static_cast<unsigned long long>(target.WindowId),
                    static_cast<unsigned long long>(target.SurfaceIdentity),
                    static_cast<unsigned long long>(presentation.Snapshot),
                    surface.Width, surface.Height);
                const auto closed = std::fclose(trace);
                if (written < 0 || closed != 0)
                    return CommandResult::Fatal("window.sdl3.embedded_trace_write_failed",
                                                "Cannot write the embedded view trace.");
            }
        }

        if (!game) {
            if (const auto* path = std::getenv("TYE_TEST_STAGE2_WORLD_VIEW_TRACE")) {
                auto* trace = std::fopen(path, "a");
                if (!trace) return CommandResult::Fatal("window.sdl3.world_trace_open_failed",
                                                 "Cannot open the World presentation trace.");
                const auto written = std::fprintf(trace, "%llu %llu %llu %u %u\n",
                    static_cast<unsigned long long>(presentation.Snapshot),
                    static_cast<unsigned long long>(presentation.Accepted.Sequence),
                    static_cast<unsigned long long>(target.WindowId),
                    surface.Width, surface.Height);
                const auto closed = std::fclose(trace);
                if (written < 0 || closed != 0)
                    return CommandResult::Fatal("window.sdl3.world_trace_write_failed",
                                                "Cannot write the World trace.");
            }
            // Native integration input must still run with the default single
            // World viewport. When Game is visible its existing clock owns it.
            PresentationTarget gameTarget{};
            if(Service->IsUiAttached() &&
                (!Service->ReadViewTarget(request.Owner,GameViewIdentity,gameTarget)||!gameTarget.Visible) &&
                !PushScriptedInputForTest(Epochs,target.WindowId))
                return CommandResult::Fatal("window.sdl3.scripted_input_push_failed",
                    "Could not queue scripted SDL input.");
            return CommandResult::Success();
        }

        ++Presented;
        if (Timing && Timing->CoalescesPresentation())
            NextPresentationNs = frameBegin + 16'666'667;
        if (Timing && !Timing->Record({Timing->CoalescesPresentation() ? Epochs : Presented,
                presentation.Accepted.Sequence, target.Sequence, presentation.Snapshot,
                surface.Width, surface.Height, presentation.EncodedDrawCalls,
                presentation.EncodedInstances, presentation.InFlight,
                frameBegin, FrameTimingProbe::Now()}))
            return CommandResult::Fatal("window.sdl3.frame_timing_failed",
                                        "The timing probe exhausted capacity.");
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_PRESENT_TRACE")) {
            auto* trace = std::fopen(path, "a");
            if (!trace) return CommandResult::Fatal("window.sdl3.present_trace_open_failed",
                                              "Cannot open the presentation trace.");
            const auto written = std::fprintf(trace, "%llu %llu %llu %d %d %llu\n",
                static_cast<unsigned long long>(Presented),
                static_cast<unsigned long long>(presentation.Accepted.Sequence),
                static_cast<unsigned long long>(target.Sequence),
                target.DrawableWidth, target.DrawableHeight,
                static_cast<unsigned long long>(presentation.Snapshot));
            const auto closed = std::fclose(trace);
            if (written < 0 || closed != 0)
                return CommandResult::Fatal("window.sdl3.present_trace_write_failed",
                                            "Cannot write the presentation trace.");
        }
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_GAME_WINDOW_TRACE")) {
            auto* trace = std::fopen(path, "a");
            if (!trace) return CommandResult::Fatal("window.sdl3.window_trace_open_failed",
                                              "Cannot open the Game window trace.");
            const auto written = std::fprintf(trace, "%llu %llu %llu\n",
                static_cast<unsigned long long>(Presented),
                static_cast<unsigned long long>(target.WindowId),
                static_cast<unsigned long long>(target.Sequence));
            const auto closed = std::fclose(trace);
            if (written < 0 || closed != 0)
                return CommandResult::Fatal("window.sdl3.window_trace_write_failed",
                                            "Cannot write the Game trace.");
        }
        if (!PushScriptedInputForTest(Presented, target.WindowId))
            return CommandResult::Fatal("window.sdl3.scripted_input_push_failed",
                                        "Could not queue scripted SDL input.");
        return CommandResult::Success();
    }

    std::shared_ptr<WindowService> Service;
    ControlBinding<render::RenderDispatchApi> Dispatch;
    bool HasDispatch = false;
    std::shared_ptr<FrameTimingProbe> Timing;
    std::uint64_t Epochs = 0;
    std::uint64_t Presented = 0;
    std::uint64_t NextPresentationNs = 0;
    static constexpr std::uint64_t BackgroundIntervalNs = 100'000'000;
    static constexpr std::uint64_t BackgroundGraceNs = 50'000'000;
    struct BackgroundRefresh {
        std::uint64_t Surface = 0, Due = 0;
        int Width = 0, Height = 0;
    };
    std::array<BackgroundRefresh, MaxAdditionalWindows + MaxUiViewports + 1> Background{};

    void Trace(const char* phase, std::uint32_t requests) const noexcept {
        const auto* path = std::getenv("TYE_TEST_STAGE2_STATIC_PRESENT_TRACE");
        if (!path) return;
        auto* file = std::fopen(path, "a");
        if (!file) return;
        std::fprintf(file, "%s %llu %u %zu\n", phase,
            static_cast<unsigned long long>(Epochs), requests,
            static_cast<std::size_t>(Dispatch.IsValid() ? 1 : 0));
        std::fclose(file);
    }
};

}  // namespace tye::window

#endif

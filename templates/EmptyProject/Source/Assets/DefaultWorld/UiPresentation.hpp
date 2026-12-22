#pragma once
#include <Ui/include/Support/tye/ui/EcsUiRuntime.hpp>
#include <Ui/include/Support/tye/ui/WindowInput.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <cstdio>

namespace workspace {
struct UiPresentation final {
    tye::ui::ecs_ui::Runtime Runtime;
    std::uint64_t InputCursor=0;
    bool Focused=false;
    void Tick(tye::CommandRunContext& context,
              const tye::ui::GameUiControlApi& ui,void* uw,
              const tye::window::WindowPointerApi& input,void* iw,
              const tye::render::RenderControlApi& render,void* rw,
              const tye::window::PresentationTarget& target,double dt) {
        using namespace tye;
        std::array<window::WindowUiEvent,window::MaxUiEvents> events{};
        window::PointerBatchInfo batch{};std::uint32_t focused=0;
        const auto status=input.ReadGameUiEvents(iw,InputCursor,events.data(),events.size(),&batch,&focused);
        if(status==window::PointerReadResult::Inactive)return;
        std::vector<ui::UiInput> inputs;
        if(status==window::PointerReadResult::Overrun || (Focused && !focused))
            inputs.push_back({ui::UiInputKind::FocusLost});
        else if(status!=window::PointerReadResult::Ok)throw std::runtime_error("Game UI event stream unavailable");
        const auto viewport=ui::FitWindowUiViewport(target.DrawableWidth,target.DrawableHeight,
                                                    batch.ViewportWidth,batch.ViewportHeight);
        const auto sx=viewport.InputScaleX,sy=viewport.InputScaleY;
        if(status==window::PointerReadResult::Ok)for(std::uint32_t i=0;i<batch.EventCount;++i) {
            ui::UiInput value;
            if(ui::ConvertWindowInput(events[i],sx,sy,value)) {
                // A down/up can arrive without an intervening motion event.
                if(events[i].Kind==window::UiEventKind::MouseDown || events[i].Kind==window::UiEventKind::MouseUp)
                    inputs.push_back({ui::UiInputKind::Move,events[i].X*sx,events[i].Y*sy});
                inputs.push_back(value);
            }
        }
        InputCursor=batch.LatestSequence;Focused=focused!=0;
        ui::UiUpdate update;update.Width=target.DrawableWidth;update.Height=target.DrawableHeight;
        update.DpRatio=viewport.DpRatio;update.ElapsedSeconds=dt;update.Inputs=inputs.data();update.InputCount=static_cast<std::uint32_t>(inputs.size());
        try {
            Runtime.Step(context,ui,uw,update,render,rw,window::GameViewIdentity);
            input.SetGameTextInput(iw,Runtime.Frame.TextInput && focused);
        } catch(const std::exception& error) {
            if(Runtime.Diagnostic!=error.what())std::fprintf(stderr,"UI authoring: %s\n",error.what());
            Runtime.Diagnostic=error.what();input.SetGameTextInput(iw,0);
        }
    }
};
} // namespace workspace

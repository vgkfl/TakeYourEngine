#include <Editor/base/EditorWorld.hpp>
#include <stdexcept>

int main(){
    using namespace tye::editor;
    const tye::ModuleGenerationOwner producer{{7,2},4};
    World domain({},producer,AuthorScope::Project);
    WindowInput window;window.Id=1;window.Title={"Content",7};window.Layout=WindowLayout::Inspector;
    WidgetInput widget;widget.WindowId=1;widget.Id=10;widget.Kind=TextField;widget.Content={"Name",4};widget.Value={"Before",6};
    FrameInput frame{&window,1,&widget,1,{}};
    if(domain.Submit(&frame)!=Ok)throw std::runtime_error("Static widget frame was rejected");
    SnapshotInfo info;if(domain.Describe(&info)!=Ok || info.Stamp.World.IsValid() || info.Stamp.Owner!=producer)
        throw std::runtime_error("Project author invented a runtime World or lost producer identity");
    if(domain.SubmitText(info.Stamp,1,10,{"After",5})!=Ok)throw std::runtime_error("Static field input rejected");
    ButtonEvent event;if(domain.PopEvent(&event)!=Ok || event.Stamp!=info.Stamp || event.Kind!=ButtonEvent::Action::EditText)
        throw std::runtime_error("Static field event lost its exact copied frame identity");
    const auto before=info.Stamp;
    window.Content=WindowContentKind::Viewport;window.ViewIdentity=1;
    if(domain.Submit(&frame)!=Invalid)throw std::runtime_error("Static author accepted a World/Game viewport");
    window.Content=WindowContentKind::Widgets;window.ViewIdentity=0;frame.Gizmo.Enabled=true;
    if(domain.Submit(&frame)!=Invalid)throw std::runtime_error("Static author accepted simulation Gizmo input");
    if(domain.Describe(&info)!=Ok || info.Stamp!=before)throw std::runtime_error("Rejected Static frame changed accepted state");
    AuthorState state;state.Unsaved=1;
    if(domain.SetAuthorState(&state)!=Ok || !domain.ReadAuthorState().Unsaved)throw std::runtime_error("Author unsaved status was not copied");
    state.Pending=2;if(domain.SetAuthorState(&state)!=Invalid || !domain.ReadAuthorState().Unsaved)throw std::runtime_error("Rejected author status replaced accepted state");
    state.Pending=0;state.StructSize=4;if(domain.SetAuthorState(&state)!=Invalid)throw std::runtime_error("Short author status was read");
    domain.Reset();if(domain.ReadAuthorState().Unsaved || domain.ReadAuthorState().Pending)throw std::runtime_error("Retired author scope retained modified status");
    return 0;
}

#pragma once
#include <Input/include/Interface/tye/input/InputControlApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <cmath>
namespace tye::input {
inline constexpr TypeId CaptureCommandPort=MakeTypeId("tye.input.command.capture");
}
namespace tye::input_window {
inline bool Convert(const window::InputSnapshot& source,input::SourceFrame& output)noexcept {
    if(source.StructSize<sizeof(source) || !std::isfinite(source.MouseDeltaX) || !std::isfinite(source.MouseDeltaY) ||
        !std::isfinite(source.MouseTotalX) || !std::isfinite(source.MouseTotalY))return false;
    input::SourceFrame result;result.Sequence=source.Sequence;
    const int x=bool(source.Keys&window::KeyRight)-bool(source.Keys&window::KeyLeft);
    const int y=bool(source.Keys&window::KeyForward)-bool(source.Keys&window::KeyBackward);
    const float scale=x&&y?.7071067811865475f:1.f;
    result.MoveX=x*scale;result.MoveY=y*scale;result.Run=bool(source.Keys&window::KeyRun);
    result.Quit=source.QuitRequested || (source.Keys&window::KeyEscape);
    result.LookTotalX=source.MouseTotalX;result.LookTotalY=source.MouseTotalY;
    output=result;return true;
}
template<class Domain> bool Capture(Domain& domain,const window::InputSnapshot* snapshot)noexcept {
    if(!snapshot)return domain.Capture(nullptr);
    input::SourceFrame value;if(!Convert(*snapshot,value))return false;
    return domain.Capture(&value);
}
}

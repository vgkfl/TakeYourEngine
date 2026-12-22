#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Ui/include/Support/tye/ui/EcsUiRuntime.hpp>
#include <Ui/include/Support/tye/ui/WindowInput.hpp>
#include <type_traits>

static_assert(std::is_standard_layout_v<tye::ui::GameUiControlApi>);
static_assert(std::is_standard_layout_v<tye::ui::DocumentDesc>);
static_assert(std::is_standard_layout_v<tye::render::UiDrawData>);
static_assert(sizeof(tye::render::UiVertex)==20);
static_assert(tye::render::RenderControlApi::TyeInterfaceVersion==31);
int main() {
    tye::ui::GameUiControlApi ui;
    tye::render::RenderControlApi render;
    using T=tye::ui::components::UiText;
    using D=tye::ui::components::UiDefinition<T>;
    T text,decoded;std::vector<std::uint8_t> bytes;
    return ui.Load || render.PublishUi || !D::Encode(text,bytes) || !D::Decode(bytes,decoded) ||
        std::strcmp(text.Value,decoded.Value) || tye::ui::components::UiSchemas.size()!=11 ||
        tye::ui::GameUiControlApi::TyeInterfaceVersion!=2 || tye::window::WindowPointerApi::TyeInterfaceVersion!=2;
}

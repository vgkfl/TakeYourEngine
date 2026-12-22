#ifndef TYE_EDITOR_VALUE_HPP
#define TYE_EDITOR_VALUE_HPP

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <ModuleSdk/include/Support/tye/common/NumberParsing.hpp>

#include <charconv>
#include <cmath>
#include <string_view>
#include <type_traits>

namespace tye::editor {

inline bool IsTypedValue(WidgetKind kind) noexcept {
    return kind >= FloatField && kind <= VectorField;
}

inline bool IsTextEditable(WidgetKind kind) noexcept {
    return kind == TextField || IsTypedValue(kind);
}

// Copied text is the transport; types come from the author's field schema.
// Unsigned values never pass through a floating-point representation.
struct EditorValue final {
    float Floats[3]{};
    std::uint32_t Unsigned32 = 0;
    std::uint64_t Unsigned64 = 0;
    bool Boolean = false;
};

inline bool ParseEditorValue(WidgetKind kind, std::string_view text,
                             EditorValue& output) noexcept {
    EditorValue candidate{};
    const auto number = [](std::string_view input, auto& value) {
        if (input.empty()) return false;
        using Value = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::is_floating_point_v<Value>)
            return tye::common::ParseFloating(input, value);
        else {
            const auto result = std::from_chars(input.data(),
                input.data() + input.size(), value);
            return result.ec == std::errc{} && result.ptr == input.data() + input.size();
        }
    };
    switch (kind) {
    case FloatField:
        if (!number(text, candidate.Floats[0]) ||
            !std::isfinite(candidate.Floats[0])) return false;
        break;
    case UInt32Field:
        if (!number(text, candidate.Unsigned32)) return false;
        break;
    case UInt64Field:
        if (!number(text, candidate.Unsigned64)) return false;
        break;
    case BooleanField:
        if (text != "Yes" && text != "No" && text != "1" && text != "0") return false;
        candidate.Boolean = text == "Yes" || text == "1";
        break;
    case VectorField:
        for (int axis = 0; axis < 3; ++axis) {
            const auto comma = text.find(',');
            auto part = text.substr(0, comma);
            while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
            while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
            if (!number(part, candidate.Floats[axis]) ||
                !std::isfinite(candidate.Floats[axis])) return false;
            if (axis < 2) {
                if (comma == std::string_view::npos) return false;
                text.remove_prefix(comma + 1);
            } else if (comma != std::string_view::npos) return false;
        }
        break;
    default: return false;
    }
    output = candidate;
    return true;
}

inline bool ValidPreviewOrientation(const WidgetPreview& preview) noexcept {
    double length=0;
    for(float v:preview.Orientation){if(!std::isfinite(v))return false;length+=double(v)*v;}
    return std::abs(length-1.0)<1e-4;
}

inline bool ValidWidgetVisual(WidgetKind kind, WidgetVisual visual, std::string_view text) noexcept {
    if(static_cast<unsigned>(visual)>static_cast<unsigned>(WidgetVisual::AssetChoice))return false;
    if(visual>=WidgetVisual::MultiSelect)return kind==TextField;
    if(visual==WidgetVisual::EntityName || visual==WidgetVisual::RectPreview)return kind==TextField;
    if(visual==WidgetVisual::Default)return true;
    if(visual==WidgetVisual::ResourceMain || visual==WidgetVisual::ResourceField || visual==WidgetVisual::ResourceCompact)return kind==ResourceReference;
    if(visual==WidgetVisual::Note)return kind==Text || kind==Property;
    if(kind==TextField && visual==WidgetVisual::Select)return true;
    if(kind!=Property)return false;
    if(visual==WidgetVisual::Select)return !text.empty();
    if(visual==WidgetVisual::Boolean)return text=="0" || text=="1";
    const unsigned count=visual==WidgetVisual::Float2?2:visual==WidgetVisual::Float3 || visual==WidgetVisual::LinearRgb || visual==WidgetVisual::LinearRgbBar?3:
        visual==WidgetVisual::Float4 || visual==WidgetVisual::LinearRgba || visual==WidgetVisual::LinearRgbaBar?4:1;
    for(unsigned i=0;i<count;++i){
        const auto comma=text.find(',');auto part=text.substr(0,comma);
        while(!part.empty()&&part.front()==' ')part.remove_prefix(1);
        while(!part.empty()&&part.back()==' ')part.remove_suffix(1);
        float v=0;
        if(part.empty() || !tye::common::ParseFloating(part, v))return false;
        if(i+1<count){if(comma==text.npos)return false;text.remove_prefix(comma+1);}
        else if(comma!=text.npos)return false;
    }
    return true;
}

inline bool ValidRowPresentation(WidgetKind kind, WidgetVisual visual, const WidgetRowPresentation& row) noexcept {
    if(row.Slot>LeadingSlot::Unavailable || !std::isfinite(row.Minimum) || !std::isfinite(row.Maximum))return false;
    if(row.Slot!=LeadingSlot::None && kind!=Property)return false;
    if(row.HasRange)return kind==Property && visual==WidgetVisual::Number && row.Minimum<row.Maximum;
    return row.Minimum==0 && row.Maximum==0;
}

}  // namespace tye::editor
#endif

#pragma once

#include <Editor/include/Support/tye/editor/EditorValue.hpp>

namespace tye::editor {

// Presentation policy, not a second reflection schema. Authors adapt their
// owner-provided types explicitly; numeric enum values and field names are
// never interpreted as type information here.
enum class PropertyValueType {
    Unknown, Boolean, Int32, UInt32, UInt64, Float, Float2, Float3, Float4, Text
};
enum class PropertyPresentation { Default, LinearRgb, LinearRgba, Channel };
struct PropertyControl final {
    WidgetKind Kind = Property;
    WidgetVisual ReadOnlyVisual = WidgetVisual::Default;
    bool Writable = false;
};

constexpr PropertyControl PropertyControlFor(PropertyValueType type,
        PropertyPresentation presentation = PropertyPresentation::Default) noexcept {
    if (presentation != PropertyPresentation::Default) {
        if (presentation == PropertyPresentation::LinearRgb && type == PropertyValueType::Float3)
            return {Property, WidgetVisual::LinearRgb, false};
        if (presentation == PropertyPresentation::LinearRgba && type == PropertyValueType::Float4)
            return {Property, WidgetVisual::LinearRgba, false};
        if (presentation == PropertyPresentation::Channel && type == PropertyValueType::UInt32)
            return {Property, WidgetVisual::Select, false};
        return {}; // An incompatible hint must not reinterpret the storage.
    }
    switch (type) {
    case PropertyValueType::Boolean: return {BooleanField, WidgetVisual::Default, true};
    // The current wire contract has no signed drag field. Keep exact signed
    // text authoring until that contract is extended; do not use UInt32Field.
    case PropertyValueType::Int32: return {TextField, WidgetVisual::Default, true};
    case PropertyValueType::UInt32: return {UInt32Field, WidgetVisual::Default, true};
    case PropertyValueType::UInt64: return {UInt64Field, WidgetVisual::Default, true};
    case PropertyValueType::Float: return {FloatField, WidgetVisual::Number, true};
    case PropertyValueType::Float2: return {Property, WidgetVisual::Float2, false};
    case PropertyValueType::Float3: return {VectorField, WidgetVisual::Float3, true};
    case PropertyValueType::Float4: return {Property, WidgetVisual::Float4, false};
    case PropertyValueType::Text: return {TextField, WidgetVisual::Default, true};
    default: return {};
    }
}

// A malformed/unknown value is still visible, but never becomes an editable
// text fallback. The owner retains write permission, identity and validation.
inline WidgetKind PropertyWidgetForValue(PropertyValueType type, std::string_view text) noexcept {
    const auto control = PropertyControlFor(type);
    if (type == PropertyValueType::Int32) {
        if (text.empty()) return Property;
        std::int32_t value = 0;
        const auto parsed = std::from_chars(text.data(), text.data()+text.size(), value);
        return !text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data()+text.size()
            ? control.Kind : Property;
    }
    if (IsTypedValue(control.Kind)) {
        EditorValue value;
        return ParseEditorValue(control.Kind, text, value) ? control.Kind : Property;
    }
    return control.Kind;
}

inline std::string_view PropertyValueIssue(PropertyValueType type, std::string_view text) noexcept {
    const auto control = PropertyControlFor(type);
    if (control.Kind == Property && control.ReadOnlyVisual == WidgetVisual::Default)
        return "未支持的字段类型";
    if (control.Writable && PropertyWidgetForValue(type, text) == Property)
        return "字段值无效 · 只读显示";
    return {};
}

// Property requires a nonempty display string. Represent absence explicitly;
// this is never an owner value or an editable default.
inline std::string_view PropertyReadOnlyText(std::string_view text) noexcept {
    return text.empty() ? std::string_view("（空值）") : text;
}

} // namespace tye::editor

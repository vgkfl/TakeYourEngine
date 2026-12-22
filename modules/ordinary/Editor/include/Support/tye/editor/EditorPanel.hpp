#pragma once

#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <Editor/include/Support/tye/editor/PropertyControls.hpp>

namespace tye::editor {

// Author-side views compose the existing copied frame. They retain neither
// model pointers nor callbacks; edits still return to the project's owner.
struct EditorTarget final {
    std::uint64_t Low = 0;
    std::uint64_t High = 0;
};

struct EditorFieldOptions final {
    bool Enabled = true;
    std::uint32_t Depth = 0;
    WidgetVisual Visual = WidgetVisual::Default;
    WidgetRowPresentation Row{};
    std::string_view Help;
};

struct EditorTreeItem final {
    std::uint64_t Id = 0;
    std::string_view Label;
    std::string_view Detail;
    std::uint32_t Depth = 0;
    bool Selected = false;
    bool HasChildren = false;
    bool Expanded = true;
    bool Enabled = true;
    EditorTarget Target{};
    std::uint32_t SceneFlags = 0;
    std::uint32_t DragKind = 0;
    std::uint32_t DropKinds = 0;
    EditorTarget Drag{};
    WidgetIcon Icon = WidgetIcon::Cube;
};

struct EditorProperty final {
    std::uint64_t Id = 0;
    std::string_view Label;
    PropertyValueType Type = PropertyValueType::Unknown;
    std::string_view Value;
    EditorFieldOptions Options{};
};

class EditorPanel final {
public:
    explicit EditorPanel(EditorWindowFrame& frame, EditorTarget target = {}) noexcept
        : _frame(frame), _target(target) {}

    bool Label(std::uint64_t id, std::string_view text) {
        return _frame.Add({id, Text, text});
    }
    bool Heading(std::uint64_t id, std::string_view title, std::string_view subtitle = {},
                 WidgetIcon icon = WidgetIcon::Cube, std::string_view detail = {}) {
        EditorWidget widget{id, editor::Heading, title, true, subtitle};
        widget.Icon = icon;
        widget.Help = detail;
        return _frame.Add(widget);
    }
    bool Section(std::uint64_t id, std::string_view title,
                 std::string_view subtitle = {}, WidgetIcon icon = WidgetIcon::Cube,
                 std::uint32_t depth = 0, bool expanded = true) {
        EditorWidget widget{id, editor::Section, title, true, subtitle};
        widget.Icon = icon;
        widget.Depth = depth;
        widget.Expanded = expanded;
        return _frame.Add(widget);
    }
    bool Property(std::uint64_t id, std::string_view label, std::string_view value,
                  EditorFieldOptions options = {}) {
        return FieldWidget(id, editor::Property, label, value, options, {});
    }
    bool TextField(std::uint64_t id, std::string_view label, std::string_view value,
                   EditorFieldOptions options = {}) {
        return FieldWidget(id, editor::TextField, label, value, options, _target);
    }
    // Reuses the existing type/value policy. Unsupported or malformed values
    // stay visible and read-only; no editable string fallback is invented.
    bool ValueField(std::uint64_t id, std::string_view label, PropertyValueType type,
                    std::string_view value, EditorFieldOptions options = {}) {
        const auto kind = PropertyWidgetForValue(type, value);
        if (kind == editor::Property) {
            options.Enabled = false;
            return Property(id, label, PropertyReadOnlyText(value), options);
        }
        return FieldWidget(id, kind, label, value, options, _target);
    }
    bool Properties(std::span<const EditorProperty> properties) {
        for (const auto& property : properties)
            if (!ValueField(property.Id, property.Label, property.Type,
                            property.Value, property.Options)) return false;
        return true;
    }
    bool Vector3Field(std::uint64_t id, std::string_view label, Vec3Value value,
                      bool enabled = true) {
        EditorWidget widget{id, Vec3, label, enabled};
        widget.Numeric = value;
        widget.TargetLow = _target.Low;
        widget.TargetHigh = _target.High;
        return _frame.Add(widget);
    }
    bool Button(std::uint64_t id, std::string_view label, bool enabled = true) {
        return _frame.Add({id, editor::Button, label, enabled});
    }
    bool Toggle(std::uint64_t id, std::string_view label, bool selected,
                bool enabled = true) {
        EditorWidget widget{id, Checkbox, label, enabled};
        widget.Selected = selected;
        widget.TargetLow = _target.Low;
        widget.TargetHigh = _target.High;
        return _frame.Add(widget);
    }
    bool Tab(std::uint64_t id, std::string_view label, bool selected,
             std::uint32_t row = 0, bool enabled = true) {
        EditorWidget widget{id, ToolbarButton, label, enabled};
        widget.Selected = selected;
        widget.Depth = row;
        return _frame.Add(widget);
    }
    bool TreeItem(const EditorTreeItem& item) {
        EditorWidget widget{item.Id, TreeNode, item.Label, item.Enabled, item.Detail};
        widget.Identity = item.Id;
        widget.Icon = item.Icon;
        widget.Depth = item.Depth;
        widget.Selected = item.Selected;
        widget.HasChildren = item.HasChildren;
        widget.Expanded = item.Expanded;
        widget.TargetLow = item.Target.Low;
        widget.TargetHigh = item.Target.High;
        widget.SceneFlags = item.SceneFlags;
        widget.DragKind = item.DragKind;
        widget.DropKinds = item.DropKinds;
        widget.DragLow = item.Drag.Low;
        widget.DragHigh = item.Drag.High;
        return _frame.Add(widget);
    }
    bool Tree(std::span<const EditorTreeItem> items) {
        for (const auto& item : items) if (!TreeItem(item)) return false;
        return true;
    }
    bool ContextAction(std::uint64_t id, std::string_view label,
                       EditorTarget target, bool enabled = true) {
        EditorWidget widget{id, editor::ContextAction, label, enabled};
        widget.TargetLow = target.Low;
        widget.TargetHigh = target.High;
        return _frame.Add(widget);
    }
    bool Footer(std::uint64_t id, std::string_view text) {
        return _frame.Add({id, FooterBar, text});
    }

private:
    bool FieldWidget(std::uint64_t id, WidgetKind kind, std::string_view label,
                     std::string_view value, EditorFieldOptions options, EditorTarget target) {
        EditorWidget widget{id, kind, label, options.Enabled, value};
        widget.Depth = options.Depth;
        widget.Visual = options.Visual;
        widget.Row = options.Row;
        widget.Help = options.Help;
        widget.TargetLow = target.Low;
        widget.TargetHigh = target.High;
        return _frame.Add(widget);
    }

    EditorWindowFrame& _frame;
    EditorTarget _target;
};

} // namespace tye::editor

#include "ProjectEditorScript.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace tye::workbench {
namespace {

std::string Label(std::string_view source) {
    auto size = std::min<std::size_t>(source.size(), editor::MaxTextBytes);
    if (size < source.size())
        while (size && (static_cast<unsigned char>(source[size]) & 0xc0) == 0x80)
            --size;
    std::string result(source.substr(0, size));
    for (auto& byte : result)
        if (byte == '\0') byte = '?';
    return result;
}

editor::TextInput Text(std::string_view value) noexcept {
    return {value.data(), static_cast<std::uint32_t>(value.size())};
}

const char* PhaseLabel(project::abi::ProjectBuildPhase phase) noexcept {
    using Phase = project::abi::ProjectBuildPhase;
    switch (phase) {
    case Phase::Prepared: return "Preparing";
    case Phase::Running: return "Building";
    case Phase::CancelRequested: return "Cancelling";
    case Phase::Succeeded: return "Succeeded";
    case Phase::Failed: return "Failed";
    case Phase::Cancelled: return "Cancelled";
    }
    return "Unknown";
}

}  // namespace

bool ProjectEditorScript::ReadDirectory(std::string_view path) {
    if (!_directoryActions.List) return false;
    const std::string requested(path);
    auto listed = _directoryActions.List(requested);
    _directoryLoaded = true;
    if (!listed) {
        _directoryError = listed.GetError().Message();
        return false;
    }
    if (requested != _currentDirectory) _page = 0;
    _currentDirectory = requested;
    _entries = std::move(listed).Value();
    if (!_entries.empty())
        _page = std::min(_page, (_entries.size() - 1) / 8);
    else _page = 0;
    _directoryError.clear();
    return true;
}

bool ProjectEditorScript::Update(std::string_view projectName) {
    if (!_instance || !_editor.PopEvent || !_editor.SubmitFrame) return false;
    if (_directoryActions.List && !_directoryLoaded) ReadDirectory({});
    editor::ButtonEvent event{};
    std::uint32_t read = editor::Missing;
    while ((read = _editor.PopEvent(_instance, &event)) == editor::Ok) {
        if (event.WindowId != WindowId) continue;
        if (event.WidgetId == BuildButtonId && _model.CanBuild())
            static_cast<void>(_model.Build());
        else if (event.WidgetId == CancelButtonId && _model.CanCancel())
            static_cast<void>(_model.Cancel());
        else if (_directoryActions.List && event.WidgetId == ParentButtonId &&
                 !_currentDirectory.empty())
            ReadDirectory(std::filesystem::path(_currentDirectory)
                .parent_path().generic_string());
        else if (_directoryActions.List && event.WidgetId == RefreshButtonId)
            ReadDirectory(_currentDirectory);
        else if (_directoryActions.List && event.WidgetId == PreviousPageButtonId &&
                 _page > 0)
            --_page;
        else if (_directoryActions.List && event.WidgetId == NextPageButtonId &&
                 (_page + 1) * 8 < _entries.size())
            ++_page;
        else if (_directoryActions.List &&
                 event.WidgetId >= FirstDirectoryButtonId &&
                 event.WidgetId < FirstDirectoryButtonId + 8) {
            const auto index = static_cast<std::size_t>(
                event.WidgetId - FirstDirectoryButtonId) + _page * 8;
            if (index < _entries.size() && _entries[index].Directory)
                ReadDirectory(_entries[index].Path);
        }
    }
    if (read != editor::Missing) return false;
    static_cast<void>(_model.Tick());

    const auto name = Label(projectName.empty() ? "No project" : projectName);
    const auto status = Label(_model.Snapshot()
        ? PhaseLabel(_model.Snapshot()->Phase)
        : (_model.HasPendingBuild() ? "Submitted" :
           (_model.CanBuild() ? "Ready" : "Build unavailable")));
    const auto diagnostic = Label(!_model.ErrorMessage().empty()
        ? std::string_view(_model.ErrorMessage())
        : (_model.Snapshot()
            ? std::string_view(_model.Snapshot()->DiagnosticMessage)
            : std::string_view{}));
    const bool hasDirectory = static_cast<bool>(_directoryActions.List);
    const bool hasPages = hasDirectory && _entries.size() > 8;
    const editor::WindowInput window{WindowId, Text("PROJECT"),
                                     {0, 48, 280,
                                      hasPages ? 644.f : (hasDirectory ? 600.f : 220.f)}};
    std::vector<editor::WidgetInput> widgets{
        {WindowId, 1, editor::Text, Text(name)},
        {WindowId, 2, editor::Text, Text(status)},
        {WindowId, BuildButtonId, editor::Button, Text("Build"),
         _model.CanBuild()},
        {WindowId, CancelButtonId, editor::Button, Text("Cancel build"),
         _model.CanCancel()},
        {WindowId, 5, editor::Text, Text(diagnostic)},
    };
    const auto pathLabel = Label(_currentDirectory.empty()
        ? std::string_view("/") : std::string_view(_currentDirectory));
    const auto directoryError = Label(_directoryError);
    std::array<std::string, 8> entryLabels;
    std::string pageLabel;
    if (hasDirectory) {
        widgets.reserve(20);
        widgets.push_back({WindowId, 8, editor::Text, Text(pathLabel)});
        widgets.push_back({WindowId, ParentButtonId, editor::Button,
            Text("Up"), !_currentDirectory.empty()});
        widgets.push_back({WindowId, RefreshButtonId, editor::Button,
            Text("Refresh")});
        const auto first = _page * entryLabels.size();
        const auto shown = std::min<std::size_t>(
            _entries.size() - first, entryLabels.size());
        for (std::size_t i = 0; i < shown; ++i) {
            const auto& entry = _entries[first + i];
            entryLabels[i] = Label(entry.Name + (entry.Directory ? "/" : ""));
            widgets.push_back({WindowId, FirstDirectoryButtonId + i,
                entry.Directory ? editor::Button : editor::Text,
                Text(entryLabels[i])});
        }
        if (hasPages) {
            pageLabel = std::to_string(_page + 1) + " / " +
                std::to_string((_entries.size() - 1) / 8 + 1);
            widgets.push_back({WindowId, 12, editor::Text, Text(pageLabel)});
            widgets.push_back({WindowId, PreviousPageButtonId, editor::Button,
                Text("Previous"), _page != 0});
            widgets.push_back({WindowId, NextPageButtonId, editor::Button,
                Text("Next"), (_page + 1) * 8 < _entries.size()});
        }
        if (!directoryError.empty())
            widgets.push_back({WindowId, 9, editor::Text, Text(directoryError)});
    }
    const editor::FrameInput frame{&window, 1, widgets.data(),
        static_cast<std::uint32_t>(widgets.size())};
    return _editor.SubmitFrame(_instance, &frame) == editor::Ok;
}

}  // namespace tye::workbench

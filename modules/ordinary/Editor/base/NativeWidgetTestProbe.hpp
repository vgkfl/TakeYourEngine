#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace tye::editor {
// Generic fixture records clipped production hit rectangles, never project data.
// Disabled in normal runs. The frame owner atomically publishes the .tmp file.
inline void TraceUiRectForTest(std::uint64_t window, std::uint64_t id,
                              ImVec2 min, ImVec2 max, const char* content,
                              const char* value = "", bool titleChrome = false) {
    const auto* path = std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS");
    if (!path) return;
    char temporary[4096];
    const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(temporary)) return;
    const auto clip = titleChrome ? ImGui::GetCurrentWindow()->Rect() : ImGui::GetCurrentWindow()->ClipRect;
    if (max.x <= clip.Min.x || min.x >= clip.Max.x ||
        max.y <= clip.Min.y || min.y >= clip.Max.y) return;
    const float x = (std::max(min.x, clip.Min.x) + std::min(max.x, clip.Max.x)) * .5f;
    const float y = (std::max(min.y, clip.Min.y) + std::min(max.y, clip.Max.y)) * .5f;
    if (auto* output = std::fopen(temporary, "a")) {
        std::fprintf(output, "%llu|%llu|%llu|%.2f|%.2f|%s|%s\n",
            static_cast<unsigned long long>(ImGui::GetFrameCount()),
            static_cast<unsigned long long>(window), static_cast<unsigned long long>(id),
            x, y, content, value);
        std::fclose(output);
    }
}
inline void TraceUiItemForTest(std::uint64_t window, std::uint64_t id,
                              const char* content, const char* value = "") {
    if (ImGui::IsItemVisible()) TraceUiRectForTest(window,id,
        ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),content,value);
}
}

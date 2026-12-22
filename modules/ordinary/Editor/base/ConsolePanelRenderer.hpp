#ifndef TYE_EDITOR_CONSOLE_PANEL_RENDERER_HPP
#define TYE_EDITOR_CONSOLE_PANEL_RENDERER_HPP

#include "EditorUiService.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace tye::editor {

class ConsolePanelRenderer final {
public:
    void Draw(UiService& service,
              const std::shared_ptr<const ConsolePanelSnapshot>& snapshot,
              float scale);
    void SelectLatest(const ConsolePanelSnapshot& snapshot) noexcept;
    void Reset() noexcept;

    bool ClearOnPlay() const noexcept { return _clearOnPlay; }
    bool ErrorPause() const noexcept { return _errorPause; }

private:
    struct VisibleRow final {
        std::size_t EventIndex = 0;
        std::uint32_t Count = 1;
    };

    void Rebuild(const ConsolePanelSnapshot& snapshot);

    std::array<char, 256> _search{};
    std::array<char, 64> _command{};
    const char* _commandStatus = nullptr;
    std::vector<VisibleRow> _visible;
    std::uint64_t _cachedRevision = 0;
    std::uint64_t _selectedRevision = 0;
    float _detailHeight = 120.f;
    bool _showInfo = true;
    bool _showWarning = true;
    bool _showError = true;
    bool _collapse = false;
    bool _follow = true;
    bool _clearOnPlay = true;
    bool _errorPause = false;
};

}  // namespace tye::editor

#endif

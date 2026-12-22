#pragma once
#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
#include <memory>

namespace tye::ui {
class GameWorld final {
public:
    GameWorld(WorldHandle, ModuleGenerationOwner);
    ~GameWorld();
    GameWorld(const GameWorld&) = delete;
    GameWorld& operator=(const GameWorld&) = delete;
    GameUiResult Load(const DocumentDesc&, DocumentHandle&) noexcept;
    GameUiResult Close(DocumentHandle) noexcept;
    GameUiResult Update(DocumentHandle, const UiUpdate&) noexcept;
    GameUiResult SetText(DocumentHandle, UiBytes, UiBytes) noexcept;
    GameUiResult SetProperty(DocumentHandle, UiBytes, UiBytes, UiBytes) noexcept;
    GameUiResult SetAttribute(DocumentHandle,UiBytes,UiBytes,UiBytes) noexcept;
    GameUiResult Describe(DocumentHandle, UiFrameInfo&) const noexcept;
    GameUiResult Read(DocumentHandle, std::uint64_t, const UiFrameBuffer&, UiFrameInfo&) const noexcept;
    GameUiResult Actions(DocumentHandle, std::uint64_t, UiAction*, std::uint32_t,
                         std::uint32_t&, std::uint64_t&) const noexcept;
    void Reset() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
} // namespace tye::ui

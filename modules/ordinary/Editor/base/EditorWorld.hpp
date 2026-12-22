#ifndef TYE_EDITOR_PRIVATE_WORLD_HPP
#define TYE_EDITOR_PRIVATE_WORLD_HPP

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

#include <array>
#include <memory>
#include <mutex>
#include <utility>

namespace tye::editor {
enum class AuthorScope {World,Project};

class World final {
public:
    World(WorldHandle world, ModuleGenerationOwner owner,AuthorScope scope=AuthorScope::World);
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t Submit(const FrameInput* input) noexcept;
    std::uint32_t Describe(SnapshotInfo* info) const noexcept;
    bool AcceptsInput()const noexcept;
    bool ReadOpenWorldDocumentName(std::array<char, MaxTextBytes + 1>& name) const noexcept;
    std::uint32_t SetAuthorState(const AuthorState*)noexcept;
    AuthorState ReadAuthorState()const noexcept;
    std::uint32_t Read(WindowSnapshot* windows, std::uint32_t windowCapacity,
                       WidgetSnapshot* widgets, std::uint32_t widgetCapacity,
                       SnapshotInfo* info) const noexcept;
    std::uint32_t SubmitButton(FrameStamp stamp, std::uint64_t windowId,
                               std::uint64_t widgetId) noexcept;
    std::uint32_t SubmitTreeToggle(FrameStamp stamp, std::uint64_t windowId,
                                   std::uint64_t widgetId) noexcept;
    std::uint32_t SubmitTreeSceneAction(FrameStamp, std::uint64_t, std::uint64_t,
                                      ButtonEvent::Action) noexcept;
    std::uint32_t SubmitViewportPick(FrameStamp, std::uint64_t, Vec3Value) noexcept;
    std::uint32_t SubmitVec3(FrameStamp stamp, std::uint64_t windowId,
                             std::uint64_t widgetId,
                             Vec3Value value) noexcept;
    std::uint32_t SubmitText(FrameStamp stamp, std::uint64_t windowId,
                             std::uint64_t widgetId, TextInput value) noexcept;
    std::uint32_t SubmitGizmoVec3(FrameStamp stamp,
                                  std::uint64_t targetLow,
                                  std::uint64_t targetHigh,
                                  std::uint32_t operation,
                                  std::uint32_t axis,
                                  Vec3Value value) noexcept;
    std::uint32_t SubmitWindowAction(FrameStamp stamp, std::uint64_t windowId,
                                    ButtonEvent::Action action) noexcept;
    std::uint32_t PopEvent(ButtonEvent* output) noexcept;
    std::uint32_t SubmitHistoryAction(FrameStamp, ButtonEvent::Action) noexcept;
    std::uint32_t SubmitDrop(FrameStamp, std::uint64_t, std::uint64_t, const DragPayload*) noexcept;
    // Copied directory selection for the project author; never an asset load.
    std::uint32_t SubmitProjectFileSelection(TextInput) noexcept;
    void Reset() noexcept;

private:
    struct SubmissionScratch final {
        std::array<WindowSnapshot, MaxWindows> Windows{};
        std::array<WidgetSnapshot, MaxWidgets> Widgets{};
        std::array<std::pair<std::uint64_t,std::uint64_t>, MaxWidgets> WidgetKeys{};
    };
    ButtonEvent& EnqueueEvent() noexcept;
    std::uint32_t SubmitInteraction(FrameStamp stamp, std::uint64_t windowId,
        std::uint64_t widgetId, ButtonEvent::Action action) noexcept;
    std::uint64_t _instance = 0;
    mutable std::mutex _mutex;
    // Unpublished scratch is reused only by the serialized Submit writer.
    std::mutex _submitMutex;
    std::unique_ptr<SubmissionScratch> _submission;
    std::array<WindowSnapshot, MaxWindows> _windows{};
    std::array<WidgetSnapshot, MaxWidgets> _widgets{};
    std::array<ButtonEvent, MaxEvents> _events{};
    SnapshotInfo _info{};
    AuthorState _authorState{};
    bool _authorDispatchPending=false;
    std::uint64_t _focusSerial = 0;
    std::uint32_t _eventCount = 0;
    std::uint32_t _eventHead = 0;
    bool _retired = false;
    AuthorScope _scope=AuthorScope::World;
};

// Reuses one state for all controls of a World and module code generation.
std::shared_ptr<World> SharedWorld(WorldHandle world,
                                   ModuleGenerationOwner owner);

}  // namespace tye::editor

#endif

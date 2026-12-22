#include "InputWorld.hpp"

#include <cmath>
#include <limits>

namespace tye::input {

InputWorld::InputWorld(std::uint32_t worldGeneration) noexcept
    : _worldGeneration(worldGeneration) {}

bool InputWorld::Capture(const SourceFrame* snapshot) noexcept {
    std::lock_guard lock(_mutex);
    if (_worldGeneration == 0 ||
        _frame.FrameSequence == std::numeric_limits<std::uint64_t>::max())
        return false;

    ActionFrame next{};
    next.FrameSequence = _frame.FrameSequence + 1;
    if (snapshot != nullptr) {
        if (snapshot->StructSize < sizeof(*snapshot) ||
            !std::isfinite(snapshot->MoveX) || !std::isfinite(snapshot->MoveY) ||
            std::abs(snapshot->MoveX)>1 || std::abs(snapshot->MoveY)>1 ||
            snapshot->MoveX*snapshot->MoveX+snapshot->MoveY*snapshot->MoveY>1.00001f ||
            snapshot->Run>1 || snapshot->Quit>1 ||
            !std::isfinite(snapshot->LookTotalX) ||
            !std::isfinite(snapshot->LookTotalY) ||
            (_hadSource && snapshot->Sequence < _lastSourceSequence) ||
            (_hadSource && snapshot->Sequence == _lastSourceSequence &&
             (snapshot->LookTotalX != _lastMouseTotalX ||
              snapshot->LookTotalY != _lastMouseTotalY))) return false;
        next.SourceActive = 1;
        next.SourceSequence = snapshot->Sequence;
        next.MoveX=snapshot->MoveX;next.MoveY=snapshot->MoveY;
        next.Run=snapshot->Run;next.Quit=snapshot->Quit;
        // A cumulative cursor preserves motion when this World skips Pump
        // snapshots; the first source frame only establishes its baseline.
        if (_hadSource && snapshot->Sequence != _lastSourceSequence) {
            const double deltaX = snapshot->LookTotalX - _lastMouseTotalX;
            const double deltaY = snapshot->LookTotalY - _lastMouseTotalY;
            constexpr double floatMax = std::numeric_limits<float>::max();
            if (!std::isfinite(deltaX) || !std::isfinite(deltaY) ||
                std::abs(deltaX) > floatMax ||
                std::abs(deltaY) > floatMax) return false;
            next.LookX = static_cast<float>(deltaX);
            next.LookY = static_cast<float>(deltaY);
        }
        _lastSourceSequence = snapshot->Sequence;
        _lastMouseTotalX = snapshot->LookTotalX;
        _lastMouseTotalY = snapshot->LookTotalY;
        _hadSource = true;
    } else {
        _hadSource = false;
    }
    _frame = next;
    return true;
}

bool InputWorld::Read(ActionFrame* output) const noexcept {
    if (output == nullptr || output->StructSize < sizeof(ActionFrame) ||
        _worldGeneration == 0) return false;
    std::lock_guard lock(_mutex);
    *output = _frame;
    return true;
}

}  // namespace tye::input

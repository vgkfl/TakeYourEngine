#ifndef TYE_INPUT_WORLD_HPP
#define TYE_INPUT_WORLD_HPP

#include <Input/include/Interface/tye/input/InputControlApi.hpp>

#include <cstdint>
#include <mutex>

namespace tye::input {

class InputWorld final {
public:
    explicit InputWorld(std::uint32_t worldGeneration) noexcept;

    bool Capture(const SourceFrame* snapshot) noexcept;
    bool Read(ActionFrame* output) const noexcept;

private:
    const std::uint32_t _worldGeneration;
    mutable std::mutex _mutex;
    ActionFrame _frame{};
    std::uint64_t _lastSourceSequence = 0;
    double _lastMouseTotalX = 0;
    double _lastMouseTotalY = 0;
    bool _hadSource = false;
};

}  // namespace tye::input

#endif

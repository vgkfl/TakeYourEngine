#ifndef TYE_WINDOW_SDL3_POINTER_EVENT_JOURNAL_HPP
#define TYE_WINDOW_SDL3_POINTER_EVENT_JOURNAL_HPP

#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>

#include <array>
#include <limits>

namespace tye::window {

class PointerEventJournal final {
public:
    void ResetRoute() noexcept {
        _routeStart = _sequence;
        _head = 0;
        _count = 0;
    }

    void Push(PointerEventKind kind, std::uint32_t button,
              float x, float y) noexcept {
        if (_sequence == std::numeric_limits<std::uint64_t>::max()) {
            _exhausted = true;
            return;
        }
        const auto slot = (_head + _count) % MaxPointerEvents;
        if (_count == MaxPointerEvents)
            _head = (_head + 1) % MaxPointerEvents;
        else
            ++_count;
        _events[slot] = {++_sequence, kind, button, x, y};
    }

    PointerReadResult Read(std::uint64_t after, PointerEvent* output,
                           std::uint32_t capacity, PointerBatchInfo* info,
                           std::int32_t width, std::int32_t height) const noexcept {
        if (!info || (capacity && !output) || after > _sequence)
            return PointerReadResult::Invalid;
        const auto cursor = after == 0 ? _routeStart : after;
        const auto oldest = _count ? _events[_head].Sequence : _sequence;
        PointerBatchInfo current{};
        current.LatestSequence = _sequence;
        current.ViewportWidth = width;
        current.ViewportHeight = height;
        if (_exhausted || cursor < _routeStart ||
            (_count && cursor < oldest - 1)) {
            current.EventCount = _count;
            *info = current;
            return PointerReadResult::Overrun;
        }
        for (std::uint32_t i = 0; i < _count; ++i)
            if (_events[(_head + i) % MaxPointerEvents].Sequence > cursor)
                ++current.EventCount;
        if (current.EventCount > capacity) {
            *info = current;
            return PointerReadResult::Full;
        }
        std::uint32_t written = 0;
        for (std::uint32_t i = 0; i < _count; ++i) {
            const auto& event = _events[(_head + i) % MaxPointerEvents];
            if (event.Sequence > cursor) output[written++] = event;
        }
        *info = current;
        return PointerReadResult::Ok;
    }

private:
    std::array<PointerEvent, MaxPointerEvents> _events{};
    std::uint64_t _sequence = 0;
    std::uint64_t _routeStart = 0;
    std::uint32_t _head = 0;
    std::uint32_t _count = 0;
    bool _exhausted = false;
};

}  // namespace tye::window

#endif

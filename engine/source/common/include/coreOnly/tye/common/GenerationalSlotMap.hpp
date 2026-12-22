#ifndef TYE_CORE_COMMON_GENERATIONAL_SLOT_MAP_HPP
#define TYE_CORE_COMMON_GENERATIONAL_SLOT_MAP_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <exception>
#include <limits>
#include <memory_resource>
#include <stdexcept>
#include <type_traits>
#include <optional>
#include <utility>
#include <vector>

namespace tye {

namespace slot_map_test { struct Access; }

template <typename T, typename HandleType>
class GenerationalSlotMap {
public:
    static_assert(std::is_nothrow_move_constructible_v<T> ||
                  std::is_copy_constructible_v<T>,
                  "slot relocation requires nothrow move or copy");
    GenerationalSlotMap(std::pmr::memory_resource* memory =
                           std::pmr::get_default_resource())
        : _slots(memory), _freeIndices(memory) {}

    GenerationalSlotMap(const GenerationalSlotMap& other)
        requires std::is_copy_constructible_v<T>
        : GenerationalSlotMap(other, std::pmr::get_default_resource()) {}

    GenerationalSlotMap(const GenerationalSlotMap& other,
                       std::pmr::memory_resource* memory)
        requires std::is_copy_constructible_v<T>
        : GenerationalSlotMap(memory) {
        _slots.reserve(other._slots.size());
        _freeIndices.reserve(other._slots.size());
        for (const auto& slot : other._slots) _slots.push_back(slot);
        _freeIndices.insert(_freeIndices.end(), other._freeIndices.begin(),
                            other._freeIndices.end());
    }

    GenerationalSlotMap& operator=(const GenerationalSlotMap& other)
        requires std::is_copy_constructible_v<T> {
        if (this != &other) {
            GenerationalSlotMap prepared(other, _slots.get_allocator().resource());
            Swap(prepared);
        }
        return *this;
    }

    GenerationalSlotMap(GenerationalSlotMap&&) noexcept = default;
    GenerationalSlotMap& operator=(GenerationalSlotMap&& other) {
        if (this == &other) return *this;
        if (other._slots.empty()) {
            // ResourceManager destruction assigns {}. Never allocate here;
            // retained capacities remain owned until actual destruction.
            _slots.clear();
            _freeIndices.clear();
        } else if (_slots.get_allocator() == other._slots.get_allocator()) {
            GenerationalSlotMap prepared(std::move(other));
            Swap(prepared); // Constant-time transfer, including retirement capacity.
        } else {
            GenerationalSlotMap prepared(_slots.get_allocator().resource());
            prepared._slots.reserve(other._slots.size());
            prepared._freeIndices.reserve(other._slots.size());
            for (auto& slot : other._slots)
                prepared._slots.push_back(std::move_if_noexcept(slot));
            prepared._freeIndices.insert(prepared._freeIndices.end(),
                other._freeIndices.begin(), other._freeIndices.end());
            Swap(prepared);
            other._slots.clear();
            other._freeIndices.clear();
        }
        return *this;
    }

    template <typename... Args>
    HandleType Emplace(Args&&... args) {
        std::uint32_t index = 0;
        if (!_freeIndices.empty()) {
            index = _freeIndices.back();
            _slots[index].Value.emplace(std::forward<Args>(args)...);
            _freeIndices.pop_back();
        } else {
            if (_slots.size() >= MaximumSlots())
                throw std::length_error("slot map index exhausted");
            index = static_cast<std::uint32_t>(_slots.size());
            Slot prepared{1, std::optional<T>(std::in_place,
                                            std::forward<Args>(args)...)};
            if (_slots.size() == _slots.capacity() ||
                _freeIndices.capacity() < _slots.size() + 1) {
                const auto capacity = NextCapacity(_slots.size());
                std::pmr::vector<Slot> slots(_slots.get_allocator());
                std::pmr::vector<std::uint32_t> free(_freeIndices.get_allocator());
                // Complete both allocations before moving any live value.
                slots.reserve(capacity);
                free.reserve(capacity);
                free.insert(free.end(), _freeIndices.begin(), _freeIndices.end());
                for (auto& slot : _slots)
                    slots.push_back(std::move_if_noexcept(slot));
                slots.push_back(std::move_if_noexcept(prepared));
                _slots.swap(slots);
                _freeIndices.swap(free);
            } else {
                _slots.push_back(std::move_if_noexcept(prepared));
            }
        }
        return HandleType{index, _slots[index].Generation};
    }

    [[nodiscard]] bool IsActive(HandleType handle) const noexcept {
        return handle.IsValid() && handle.Index < _slots.size() &&
               _slots[handle.Index].Generation == handle.Generation &&
               _slots[handle.Index].Value.has_value();
    }

    T* Get(HandleType handle) noexcept {
        if (!IsActive(handle)) {
            return nullptr;
        }
        return &*_slots[handle.Index].Value;
    }

    const T* Get(HandleType handle) const noexcept {
        if (!IsActive(handle)) {
            return nullptr;
        }
        return &*_slots[handle.Index].Value;
    }

    bool Erase(HandleType handle) {
        if (!IsActive(handle)) {
            return false;
        }

        auto& slot = _slots[handle.Index];
        slot.Value.reset();
        Retire(slot, handle.Index);
        return true;
    }

    void ReserveErases(std::size_t additional) {
        if (additional > MaximumSlots() - _freeIndices.size())
            throw std::length_error("slot map erase capacity exhausted");
        _freeIndices.reserve(_freeIndices.size() + additional);
    }

    std::optional<T> Extract(HandleType handle)
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (!IsActive(handle)) {
            return std::nullopt;
        }
        auto& slot = _slots[handle.Index];
        // Commit only after the return object has been constructed. This also
        // preserves copyable, throwing-move values without relying on NRVO.
        struct Commit {
            GenerationalSlotMap& Map;
            Slot& Value;
            std::uint32_t Index;
            int Exceptions = std::uncaught_exceptions();
            ~Commit() noexcept {
                if (Exceptions == std::uncaught_exceptions()) {
                    Value.Value.reset();
                    Map.Retire(Value, Index);
                }
            }
        } commit{*this, slot, handle.Index};
        return std::optional<T>(std::in_place,
                                std::move_if_noexcept(*slot.Value));
    }

    template <typename Function>
    void ForEach(Function&& function) {
        for (std::uint32_t index = 0; index < _slots.size(); ++index) {
            auto& slot = _slots[index];
            if (slot.Value) {
                function(HandleType{index, slot.Generation}, *slot.Value);
            }
        }
    }

    template <typename Function>
    void ForEach(Function&& function) const {
        for (std::uint32_t index = 0; index < _slots.size(); ++index) {
            const auto& slot = _slots[index];
            if (slot.Value) {
                function(HandleType{index, slot.Generation}, *slot.Value);
            }
        }
    }

private:
    friend struct slot_map_test::Access;
    void Swap(GenerationalSlotMap& other) noexcept {
        _slots.swap(other._slots);
        _freeIndices.swap(other._freeIndices);
    }
    struct Slot {
        std::uint32_t Generation = 1;
        std::optional<T> Value;
    };

    static constexpr std::size_t MaximumSlots() noexcept {
        if constexpr (requires { HandleType::InvalidIndex; })
            return HandleType::InvalidIndex;
        return std::numeric_limits<std::uint32_t>::max();
    }
    static std::size_t NextCapacity(std::size_t size) {
        if (size >= MaximumSlots())
            throw std::length_error("slot map capacity exhausted");
        return size == 0 ? 1 :
            (size > MaximumSlots() / 2 ? MaximumSlots() : size * 2);
    }
    void Retire(Slot& slot, std::uint32_t index) noexcept {
        if (slot.Generation == std::numeric_limits<std::uint32_t>::max())
            return; // Permanently burned, never added to the free list.
        ++slot.Generation;
        _freeIndices.push_back(index); // Capacity prepared before publication.
    }
    std::pmr::vector<Slot> _slots;
    std::pmr::vector<std::uint32_t> _freeIndices;
};

}  // namespace tye

#endif  // TYE_CORE_COMMON_GENERATIONAL_SLOT_MAP_HPP

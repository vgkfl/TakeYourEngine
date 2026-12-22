#include <common/include/coreOnly/tye/common/GenerationalSlotMap.hpp>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace tye::slot_map_test {
struct Access {
    template<class Map> static void Generation(Map& map, std::uint32_t value) {
        map._slots[0].Generation = value;
    }
    template<class Map> static auto Capacity(const Map& map) {
        return std::pair(map._slots.capacity(), map._freeIndices.capacity());
    }
};
}
namespace {
void Require(bool value) { if (!value) throw std::runtime_error("slot invariant"); }
struct Handle {
    static constexpr std::uint32_t InvalidIndex = 3;
    std::uint32_t Index, Generation;
    bool IsValid() const { return Index != InvalidIndex && Generation != 0; }
};
struct Value {
    explicit Value(bool fail = false) { if (fail) throw std::runtime_error("constructor"); }
    Value(Value&&) noexcept = default;
};
struct CopyValue {
    static inline bool FailCopy = false;
    int Value = 42;
    CopyValue() = default;
    CopyValue(CopyValue&& other) noexcept(false) : Value(other.Value) {
        throw std::runtime_error("must copy instead");
    }
    CopyValue(const CopyValue& other) : Value(other.Value) {
        if (FailCopy) throw std::runtime_error("copy");
    }
};
struct Memory : std::pmr::memory_resource {
    int FailAfter = -1;
    std::size_t Bytes = 0;
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (FailAfter == 0) throw std::bad_alloc();
        if (FailAfter > 0) --FailAfter;
        auto p = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        Bytes += bytes;
        return p;
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
        Bytes -= bytes;
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};
using Map = tye::GenerationalSlotMap<Value, Handle>;
void TestCopyAndMove() {
    using CopyMap = tye::GenerationalSlotMap<int, Handle>;
    using Access = tye::slot_map_test::Access;
    CopyMap original;
    auto first = original.Emplace(10);
    auto free = original.Emplace(20);
    auto last = original.Emplace(30);
    original.Erase(free);
    CopyMap defaultCopy(original);
    Require(Access::Capacity(defaultCopy).second >= 3);
    for (bool assignment : {false, true}) {
        Memory memory;
        CopyMap copied(original, &memory);
        if (assignment) {
            CopyMap destination(&memory);
            destination = original;
            copied = std::move(destination);
        }
        memory.FailAfter = 0;
        Require(copied.Erase(first) && copied.Extract(last) == 30);
    }
    for (bool moving : {false, true}) {
        for (int failure : {0, 1}) {
            Memory memory;
            CopyMap source(original);
            CopyMap target(&memory);
            auto previous = target.Emplace(99);
            auto bytes = memory.Bytes;
            memory.FailAfter = failure;
            bool rejected = false;
            try {
                if (moving) target = std::move(source);
                else target = source;
            } catch (const std::bad_alloc&) { rejected = true; }
            Require(rejected && *target.Get(previous) == 99 &&
                    *source.Get(first) == 10 && memory.Bytes == bytes);
            memory.FailAfter = -1;
            if (moving) target = std::move(source);
            else target = source;
            memory.FailAfter = 0;
            Require(target.Erase(first) && target.Extract(last) == 30);
        }
    }
    {
        Memory memory;
        CopyMap source(&memory), target(&memory);
        auto handle = source.Emplace(10);
        target.Emplace(20);
        auto* address = source.Get(handle);
        memory.FailAfter = 0;
        target = std::move(source);
        Require(target.Get(handle) == address); // Same allocator: no deep move.
        target = CopyMap{}; // Production ResourceManager destructor path.
        Require(!target.IsActive(handle));
    }
    {
        using ThrowMap = tye::GenerationalSlotMap<CopyValue, Handle>;
        ThrowMap source;
        auto handle = source.Emplace();
        Memory memory;
        ThrowMap target(&memory);
        target.Emplace();
        auto bytes = memory.Bytes;
        CopyValue::FailCopy = true;
        bool rejected = false;
        try { target = source; } catch (const std::runtime_error&) { rejected = true; }
        CopyValue::FailCopy = false;
        Require(rejected && target.IsActive(handle) && source.IsActive(handle) && memory.Bytes == bytes);
    }
}
void Test() {
    TestCopyAndMove();
    using Access = tye::slot_map_test::Access;
    {
        tye::GenerationalSlotMap<CopyValue, Handle> map;
        auto first = map.Emplace();
        CopyValue::FailCopy = true;
        bool rejected = false;
        try { static_cast<void>(map.Extract(first)); }
        catch (const std::runtime_error&) { rejected = true; }
        Require(rejected && map.IsActive(first) && map.Get(first)->Value == 42);
        rejected = false;
        try { map.Emplace(); } catch (const std::runtime_error&) { rejected = true; }
        Require(rejected && map.IsActive(first));
        CopyValue::FailCopy = false;
        Require(map.Extract(first)->Value == 42 && !map.IsActive(first));
    }
    for (bool reuse : {false, true}) {
        Map map;
        if (reuse) map.Erase(map.Emplace());
        auto capacity = Access::Capacity(map);
        try { map.Emplace(true); Require(false); } catch (const std::runtime_error&) {}
        Require(Access::Capacity(map) == capacity);
        Require(map.Emplace().Index == 0);
    }
    for (int fail : {0, 1}) {
        Memory memory;
        Map map(&memory);
        auto first = map.Emplace();
        auto bytes = memory.Bytes;
        auto capacity = Access::Capacity(map);
        memory.FailAfter = fail;
        bool rejected = false;
        try { map.Emplace(); } catch (const std::bad_alloc&) { rejected = true; }
        Require(rejected && map.IsActive(first) && memory.Bytes == bytes);
        Require(Access::Capacity(map) == capacity);
        memory.FailAfter = -1;
        Require(map.Emplace().Index == 1);
        memory.FailAfter = 0;
        Require(map.Erase(first)); // Retirement never allocates.
    }
    for (bool extract : {false, true}) {
        Map map;
        auto stale = map.Emplace();
        constexpr auto max = std::numeric_limits<std::uint32_t>::max();
        Access::Generation(map, max - 1);
        Require(map.Erase({0, max - 1}));
        auto last = map.Emplace();
        Require(last.Generation == max);
        if (extract) Require(map.Extract(last).has_value());
        else Require(map.Erase(last));
        Require(map.Emplace().Index == 1 && !map.IsActive(stale) && !map.IsActive(last));
        Require(map.Emplace().Index == 2);
        bool rejected = false;
        try { map.Emplace(); } catch (const std::length_error&) { rejected = true; }
        Require(rejected);
        rejected = false;
        try { map.ReserveErases(std::numeric_limits<std::size_t>::max()); }
        catch (const std::length_error&) { rejected = true; }
        Require(rejected);
    }
}
}
int main() {
    try { Test(); std::cout << "slot map invariants passed\n"; return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

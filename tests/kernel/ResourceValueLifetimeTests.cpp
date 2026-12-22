#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ManagedResource.hpp>

namespace {
using Value = tye::detail::ErasedResourceValue;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Fixture final {
    struct Cell { unsigned Index; };
    // Owner-managed arena cells let the negative repro count a double Destroy
    // without actually double-freeing memory before it can report the failure.
    std::array<Cell, 3> Cells{{{0}, {1}, {2}}};
    std::array<unsigned, 3> Destroys{};
    std::array<unsigned, 3> Pins{};
    bool PinnedThroughoutDestroy = true;
    Value* Target = nullptr;
    std::unique_ptr<Value>* Holder = nullptr;
    void (*OnDestroy)(Fixture&) noexcept = nullptr;
    void (*OnLeaseDrop)(Fixture&) noexcept = nullptr;
    tye::detail::ResourceCodec Codec;

    Fixture() : Codec(Api()) {}
    TyeResourceCodecV1 Api() noexcept {
        TyeResourceCodecV1 api{};
        api.StructSize = sizeof(api);
        api.RuntimeName = {"fixture.cell", 12};
        api.RuntimeType = 101;
        api.StableName = {"fixture.cell", 12};
        api.NativeSize = sizeof(Cell);
        api.NativeAlignment = alignof(Cell);
        api.Encoding = {sizeof(TyeResourceEncodingV1), 1, 101, 1, 1,
            static_cast<std::uint32_t>(tye::ResourceSerializationPortability::Portable), 2, 3};
        api.Context = this;
        api.Decode = [](void*, TyeResourceBytes, std::uint32_t, void** object, TyeResourceError*) -> std::uint32_t {
            if (object) *object = nullptr;
            return 0;
        };
        api.Clone = [](void*, const void*, void** object, TyeResourceError*) -> std::uint32_t {
            if (object) *object = nullptr;
            return 0;
        };
        api.Encode = [](void*, const void*, const TyeResourceByteSinkV1*, TyeResourceError*) -> std::uint32_t { return 0; };
        api.Destroy = [](void* context, void* object) {
            auto& self = *static_cast<Fixture*>(context);
            const auto index = static_cast<Cell*>(object)->Index;
            ++self.Destroys[index];
            self.PinnedThroughoutDestroy &= self.Pins[index] != 0;
            if (auto action = std::exchange(self.OnDestroy, nullptr)) action(self);
            self.PinnedThroughoutDestroy &= self.Pins[index] != 0;
        };
        return api;
    }
    Value Make(unsigned index) {
        ++Pins[index];
        auto lease = std::shared_ptr<void>(&Cells[index], [this, index](void*) {
            --Pins[index];
            if (index == 0)
                if (auto action = std::exchange(OnLeaseDrop, nullptr)) action(*this);
        });
        return Value::Adopt(&Cells[index], Codec, 101, std::move(lease));
    }
    void RequireReturned(unsigned first, unsigned second = 0, unsigned third = 0) const {
        Require(Destroys == std::array<unsigned, 3>{first, second, third} && Pins == std::array<unsigned, 3>{} &&
            PinnedThroughoutDestroy, "opaque objects must be destroyed once with their original lease held through return");
    }
};

void TestResetReentry() {
    for (unsigned mode = 0; mode != 3; ++mode) {
        Fixture fixture;
        auto value = fixture.Make(0);
        fixture.Target = &value;
        if (mode == 0) fixture.OnDestroy = [](Fixture& self) noexcept { self.Target->Reset(); };
        else if (mode == 1) fixture.OnDestroy = [](Fixture& self) noexcept { *self.Target = self.Make(1); };
        else fixture.OnLeaseDrop = [](Fixture& self) noexcept { *self.Target = self.Make(1); };
        value.Reset();
        std::cout << "reset_mode=" << mode << " destroys=" << fixture.Destroys[0]
            << " pinned_through_return=" << fixture.PinnedThroughoutDestroy << '\n';
        if (mode != 0) Require(value.Data() == &fixture.Cells[1] && value.RuntimeType() == 101,
            "Destroy/lease-drop callback replacement must survive the outer Reset");
        value.Reset();
        fixture.RequireReturned(1, mode == 0 ? 0 : 1);
    }
    {
        Fixture fixture;
        auto target = fixture.Make(0);
        auto incoming = fixture.Make(1);
        fixture.Target = &target;
        fixture.OnDestroy = [](Fixture& self) noexcept { *self.Target = self.Make(2); };
        target = std::move(incoming);
        Require(target.Data() == &fixture.Cells[2] && incoming.Data() == nullptr,
            "Destroy callback replacement must survive move assignment and retire the displaced incoming value");
        target.Reset();
        fixture.RequireReturned(1, 1, 1);
    }
}

void TestHolderDestruction() {
    for (unsigned mode = 0; mode != 3; ++mode) {
        Fixture fixture;
        auto holder = std::make_unique<Value>(fixture.Make(0));
        fixture.Holder = &holder;
        if (mode == 2) fixture.OnLeaseDrop = [](Fixture& self) noexcept { self.Holder->reset(); };
        else fixture.OnDestroy = [](Fixture& self) noexcept { self.Holder->reset(); };
        if (mode == 1) {
            auto incoming = fixture.Make(1);
            *holder = std::move(incoming);
        } else holder->Reset();
        Require(!holder, "owner callback must be able to release the holder");
        fixture.RequireReturned(1, mode == 1 ? 1 : 0);
    }
    {
        Fixture fixture;
        auto target = fixture.Make(0);
        auto source = std::make_unique<Value>(fixture.Make(1));
        fixture.Holder = &source;
        fixture.OnDestroy = [](Fixture& self) noexcept { self.Holder->reset(); };
        target = std::move(*source);
        Require(!source && target.Data() == &fixture.Cells[1], "move assignment must detach its source before Destroy can release it");
        target.Reset();
        fixture.RequireReturned(1, 1);
    }
}
}

int main() {
    try {
        TestResetReentry();
        TestHolderDestruction();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

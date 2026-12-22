#include <FBXMaterialView/include/Interface/tye/fbx/MaterialView.h>

#include <cmath>
#include <iterator>
#include <stdexcept>
#include <string_view>

#include "../base/MaterialViewCodec.hpp"

namespace {

#define CHECK(condition) \
    do { if (!(condition)) throw std::runtime_error("Material View: " #condition); } while (false)

std::string_view Text(const tye::fbx_material_view::ViewStorage& view,
                      std::uint32_t offset, std::uint32_t bytes) {
    CHECK(offset <= view.Text.size());
    CHECK(bytes <= view.Text.size() - offset);
    return {reinterpret_cast<const char*>(view.Text.data() + offset), bytes};
}

}  // namespace

int main() {
    tye::fbx_data::Material material;
    material.Label = "Fixture";
    constexpr std::string_view names[]{"Body", "Face", "Hair", "Weapon"};
    for (std::string_view name : names) {
        tye::fbx_data::MaterialSlot slot;
        slot.Name = name;
        slot.BaseColorFactor = {0.5882353f, 0.5882353f, 0.5882353f, 1.0f};
        slot.BaseColorImage = std::string(name) + "_D.tga";
        material.Slots.push_back(std::move(slot));
    }
    const auto view = tye::fbx_material_view::BuildView(material);
    CHECK(view->Slots.size() == 4);
    for (std::size_t index = 0; index < std::size(names); ++index) {
        const auto& slot = view->Slots[index];
        CHECK(Text(*view, slot.NameOffset, slot.NameBytes) == names[index]);
        CHECK(Text(*view, slot.BaseColorImageOffset, slot.BaseColorImageBytes) ==
              std::string(names[index]) + "_D.tga");
        CHECK(std::abs(slot.BaseColorFactor[0] - 0.5882353f) < 0.00001f);
        CHECK(slot.DoubleSided == 0);
        CHECK(slot.BlendMode == TYE_FBX_MATERIAL_OPAQUE);
    }

    tye::fbx_material_view::Payload payload{material, view};
    auto contract = tye::fbx_material_view::MaterialViewContract();
    CHECK(contract.ArrayCount == 2);
    TyeResourceViewExportV1 exported{};
    exported.StructSize = sizeof(exported);
    CHECK(contract.Export(contract.Context, &payload, &exported, nullptr));
    CHECK(exported.ArrayCount == 2);
    CHECK(exported.Arrays[0].Count == 4);
    CHECK(exported.Arrays[1].Count == view->Text.size());
    CHECK(exported.Arrays[0].Data == view->Slots.data());
    CHECK(exported.Arrays[1].Data == view->Text.data());
    contract.ReleaseGuard(contract.Context, exported.Guard);

    material.Slots[0].BaseColorFactor[0] = -1.0f;
    bool rejected = false;
    try { (void)tye::fbx_material_view::BuildView(material); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

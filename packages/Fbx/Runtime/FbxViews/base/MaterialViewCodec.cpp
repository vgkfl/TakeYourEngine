#include "MaterialViewCodec.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::fbx_material_view {
namespace {

static_assert(sizeof(TyeFbxMaterialSlotV1) == 40);
static_assert(alignof(TyeFbxMaterialSlotV1) == 4);
static_assert(std::is_standard_layout_v<TyeFbxMaterialSlotV1> &&
              std::is_trivially_copyable_v<TyeFbxMaterialSlotV1>);

constexpr std::uint64_t MaxViewBytes = 4ull * 1024ull * 1024ull;

bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(Payload) &&
           storage.Alignment >= alignof(Payload) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(Payload) == 0;
}

void AppendText(std::vector<std::uint8_t>& destination, const std::string& source,
                std::uint32_t& offset, std::uint32_t& bytes) {
    if (source.size() > UINT32_MAX ||
        destination.size() > UINT32_MAX - source.size() ||
        destination.size() + source.size() > MaxViewBytes)
        throw std::length_error("FBX Material View text budget exceeded");
    offset = static_cast<std::uint32_t>(destination.size());
    bytes = static_cast<std::uint32_t>(source.size());
    destination.insert(destination.end(), source.begin(), source.end());
}

template<class T>
TyeResourceViewArrayV1 Array(std::uint64_t id, std::uint64_t format,
                            const T* data, std::size_t count) noexcept {
    return {{id, format, sizeof(T), alignof(T)}, data,
            count * sizeof(T), count, sizeof(T)};
}

}  // namespace

std::shared_ptr<const ViewStorage> BuildView(const fbx_data::Material& material) {
    ResourceModuleError error{};
    if (!fbx_data::Validate(material, &error))
        throw std::invalid_argument("Invalid decoded FBX material");
    auto view = std::make_shared<ViewStorage>();
    view->Slots.reserve(material.Slots.size());
    for (const auto& slot : material.Slots) {
        TyeFbxMaterialSlotV1 fixed{};
        std::copy(slot.BaseColorFactor.begin(), slot.BaseColorFactor.end(),
                  fixed.BaseColorFactor);
        AppendText(view->Text, slot.Name, fixed.NameOffset, fixed.NameBytes);
        AppendText(view->Text, slot.BaseColorImage,
                   fixed.BaseColorImageOffset, fixed.BaseColorImageBytes);
        fixed.DoubleSided = slot.DoubleSided;
        fixed.BlendMode = slot.BlendMode;
        view->Slots.push_back(fixed);
    }
    if (view->Text.empty()) view->Text.push_back(0);
    if (view->Slots.size() * sizeof(TyeFbxMaterialSlotV1) +
        view->Text.size() > MaxViewBytes)
        throw std::length_error("FBX Material View budget exceeded");
    return view;
}

TypeId MaterialViewData::Type() const noexcept { return _encoding.Type(); }
ResourceSchemaView MaterialViewData::Schema() const noexcept { return _encoding.Schema(); }
std::size_t MaterialViewData::Size() const noexcept { return sizeof(Payload); }
std::size_t MaterialViewData::Alignment() const noexcept { return alignof(Payload); }

std::uint32_t MaterialViewData::Serialize(const void* object, ResourceWriter& writer,
                                          ResourceModuleError* error) const noexcept {
    if (!object) return 0;
    return _encoding.Serialize(&static_cast<const Payload*>(object)->Material, writer, error);
}

std::uint32_t MaterialViewData::Deserialize(ResourceReader& reader,
                                            ResourceObjectStorage storage,
                                            ResourceModuleError* error) const noexcept {
    if (!StorageValid(storage)) {
        SetResourceModuleError(error, "fbx.material_view_storage_invalid",
                               "Material View storage is invalid.");
        return 0;
    }
    alignas(fbx_data::Material) std::byte raw[sizeof(fbx_data::Material)];
    if (!_encoding.Deserialize(reader,
            {raw, sizeof(raw), alignof(fbx_data::Material)}, error)) return 0;
    auto* material = reinterpret_cast<fbx_data::Material*>(raw);
    try {
        auto view = BuildView(*material);
        std::construct_at(static_cast<Payload*>(storage.Data),
                          Payload{std::move(*material), std::move(view)});
        std::destroy_at(material);
        return 1;
    } catch (...) {
        std::destroy_at(material);
        SetResourceModuleError(error, "fbx.material_view_build_failed",
                               "Material View could not be built from the decoded resource.");
        return 0;
    }
}

std::uint32_t MaterialViewData::CopyConstruct(const void* object,
                                              ResourceObjectStorage storage,
                                              ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          *static_cast<const Payload*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.material_view_copy_failed",
                               "Material View payload copy failed.");
        return 0;
    }
}

std::uint32_t MaterialViewData::MoveConstruct(void* object,
                                              ResourceObjectStorage storage,
                                              ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          std::move(*static_cast<Payload*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.material_view_move_failed",
                               "Material View payload move failed.");
        return 0;
    }
}

void MaterialViewData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Payload*>(object));
}

TyeResourceViewContractV1 MaterialViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 2;
    contract.Key = {TYE_FBX_MATERIAL_VIEW_ID, TYE_FBX_MATERIAL_VIEW_LAYOUT_HASH,
                    TYE_FBX_MATERIAL_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_FBX_MATERIAL_SLOT_ARRAY_ID, TYE_FBX_MATERIAL_SLOT_FORMAT,
                          sizeof(TyeFbxMaterialSlotV1), alignof(TyeFbxMaterialSlotV1)};
    contract.Arrays[1] = {TYE_FBX_MATERIAL_TEXT_ARRAY_ID, TYE_FBX_MATERIAL_TEXT_FORMAT, 1, 1};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        using Guard = std::shared_ptr<const ViewStorage>;
        auto* guard = new (std::nothrow) Guard(
            static_cast<const Payload*>(object)->View);
        if (!guard || !*guard || (*guard)->Slots.empty()) { delete guard; return 0; }
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 2;
        output->Guard = guard;
        output->Arrays[0] = Array(TYE_FBX_MATERIAL_SLOT_ARRAY_ID,
                                  TYE_FBX_MATERIAL_SLOT_FORMAT,
                                  view.Slots.data(), view.Slots.size());
        output->Arrays[1] = Array(TYE_FBX_MATERIAL_TEXT_ARRAY_ID,
                                  TYE_FBX_MATERIAL_TEXT_FORMAT,
                                  view.Text.data(), view.Text.size());
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<std::shared_ptr<const ViewStorage>*>(guard);
    };
    return contract;
}

}  // namespace tye::fbx_material_view

#include "MeshViewCodec.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::fbx_mesh_view {
namespace {

static_assert(sizeof(TyeFbxMeshVertexV1) == 64 && alignof(TyeFbxMeshVertexV1) == 4);
static_assert(sizeof(TyeFbxMeshPartV1) == 12 && alignof(TyeFbxMeshPartV1) == 4);
static_assert(std::is_standard_layout_v<TyeFbxMeshVertexV1> &&
              std::is_trivially_copyable_v<TyeFbxMeshVertexV1>);
static_assert(std::is_standard_layout_v<TyeFbxMeshPartV1> &&
              std::is_trivially_copyable_v<TyeFbxMeshPartV1>);

constexpr std::uint64_t MaxViewBytes = 64ull * 1024ull * 1024ull;

bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(Payload) &&
           storage.Alignment >= alignof(Payload) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(Payload) == 0;
}

std::shared_ptr<const ViewStorage> MakeView(const fbx_data::Mesh& mesh) {
    ResourceModuleError error{};
    if (!fbx_data::Validate(mesh, &error))
        throw std::invalid_argument("Invalid decoded FBX mesh");
    const auto bytes = static_cast<std::uint64_t>(mesh.Vertices.size()) * sizeof(TyeFbxMeshVertexV1) +
                       static_cast<std::uint64_t>(mesh.Indices.size()) * sizeof(std::uint32_t) +
                       static_cast<std::uint64_t>(mesh.SubMeshes.size()) * sizeof(TyeFbxMeshPartV1);
    if (bytes > MaxViewBytes || mesh.Vertices.size() > UINT32_MAX ||
        mesh.Indices.size() > UINT32_MAX || mesh.SubMeshes.size() > UINT32_MAX)
        throw std::length_error("FBX Mesh View budget exceeded");
    auto view = std::make_shared<ViewStorage>();
    view->Vertices.reserve(mesh.Vertices.size());
    view->Indices = mesh.Indices;
    view->Parts.reserve(mesh.SubMeshes.size());
    for (const auto& vertex : mesh.Vertices) {
        TyeFbxMeshVertexV1 fixed{};
        fixed.Position[0] = vertex.Position.X;
        fixed.Position[1] = vertex.Position.Y;
        fixed.Position[2] = vertex.Position.Z;
        fixed.Normal[0] = vertex.Normal.X;
        fixed.Normal[1] = vertex.Normal.Y;
        fixed.Normal[2] = vertex.Normal.Z;
        fixed.TexCoord[0] = vertex.TexCoord.X;
        fixed.TexCoord[1] = vertex.TexCoord.Y;
        for (std::size_t i = 0; i < 4; ++i) {
            fixed.BoneIndices[i] = vertex.BoneIndices[i];
            fixed.BoneWeights[i] = vertex.BoneWeights[i];
        }
        view->Vertices.push_back(fixed);
    }
    std::uint32_t next = 0;
    for (const auto& part : mesh.SubMeshes) {
        if (part.FirstIndex != next ||
            part.IndexCount > mesh.Indices.size() - next)
            throw std::invalid_argument("FBX Mesh View parts do not cover the index array");
        view->Parts.push_back({part.FirstIndex, part.IndexCount, part.MaterialIndex});
        next += part.IndexCount;
    }
    if (next != mesh.Indices.size())
        throw std::invalid_argument("FBX Mesh View has unassigned indices");
    return view;
}

using ViewGuard = std::shared_ptr<const ViewStorage>;

}  // namespace

TypeId MeshViewData::Type() const noexcept { return _encoding.Type(); }
ResourceSchemaView MeshViewData::Schema() const noexcept { return _encoding.Schema(); }
std::size_t MeshViewData::Size() const noexcept { return sizeof(Payload); }
std::size_t MeshViewData::Alignment() const noexcept { return alignof(Payload); }

std::uint32_t MeshViewData::Serialize(const void* object, ResourceWriter& writer,
                                      ResourceModuleError* error) const noexcept {
    if (!object) return 0;
    return _encoding.Serialize(&static_cast<const Payload*>(object)->Mesh, writer, error);
}

std::uint32_t MeshViewData::Deserialize(ResourceReader& reader,
                                        ResourceObjectStorage storage,
                                        ResourceModuleError* error) const noexcept {
    if (!StorageValid(storage)) {
        SetResourceModuleError(error, "fbx.mesh_view_storage_invalid",
                               "Mesh View storage is invalid.");
        return 0;
    }
    alignas(fbx_data::Mesh) std::byte rawMesh[sizeof(fbx_data::Mesh)];
    if (!_encoding.Deserialize(reader,
            {rawMesh, sizeof(rawMesh), alignof(fbx_data::Mesh)}, error)) return 0;
    auto* mesh = reinterpret_cast<fbx_data::Mesh*>(rawMesh);
    try {
        auto view = MakeView(*mesh);
        std::construct_at(static_cast<Payload*>(storage.Data),
                          Payload{std::move(*mesh), std::move(view)});
        std::destroy_at(mesh);
        return 1;
    } catch (...) {
        std::destroy_at(mesh);
        SetResourceModuleError(error, "fbx.mesh_view_build_failed",
                               "Mesh View could not be built from the decoded resource.");
        return 0;
    }
}

std::uint32_t MeshViewData::CopyConstruct(const void* object,
                                          ResourceObjectStorage storage,
                                          ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          *static_cast<const Payload*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.mesh_view_copy_failed",
                               "Mesh View payload copy failed.");
        return 0;
    }
}

std::uint32_t MeshViewData::MoveConstruct(void* object,
                                          ResourceObjectStorage storage,
                                          ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          std::move(*static_cast<Payload*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.mesh_view_move_failed",
                               "Mesh View payload move failed.");
        return 0;
    }
}

void MeshViewData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Payload*>(object));
}

TyeResourceViewContractV1 MeshViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 3;
    contract.Key = {TYE_FBX_MESH_VIEW_ID, TYE_FBX_MESH_VIEW_LAYOUT_HASH,
                    TYE_FBX_MESH_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_FBX_MESH_VERTEX_ARRAY_ID, TYE_FBX_MESH_VERTEX_FORMAT,
                          sizeof(TyeFbxMeshVertexV1), alignof(TyeFbxMeshVertexV1)};
    contract.Arrays[1] = {TYE_FBX_MESH_INDEX_ARRAY_ID, TYE_FBX_MESH_INDEX_FORMAT,
                          sizeof(std::uint32_t), alignof(std::uint32_t)};
    contract.Arrays[2] = {TYE_FBX_MESH_PART_ARRAY_ID, TYE_FBX_MESH_PART_FORMAT,
                          sizeof(TyeFbxMeshPartV1), alignof(TyeFbxMeshPartV1)};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        const auto& payload = *static_cast<const Payload*>(object);
        if (!payload.View || payload.View->Vertices.empty() ||
            payload.View->Indices.empty() || payload.View->Parts.empty()) return 0;
        auto* guard = new (std::nothrow) ViewGuard(payload.View);
        if (!guard) return 0;
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 3;
        output->Guard = guard;
        output->Arrays[0] = {{TYE_FBX_MESH_VERTEX_ARRAY_ID, TYE_FBX_MESH_VERTEX_FORMAT,
                              sizeof(TyeFbxMeshVertexV1), alignof(TyeFbxMeshVertexV1)},
                             view.Vertices.data(),
            view.Vertices.size() * sizeof(TyeFbxMeshVertexV1),
            view.Vertices.size(), sizeof(TyeFbxMeshVertexV1)};
        output->Arrays[1] = {{TYE_FBX_MESH_INDEX_ARRAY_ID, TYE_FBX_MESH_INDEX_FORMAT,
                              sizeof(std::uint32_t), alignof(std::uint32_t)},
                             view.Indices.data(),
            view.Indices.size() * sizeof(std::uint32_t),
            view.Indices.size(), sizeof(std::uint32_t)};
        output->Arrays[2] = {{TYE_FBX_MESH_PART_ARRAY_ID, TYE_FBX_MESH_PART_FORMAT,
                              sizeof(TyeFbxMeshPartV1), alignof(TyeFbxMeshPartV1)},
                             view.Parts.data(),
            view.Parts.size() * sizeof(TyeFbxMeshPartV1),
            view.Parts.size(), sizeof(TyeFbxMeshPartV1)};
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<ViewGuard*>(guard);
    };
    return contract;
}

}  // namespace tye::fbx_mesh_view

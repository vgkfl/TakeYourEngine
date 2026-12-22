#include <algorithm>
#include <array>
#include <cmath>
#if defined(TYE_FBX_IMPORT_PROFILE)
#include <chrono>
#include <cstdio>
#endif
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>
#include "FBX/base/FbxVertexIndex.hpp"
#include "FBX/include/Data/tye/fbx/FbxData.hpp"
#include "FBX/vendor/ufbx/ufbx.h"

namespace {

namespace data = tye::fbx_data;
using Scene = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;
constexpr double kSampleRate = 30.0;
constexpr std::uint64_t kMaxSourceBytes = 256ull * 1024ull * 1024ull;
constexpr size_t kMaxVertices = 2'000'000;
constexpr size_t kMaxBones = 4096;
constexpr size_t kMaxSamplesPerTrack = 30'000;

std::string text(ufbx_string value) {
    return value.data ? std::string(value.data, value.length) : std::string{};
}

const char* axis(ufbx_coordinate_axis value) noexcept {
    switch (value) {
    case UFBX_COORDINATE_AXIS_POSITIVE_X: return "+X";
    case UFBX_COORDINATE_AXIS_NEGATIVE_X: return "-X";
    case UFBX_COORDINATE_AXIS_POSITIVE_Y: return "+Y";
    case UFBX_COORDINATE_AXIS_NEGATIVE_Y: return "-Y";
    case UFBX_COORDINATE_AXIS_POSITIVE_Z: return "+Z";
    case UFBX_COORDINATE_AXIS_NEGATIVE_Z: return "-Z";
    default: return "unknown";
    }
}

data::Vec3 vec3(ufbx_vec3 value, double scale = 1.0) {
    return {static_cast<float>(value.x * scale),
            static_cast<float>(value.y * scale),
            static_cast<float>(value.z * scale)};
}

data::Quat quat(ufbx_quat value) {
    return {static_cast<float>(value.x), static_cast<float>(value.y),
            static_cast<float>(value.z), static_cast<float>(value.w)};
}

data::Mat4 matrix(ufbx_matrix value, double translationScale) {
    data::Mat4 result;
    for (size_t column = 0; column < 4; ++column) {
        const double scale = column == 3 ? translationScale : 1.0;
        result.Elements[column * 4 + 0] = static_cast<float>(value.cols[column].x * scale);
        result.Elements[column * 4 + 1] = static_cast<float>(value.cols[column].y * scale);
        result.Elements[column * 4 + 2] = static_cast<float>(value.cols[column].z * scale);
        result.Elements[column * 4 + 3] = column == 3 ? 1.0f : 0.0f;
    }
    return result;
}

data::Mat4 identityMatrix() {
    data::Mat4 result;
    result.Elements = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return result;
}

std::string basename(std::string_view source) {
    const size_t slash = source.find_last_of("/\\");
    std::string name(source.substr(slash == std::string_view::npos ? 0 : slash + 1));
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name.resize(dot);
    return name;
}

void cancelled(const TyeResourceImportRequestV1& request) {
    if (tye::resource_author::Cancelled(request)) {
        throw std::runtime_error("cancelled");
    }
}

Scene load(const TyeResourceImportRequestV1& request) {
    ufbx_load_opts options{};
    options.generate_missing_normals = true;
    options.clean_skin_weights = true;
    options.load_external_files = false;
    options.node_depth_limit = 512;
    options.temp_allocator.memory_limit = 1ull << 30;
    options.result_allocator.memory_limit = 1ull << 30;
    const auto source = tye::resource_author::Text(request.SourcePath);
    options.filename = {source.data(), source.size()};
    ufbx_error error{};
    Scene scene(ufbx_load_memory(request.SourceContents.Data,
                                static_cast<size_t>(request.SourceContents.Size),
                                &options, &error), &ufbx_free_scene);
    if (!scene) {
        char formatted[512];
        ufbx_format_error(formatted, sizeof(formatted), &error);
        throw std::runtime_error(std::string("FBX parse failed: ") + formatted);
    }
    return scene;
}

const ufbx_texture* fileTexture(const ufbx_texture* texture) noexcept {
    if (!texture || texture->type == UFBX_TEXTURE_FILE) return texture;
    if (texture->file_textures.count && texture->file_textures[0]) {
        return texture->file_textures[0];
    }
    return texture;
}

const ufbx_texture* baseColorTexture(const ufbx_material* material) noexcept {
    if (!material) return nullptr;
    if (material->pbr.base_color.texture &&
        material->pbr.base_color.texture_enabled) {
        return fileTexture(material->pbr.base_color.texture);
    }
    if (material->fbx.diffuse_color.texture &&
        material->fbx.diffuse_color.texture_enabled) {
        return fileTexture(material->fbx.diffuse_color.texture);
    }
    return nullptr;
}

data::MaterialSlot materialSlot(const ufbx_material* material, std::uint32_t index) {
    data::MaterialSlot slot;
    slot.Name = material ? text(material->name) : std::string{};
    if (slot.Name.empty()) slot.Name = "__fbx_material_" + std::to_string(index);
    if (!material) return slot;

    const ufbx_material_map& color = material->pbr.base_color.has_value
        ? material->pbr.base_color : material->fbx.diffuse_color;
    if (color.has_value && color.value_components >= 3) {
        slot.BaseColorFactor[0] = static_cast<float>(color.value_vec4.x);
        slot.BaseColorFactor[1] = static_cast<float>(color.value_vec4.y);
        slot.BaseColorFactor[2] = static_cast<float>(color.value_vec4.z);
        if (color.value_components >= 4) {
            slot.BaseColorFactor[3] = static_cast<float>(color.value_vec4.w);
        }
    }
    if (const ufbx_texture* texture = baseColorTexture(material)) {
        slot.BaseColorImage = texture->relative_filename.length
            ? text(texture->relative_filename)
            : texture->filename.length ? text(texture->filename)
            : text(texture->absolute_filename);
    }
    slot.DoubleSided = material->features.double_sided.enabled ? 1u : 0u;
    const auto& opacity = material->pbr.opacity;
    const auto& transparency = material->fbx.transparency_factor;
    slot.BlendMode = (opacity.texture && opacity.texture_enabled) ||
        (opacity.has_value && opacity.value_components >= 1 && opacity.value_real < 0.999) ||
        (transparency.texture && transparency.texture_enabled) ||
        (transparency.has_value && transparency.value_components >= 1 &&
         transparency.value_real > 0.001) ||
        slot.BaseColorFactor[3] < 0.999f ? 1u : 0u;
    return slot;
}

const ufbx_vertex_vec2* materialUv(const ufbx_mesh& mesh,
                                   const ufbx_texture* texture) {
    if (texture && texture->uv_set.length) {
        const std::string name = text(texture->uv_set);
        for (size_t index = 0; index < mesh.uv_sets.count; ++index) {
            const auto& uvSet = mesh.uv_sets[index];
            if (uvSet.vertex_uv.exists && text(uvSet.name) == name) {
                return &uvSet.vertex_uv;
            }
        }
    }
    if (mesh.vertex_uv.exists) return &mesh.vertex_uv;
    for (size_t index = 0; index < mesh.uv_sets.count; ++index) {
        if (mesh.uv_sets[index].vertex_uv.exists) {
            return &mesh.uv_sets[index].vertex_uv;
        }
    }
    return nullptr;
}

data::Vec2 materialTexCoord(const ufbx_vertex_vec2* uvLayer,
                            const ufbx_texture* texture, size_t corner) {
    ufbx_vec2 uv = uvLayer ? ufbx_get_vertex_vec2(uvLayer, corner) : ufbx_vec2{};
    if (texture && texture->has_uv_transform) {
        ufbx_vec3 input{};
        input.x = uv.x;
        input.y = uv.y;
        const ufbx_vec3 mapped = ufbx_transform_position(
            &texture->uv_to_texture, input);
        uv.x = mapped.x;
        uv.y = mapped.y;
    }
    const data::Vec2 result{static_cast<float>(uv.x), static_cast<float>(uv.y)};
    if (!std::isfinite(result.X) || !std::isfinite(result.Y)) {
        throw std::runtime_error("FBX material UV transform is not finite");
    }
    return result;
}

std::vector<const ufbx_node*> usedBones(const ufbx_scene& scene) {
    std::unordered_set<const ufbx_node*> used;
    for (size_t i = 0; i < scene.nodes.count; ++i) {
        const ufbx_node* meshNode = scene.nodes[i];
        if (!meshNode || !meshNode->mesh) continue;
        for (size_t d = 0; d < meshNode->mesh->skin_deformers.count; ++d) {
            const ufbx_skin_deformer* skin = meshNode->mesh->skin_deformers[d];
            if (!skin) continue;
            for (size_t c = 0; c < skin->clusters.count; ++c) {
                const ufbx_skin_cluster* cluster = skin->clusters[c];
                if (!cluster) continue;
                for (const ufbx_node* node = cluster->bone_node; node; node = node->parent) {
                    used.insert(node);
                }
            }
        }
    }
    std::vector<const ufbx_node*> bones;
    for (size_t i = 0; i < scene.nodes.count; ++i) {
        if (used.count(scene.nodes[i])) bones.push_back(scene.nodes[i]);
    }
    if (bones.size() > kMaxBones) throw std::runtime_error("too many skeleton nodes");
    return bones;
}

int rootMotionIndex(const std::vector<const ufbx_node*>& nodes) {
    for (std::string_view wanted : {"Bip001", "Root", "Hips"}) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (text(nodes[i]->name) == wanted) return static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i]->bone) return static_cast<int>(i);
    }
    return nodes.empty() ? -1 : 0;
}

struct Product {
    data::Mesh Mesh;
    data::Material Material;
    data::Skeleton Skeleton;
    data::Skin Skin;
    data::Clip Clip;
    bool HasClip = false;
};

void buildSkeleton(Product& product, const ufbx_scene& scene,
                   const std::vector<const ufbx_node*>& nodes,
                   std::string_view label, double scale) {
    auto& skeleton = product.Skeleton;
    skeleton.Label = label;
    skeleton.SourceUnitMeters = static_cast<float>(scale);
    skeleton.ImportScale = static_cast<float>(scale);
    skeleton.AxisRight = axis(scene.settings.axes.right);
    skeleton.AxisUp = axis(scene.settings.axes.up);
    skeleton.AxisFront = axis(scene.settings.axes.front);
    skeleton.RootMotionBoneIndex = rootMotionIndex(nodes);
    std::unordered_map<const ufbx_node*, int> indices;
    for (size_t i = 0; i < nodes.size(); ++i) indices[nodes[i]] = static_cast<int>(i);
    for (size_t i = 0; i < nodes.size(); ++i) {
        const ufbx_node* node = nodes[i];
        data::Bone bone;
        bone.Name = text(node->name);
        if (bone.Name.empty()) bone.Name = "__fbx_unnamed_" + std::to_string(i);
        const auto found = indices.find(node->parent);
        bone.ParentIndex = found == indices.end() ? -1 : found->second;
        bone.Translation = vec3(node->local_transform.translation, scale);
        bone.Rotation = quat(node->local_transform.rotation);
        bone.Scale = vec3(node->local_transform.scale);
        skeleton.Bones.push_back(std::move(bone));
    }
    if (skeleton.RootMotionBoneIndex >= 0) {
        skeleton.RootMotionBoneName = skeleton.Bones[skeleton.RootMotionBoneIndex].Name;
    }
    product.Skin.Label = label;
    for (const auto& bone : skeleton.Bones) {
        product.Skin.BoneNames.push_back(bone.Name);
        product.Skin.InverseBindMatrices.push_back(identityMatrix());
    }
}

std::vector<std::array<std::uint32_t, 4>> boneIndices(
        const ufbx_mesh& mesh, const std::unordered_map<const ufbx_node*, size_t>& nodeIndices,
        std::vector<std::array<float, 4>>& outWeights, data::Skin& outSkin,
        std::vector<bool>& bindingSet, double scale) {
    std::vector<std::array<std::uint32_t, 4>> indices(mesh.num_vertices);
    outWeights.resize(mesh.num_vertices);
    std::vector<std::vector<std::pair<std::uint32_t, double>>> all(mesh.num_vertices);
    for (size_t d = 0; d < mesh.skin_deformers.count; ++d) {
        const ufbx_skin_deformer* skin = mesh.skin_deformers[d];
        if (!skin) continue;
        for (size_t c = 0; c < skin->clusters.count; ++c) {
            const ufbx_skin_cluster* cluster = skin->clusters[c];
            if (!cluster || !cluster->bone_node) continue;
            const auto found = nodeIndices.find(cluster->bone_node);
            if (found == nodeIndices.end()) continue;
            const size_t bone = found->second;
            const data::Mat4 inverseBind = matrix(cluster->geometry_to_bone, scale);
            if (!bindingSet[bone]) {
                outSkin.InverseBindMatrices[bone] = inverseBind;
                bindingSet[bone] = true;
            } else {
                for (size_t element = 0; element < 16; ++element) {
                    const float previous = outSkin.InverseBindMatrices[bone].Elements[element];
                    const float current = inverseBind.Elements[element];
                    const float tolerance = 0.0001f * std::max({1.0f, std::abs(previous), std::abs(current)});
                    if (!std::isfinite(current) || std::abs(previous - current) > tolerance) {
                        throw std::runtime_error("shared bone has inconsistent inverse bind matrices");
                    }
                }
            }
            for (size_t w = 0; w < cluster->num_weights; ++w) {
                const std::uint32_t vertex = cluster->vertices[w];
                const double weight = cluster->weights[w];
                if (vertex < all.size() && std::isfinite(weight) && weight > 0.0) {
                    all[vertex].emplace_back(static_cast<std::uint32_t>(bone), weight);
                }
            }
        }
    }
    for (size_t v = 0; v < all.size(); ++v) {
        auto& weights = all[v];
        std::sort(weights.begin(), weights.end(), [](auto a, auto b) { return a.second > b.second; });
        const size_t count = std::min<size_t>(4, weights.size());
        double sum = 0.0;
        for (size_t i = 0; i < count; ++i) sum += weights[i].second;
        if (sum <= 0.0) continue;
        for (size_t i = 0; i < count; ++i) {
            indices[v][i] = weights[i].first;
            outWeights[v][i] = static_cast<float>(weights[i].second / sum);
        }
    }
    return indices;
}

void buildMesh(Product& product, const ufbx_scene& scene,
               const std::vector<const ufbx_node*>& bones,
               const TyeResourceImportRequestV1& request, double scale) {
    auto& result = product.Mesh;
    result.Label = product.Material.Label;
    const bool staticScene=bones.empty();
    std::unordered_map<const ufbx_node*, size_t> nodeIndices;
    for (size_t i = 0; i < bones.size(); ++i) nodeIndices[bones[i]] = i;
    std::unordered_map<const ufbx_material*, std::uint32_t> materials;
    std::vector<bool> bindingSet(bones.size(), false);
    for (size_t n = 0; n < scene.nodes.count; ++n) {
        if (n % 16 == 0) cancelled(request);
        const ufbx_node* node = scene.nodes[n];
        if (!node || !node->mesh) continue;
        const ufbx_mesh& mesh = *node->mesh;
        const auto normalMatrix=ufbx_matrix_for_normals(&node->geometry_to_world);
        const bool mirrored=staticScene&&ufbx_matrix_determinant(&node->geometry_to_world)<0;
        if (mesh.num_vertices > kMaxVertices || mesh.num_indices > kMaxVertices * 6 ||
            result.Indices.size() > kMaxVertices ||
            mesh.num_triangles > (kMaxVertices - result.Indices.size()) / 3) {
            throw std::runtime_error("FBX mesh exceeds importer vertex limit");
        }
        std::vector<std::array<float, 4>> weights;
        const auto indices = boneIndices(mesh, nodeIndices, weights, product.Skin, bindingSet, scale);
        tye::fbx_private::VertexIndex vertexIndex(result.Vertices, kMaxVertices, mesh.num_indices);
        auto emitPart = [&](const ufbx_mesh_part* part, std::uint32_t materialSlot,
                            const ufbx_material* material) {
            data::SubMesh sub;
            sub.Name = text(node->name);
            sub.FirstIndex = static_cast<std::uint32_t>(result.Indices.size());
            sub.MaterialIndex = materialSlot;
            const ufbx_texture* texture = baseColorTexture(material);
            const ufbx_vertex_vec2* uvLayer = materialUv(mesh, texture);
            const size_t faces = part ? part->face_indices.count : mesh.faces.count;
            for (size_t f = 0; f < faces; ++f) {
                if (f % 1024 == 0) cancelled(request);
                const size_t faceIndex = part ? part->face_indices[f] : f;
                if (faceIndex >= mesh.faces.count) throw std::runtime_error("invalid mesh face index");
                const ufbx_face face = mesh.faces[faceIndex];
                if (face.num_indices < 3) continue;
                std::vector<std::uint32_t> triangles((face.num_indices - 2) * 3);
                const std::uint32_t triangleCount = ufbx_triangulate_face(
                    triangles.data(), triangles.size(), &mesh, face);
                for (size_t corner = 0; corner < triangleCount * 3; ++corner) {
                    const size_t index = triangles[mirrored?corner/3*3+(2-corner%3):corner];
                    if (index >= mesh.num_indices) throw std::runtime_error("invalid mesh corner index");
                    const size_t logical = mesh.vertex_indices[index];
                    if (logical >= indices.size()) throw std::runtime_error("invalid logical vertex index");
                    data::Vertex vertex;
                    auto position=ufbx_get_vertex_vec3(&mesh.vertex_position,index);
                    auto normal=mesh.vertex_normal.exists?ufbx_get_vertex_vec3(&mesh.vertex_normal,index):ufbx_vec3{{{0, 1, 0}}};
                    if(staticScene){position=ufbx_transform_position(&node->geometry_to_world,position);
                        normal=ufbx_transform_direction(&normalMatrix,normal);
                        const auto length=std::sqrt(normal.x*normal.x+normal.y*normal.y+normal.z*normal.z);
                        if(length>0){normal.x/=length;normal.y/=length;normal.z/=length;}}
                    vertex.Position=vec3(position,scale);vertex.Normal=vec3(normal);
                    vertex.TexCoord = materialTexCoord(uvLayer, texture, index);
                    vertex.BoneIndices = indices[logical];
                    vertex.BoneWeights = weights[logical];
                    result.Indices.push_back(vertexIndex.Insert(
                        vertex, static_cast<std::uint32_t>(logical)));
                }
            }
            sub.IndexCount = static_cast<std::uint32_t>(result.Indices.size()) - sub.FirstIndex;
            if (sub.IndexCount) result.SubMeshes.push_back(std::move(sub));
        };
        if (mesh.material_parts.count) {
            for (size_t p = 0; p < mesh.material_parts.count; ++p) {
                const ufbx_mesh_part* part = &mesh.material_parts[p];
                const ufbx_material* material = part->index < node->materials.count
                    ? node->materials[part->index]
                    : part->index < mesh.materials.count ? mesh.materials[part->index] : nullptr;
                auto [found, inserted] = materials.try_emplace(material,
                    static_cast<std::uint32_t>(materials.size()));
                if (inserted) {
                    if (product.Material.Slots.size() >= 4096)
                        throw std::runtime_error("too many FBX material slots");
                    product.Material.Slots.push_back(materialSlot(material, found->second));
                }
                emitPart(part, found->second, material);
            }
        } else {
            auto [found, inserted] = materials.try_emplace(nullptr,
                static_cast<std::uint32_t>(materials.size()));
            if (inserted) {
                if (product.Material.Slots.size() >= 4096)
                    throw std::runtime_error("too many FBX material slots");
                product.Material.Slots.push_back(materialSlot(nullptr, found->second));
            }
            emitPart(nullptr, found->second, nullptr);
        }
    }
}

void buildClip(Product& product, const ufbx_scene& scene,
               const std::vector<const ufbx_node*>& nodes,
               const TyeResourceImportRequestV1& request, double scale) {
    if (!scene.anim_stacks.count || nodes.empty()) return;
    const ufbx_anim_stack* stack = scene.anim_stacks[0];
    if (!stack || !stack->anim) return;
    const double begin = stack->time_begin;
    const double duration = stack->time_end - begin;
    if (!std::isfinite(duration) || duration <= 0.0 ||
        duration * kSampleRate > kMaxSamplesPerTrack) {
        throw std::runtime_error("invalid animation duration");
    }
    auto& clip = product.Clip;
    clip.Label = text(stack->name);
    if (clip.Label.empty()) clip.Label = product.Skeleton.Label;
    clip.DurationSeconds = static_cast<float>(duration);
    clip.SampleRate = static_cast<float>(kSampleRate);
    clip.BoneCount = static_cast<std::uint32_t>(nodes.size());
    clip.RootMotionBoneIndex = product.Skeleton.RootMotionBoneIndex;
    clip.RootMotionBoneName = product.Skeleton.RootMotionBoneName;
    clip.SourceUnitMeters = product.Skeleton.SourceUnitMeters;
    clip.ImportScale = product.Skeleton.ImportScale;
    clip.AxisRight = product.Skeleton.AxisRight;
    clip.AxisUp = product.Skeleton.AxisUp;
    clip.AxisFront = product.Skeleton.AxisFront;
    const size_t frames = static_cast<size_t>(std::ceil(duration * kSampleRate)) + 1;
    std::vector<double> times;
    times.reserve(frames);
    times.push_back(0.0);
    for (size_t frame = 1; frame + 1 < frames; ++frame) {
        const double time = frame / kSampleRate;
        const float storedTime = static_cast<float>(time);
        if (storedTime > static_cast<float>(times.back()) &&
            storedTime < clip.DurationSeconds) times.push_back(time);
    }
    // Keep the actual end transform when the end and a regular sample round to
    // the same portable float timestamp (including a single extra FBX tick).
    times.push_back(duration);
    clip.Tracks.resize(nodes.size());
    for (size_t b = 0; b < nodes.size(); ++b) {
        cancelled(request);
        auto& track = clip.Tracks[b];
        track.BoneIndex = static_cast<std::uint32_t>(b);
        track.Samples.reserve(times.size());
        for (size_t frame = 0; frame < times.size(); ++frame) {
            if (frame % 256 == 0) cancelled(request);
            const double time = times[frame];
            const ufbx_transform transform = ufbx_evaluate_transform(
                stack->anim, nodes[b], begin + time);
            data::Sample sample;
            sample.TimeSeconds = static_cast<float>(time);
            sample.Translation = vec3(transform.translation, scale);
            sample.Rotation = quat(transform.rotation);
            sample.Scale = vec3(transform.scale);
            track.Samples.push_back(sample);
        }
    }
    if (clip.RootMotionBoneIndex >= 0) {
        const auto& samples = clip.Tracks[clip.RootMotionBoneIndex].Samples;
        const auto& first = samples.front().Translation;
        const auto& last = samples.back().Translation;
        clip.CycleDelta = {last.X - first.X, last.Y - first.Y, last.Z - first.Z};
    }
    product.HasClip = true;
}

std::uint32_t import(const TyeResourceImportRequestV1& request,
                     const TyeResourceImportSinkV1& sink,
                     tye::ResourceModuleError* error) {
    if (request.StructSize < sizeof(request) ||
        request.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        request.SourceContents.Data == nullptr || request.SourceContents.Size < 27 ||
        request.SourceContents.Size > kMaxSourceBytes ||
        sink.StructSize < sizeof(sink) || sink.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION) {
        tye::SetResourceModuleError(error, "fbx.request_invalid", "FBX importer received an invalid request or size.");
        return 0;
    }
    auto settings=tye::resource_author::ImportSettings(request,"tye.fbx",{"scale"});
    if(!settings){tye::SetResourceModuleError(error,settings.GetError().Code(),settings.GetError().Message());return 0;}
    auto multiplier=tye::resource_author::ImportNumber(settings.Value(),"scale",1,.001,1000);
    if(!multiplier){tye::SetResourceModuleError(error,multiplier.GetError().Code(),multiplier.GetError().Message());return 0;}
    cancelled(request);
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto started = std::chrono::steady_clock::now();
#endif
    Scene scene = load(request);
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto parsed = std::chrono::steady_clock::now();
#endif
    cancelled(request);
    if (scene->settings.axes.right != UFBX_COORDINATE_AXIS_POSITIVE_X ||
        scene->settings.axes.up != UFBX_COORDINATE_AXIS_POSITIVE_Y ||
        scene->settings.axes.front != UFBX_COORDINATE_AXIS_POSITIVE_Z) {
        tye::SetResourceModuleError(error, "fbx.axes_unsupported", "FBX axis basis is not the Stage 2 +X/+Y/+Z basis.");
        return 0;
    }
    const auto bones = usedBones(*scene);
    const auto source = tye::resource_author::Text(request.SourcePath);
    const std::string label = basename(source);
    const double sourceUnit = scene->settings.unit_meters;
    const double physicalUnit = std::isfinite(sourceUnit) && sourceUnit > 0.0 ? sourceUnit : 1.0;
    const double scale = physicalUnit*multiplier.Value();
    Product product;
    product.Material.Label = label;
    if(!bones.empty()){buildSkeleton(product, *scene, bones, label, scale);product.Skeleton.SourceUnitMeters=static_cast<float>(physicalUnit);}
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto skeletonBuilt = std::chrono::steady_clock::now();
#endif
    buildMesh(product, *scene, bones, request, scale);
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto meshBuilt = std::chrono::steady_clock::now();
#endif
    if(!bones.empty())buildClip(product, *scene, bones, request, scale);
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto clipBuilt = std::chrono::steady_clock::now();
#endif
    if (product.Mesh.Vertices.empty() || product.Mesh.SubMeshes.empty() ||
        product.Skin.BoneNames.size() != product.Skeleton.Bones.size()) {
        tye::SetResourceModuleError(error, "fbx.geometry_invalid", "FBX contains no usable mesh.");
        return 0;
    }
    cancelled(request);
    if (!tye::resource_author::AddEncoded(sink, "Mesh", data::MeshResourceData{}, &product.Mesh, error) ||
        !tye::resource_author::AddEncoded(sink, "Material", data::MaterialResourceData{}, &product.Material, error)) {
        return 0;
    }
    if(!bones.empty()&&(!tye::resource_author::AddEncoded(sink,"Skeleton",data::SkeletonResourceData{},&product.Skeleton,error)||
        !tye::resource_author::AddEncoded(sink,"Skin",data::SkinResourceData{},&product.Skin,error)))return 0;
    if (product.HasClip && !tye::resource_author::AddEncoded(
            sink, "Clip", data::ClipResourceData{}, &product.Clip, error)) {
        return 0;
    }
#if defined(TYE_FBX_IMPORT_PROFILE)
    const auto encoded = std::chrono::steady_clock::now();
    const auto milliseconds = [](auto begin, auto end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };
    std::fprintf(stderr, "FBX %s parse=%.3f skeleton=%.3f mesh=%.3f clip=%.3f encode=%.3f ms\n",
        label.c_str(), milliseconds(started, parsed), milliseconds(parsed, skeletonBuilt),
        milliseconds(skeletonBuilt, meshBuilt), milliseconds(meshBuilt, clipBuilt),
        milliseconds(clipBuilt, encoded));
#endif
    return 1;
}

} // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
        TyeResourceImporterV1* output, TyeResourceError* error) noexcept {
    if (!output || output->StructSize < sizeof(*output)) {
        tye::SetResourceModuleError(error, "fbx.host_invalid", "Importer output table is incomplete.");
        return 0;
    }
    static const TyeResourceString extensions[] = {{".fbx", 4}};
    *output = {sizeof(*output), TYE_RESOURCE_IMPORTER_VERSION, TYE_RESOURCE_IMPORTER_HASH,
        nullptr, {"tye.fbx", 7}, {"ufbx-0.21.2-indexed-3", 21}, {"1.0.0", 5},
        extensions, 1, 0,
        [](void*, const TyeResourceImportRequestV1* request, const TyeResourceImportSinkV1* sink,
           TyeResourceError* diagnostic) -> std::uint32_t {
            if (!request || !sink) {
                tye::SetResourceModuleError(diagnostic, "fbx.request_invalid", "Importer arguments are null.");
                return 0;
            }
            try {
                return import(*request, *sink, diagnostic);
            } catch (const std::exception& exception) {
                const std::string_view message(exception.what());
                if (message == "cancelled") {
                    tye::SetResourceModuleError(diagnostic, "resource.import_cancelled", "FBX import was cancelled.");
                } else {
                    tye::SetResourceModuleError(diagnostic, "fbx.import_failed", message);
                }
                return 0;
            } catch (...) {
                tye::SetResourceModuleError(diagnostic, "fbx.import_failed", "FBX importer failed.");
                return 0;
            }
        }, [](void*) {}};
    return 1;
}

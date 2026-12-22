#include "Scene.hpp"
#include <Ecs/control/EcsWorld.hpp>
#include <Transform/base/TransformWorld.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include "ContentDefinitions.hpp"
#include <fstream>

namespace {
using namespace tye;
using namespace scene_content;
using Definitions = workspace::ContentDefinitions;

std::string Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > 8 * 1024 * 1024)
        throw std::runtime_error("Missing, empty or oversized input: " + path.string());
    std::string data(static_cast<size_t>(size), '\0');
    if (!input.seekg(0).read(data.data(), size)) throw std::runtime_error("Incomplete read: " + path.string());
    return data;
}

template<class T> T Require(Result<T> result) {
    if (!result) throw std::runtime_error(std::string(result.GetError().Message()));
    return std::move(result).Value();
}

struct MaterialReader final : ResourceReader {
    std::string_view bytes;
    bool ReadBytes(void* dst, size_t count) noexcept override {
        if (count > bytes.size()) return false;
        if (count) std::memcpy(dst, bytes.data(), count);
        bytes.remove_prefix(count);
        return true;
    }
    size_t Remaining() const noexcept override { return bytes.size(); }
    std::uint32_t SourceSchemaVersion() const noexcept override { return 2; }
};

Result<void> StageCube(void* context, const PreparedEcs& ecs, const PreparedRecord& input) {
    auto valid = Definitions::ValidateCube(*input.Record);
    if (!valid) return valid;
    if (Definitions::CubeMaterial(*input.Record).Asset != *static_cast<const AssetId*>(context))
        return Result<void>::Failure("desktop.material", "Cube references a different material.");
    const render::StaticMeshRenderer component{};
    if (ecs.Api->Set(ecs.World, ecs.Token, render::StaticMeshRendererType, input.Target->Entity,
                     &component, sizeof(component)) != TYE_ECS_OK_V1)
        return Result<void>::Failure("desktop.mesh", "ECS rejected mesh.");
    return Result<void>::Success();
}

struct Extraction {
    ecs::World& entities;
    transform::World& transforms;
    SceneSnapshot& snapshot;
    template<class T>
    static std::uint32_t Collect(void* raw, const TyeEcsEntityV1* ids, const void* rows,
                                 std::uint32_t count, std::uint32_t stride) noexcept {
        auto& self = *static_cast<Extraction*>(raw);
        const auto api = transform_ecs::WorldApi(transform::Api());
        for (unsigned i = 0; i < count; ++i) {
            TyeTransformTrsV3 pose{};
            if (api.GetWorld(&self.transforms, &ecs::ReadApi(), &self.entities, ids[i], &pose) != 0)
                return 0;
            if constexpr (std::is_same_v<T, render::Light>) {
                render::Light light{};
                std::memcpy(&light, static_cast<const std::byte*>(rows) + stride*i, sizeof(light));
                self.snapshot.lights.emplace_back(pose, light);
            } else {
                self.snapshot.cubes.push_back(pose);
            }
        }
        return 1;
    }
};
} // namespace

SceneSnapshot LoadScene(const std::filesystem::path& assets) {
    using Light = render_ecs::Definition<render::Light>;
    const auto& definitions = Definitions::Get();
    auto source = std::make_shared<ContentSource>();
    source->Asset = {Require(DecodeAssetMetadata(Read(assets / "Scenes/Default.scene.tyemeta"))), {}};
    source->Revision = 1;
    source->Document = Require(DecodeContentText(Read(assets / "Scenes/Default.scene")));
    auto material = Require(DecodeAssetMetadata(Read(assets / "Materials/DefaultCube.material.tyemeta")));
    const auto bytes = Read(assets / "Materials/DefaultCube.material");
    MaterialReader reader;
    reader.bytes = bytes;
    render::MaterialData data{};
    if (!render::MaterialCodec{}.Deserialize(reader, {&data,sizeof(data),alignof(decltype(data))}, nullptr))
        throw std::runtime_error("Invalid DefaultCube.material");

    const std::array catalog{
        ecs::MakeComponentType<render::Light>(Light::Type, Light::Layout),
        ecs::MakeComponentType<render::StaticMeshRenderer>(render::StaticMeshRendererType, render::StaticMeshRendererLayout)};
    ecs::World entities(1,1,catalog);
    transform::World transforms(1,1);
    const ecs::EcsControlApi ecsApi{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,
        ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const transform::TransformControlApi transformApi{transform::Api(),nullptr,transform::AuthoringApi()};
    TransformParticipant pose{&transformApi,&transforms,{}};
    const std::array participants{pose.Interface()};
    const std::array bindings{
        TypeBinding{definitions.Types[0],1,nullptr,{}},
        Definitions::LightAdapter::Binding(definitions.LightFields),
        TypeBinding{definitions.Types[3],0,&StageCube,{render::StaticMeshRendererType,
            render::StaticMeshRendererLayout,1,sizeof(render::StaticMeshRenderer)},true}};
    BorrowedOwners owners{&ecsApi,&entities,&material,bindings,definitions.Ports,participants};
    SceneRuntime runtime(1,1);
    const auto handle = Require(runtime.Load(owners,source));
    SceneSnapshot snapshot;
    std::copy_n(data.Parameters.BaseColorFactor,3,snapshot.color.begin());
    snapshot.entities = entities.Count();
    snapshot.cubes.reserve(snapshot.entities);
    snapshot.lights.reserve(snapshot.entities);
    Extraction extraction{entities,transforms,snapshot};
    if (entities.VisitReadPage(render::StaticMeshRendererType,true,
            &Extraction::Collect<render::StaticMeshRenderer>,&extraction) ||
        entities.VisitReadPage(Light::Type,true,&Extraction::Collect<render::Light>,&extraction))
        throw std::runtime_error("Scene extraction failed");
    if (!runtime.Unload(owners,handle) || entities.Count())
        throw std::runtime_error("Scene did not release all entities");
    return snapshot;
}

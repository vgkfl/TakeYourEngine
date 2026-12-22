#pragma once
#include "Components.hpp"
#include "DefaultMaterial.hpp"
#include <SceneContent/include/Support/tye/scene_content/DomainParticipants.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentValidation.hpp>
#if defined(TYE_PROJECT_DISCOVERY_SCRIPTS)
#include <SceneContent/include/Support/tye/scene_content/ScriptAdapter.hpp>
#include <ProjectScripts.generated.hpp>
#endif
#include <deque>

namespace workspace {
struct ContentDefinitions final {
    using LightAdapter=tye::scene_content::ComponentAdapter<tye::render::Light,tye::render_ecs::Definition<tye::render::Light>>;
    using EnvironmentAdapter=tye::scene_content::ComponentAdapter<tye::render::Environment,tye::render_ecs::Definition<tye::render::Environment>>;
    using CameraAdapter=tye::scene_content::ComponentAdapter<tye::render_ecs::Camera,tye::render_ecs::Definition<tye::render_ecs::Camera>>;
    std::vector<tye::scene_document::FieldContract> LightFields=LightAdapter::Fields(),EnvironmentFields=EnvironmentAdapter::Fields();
    std::vector<tye::scene_document::FieldContract> CameraFields=CameraAdapter::Fields();
    std::array<tye::TypeId,1> TransformPorts{tye::MakeTypeId("tye.transform.command.propagate")};
    std::array<tye::TypeId,1> RenderPorts{tye::MakeTypeId("tye.project.render.prepare")};
    std::array<tye::scene_document::FieldContract,2> CubeFields{{{1,tye::scene_document::ValueKind::Uint32,0,0,true,"Primitive"},{2,tye::scene_document::ValueKind::Asset,0,0,true,"Material"}}};
    std::array<tye::TypeId,1> UiPorts{tye::MakeTypeId("tye.project.default_world.views")};
    std::deque<std::vector<tye::scene_document::FieldContract>> UiFields;
    std::vector<tye::scene_content::TypeBinding> UiBindings;
    std::deque<std::vector<tye::scene_document::FieldContract>> ScriptFields;
    std::vector<tye::scene_content::TypeBinding> ScriptBindings;
    std::vector<tye::scene_document::ContentTypeContract> Types;
    std::array<tye::TypeId,1> ScriptPorts{tye::MakeTypeId("tye.ecs.script.command.tick")};
    std::vector<tye::TypeId> Ports{TransformPorts[0],RenderPorts[0],UiPorts[0]};
    static tye::Result<void> ValidateCube(const tye::scene_document::ContentRecord& record){
        if(record.Fields.size()!=2 || record.Fields[0].Id!=1 || !std::holds_alternative<std::uint32_t>(record.Fields[0].Value) || std::get<std::uint32_t>(record.Fields[0].Value)!=1 ||
            record.Fields[1].Id!=2 || !std::holds_alternative<tye::scene_document::AssetReference>(record.Fields[1].Value) || !std::get<tye::scene_document::AssetReference>(record.Fields[1].Value).Asset.IsValid() ||
            std::get<tye::scene_document::AssetReference>(record.Fields[1].Value).Subresource!="Material")
            return tye::Result<void>::Failure("default_world.primitive_invalid","This project supports the authored Cube primitive recipe.");
        return tye::Result<void>::Success();
    }
    static tye::scene_document::AssetReference CubeMaterial(const tye::scene_document::ContentRecord& record){return std::get<tye::scene_document::AssetReference>(record.Fields[1].Value);}
    ContentDefinitions(){
        using namespace tye;using namespace scene_content;
        Types={LocalTransformContract(TransformPorts),LightAdapter::Contract(LightFields),EnvironmentAdapter::Contract(EnvironmentFields),
            scene_document::ContentTypeContract{render::StaticMeshRendererType,2,ContentSchema(render::StaticMeshRendererType,2,scene_document::RecordKind::Component,CubeFields),scene_document::RecordKind::Component,CubeFields,RenderPorts,"Static Mesh Renderer",&ValidateCube}};
        Types.push_back(CameraAdapter::Contract(CameraFields,UiPorts));
        std::apply([&]<class... T>(T...){([&]{using Adapter=ComponentAdapter<T,ui::components::UiDefinition<T>>;
            UiFields.push_back(Adapter::Fields());UiBindings.push_back(Adapter::Binding(UiFields.back(),UiPorts));Types.push_back(UiBindings.back().Contract);}(),...);},ui::components::AllUiComponentTypes{});
#if defined(TYE_PROJECT_DISCOVERY_SCRIPTS)
        tye::generated_script_data::VisitTypes([&]<class T>() {
            ScriptFields.push_back(tye::scene_content::ScriptFields(ecs_script::ScriptDefinition<T>::Fields));
            auto contract = ScriptContract<T>(ScriptFields.back(), ScriptPorts);
            ScriptBindings.push_back({contract, 2, nullptr, {}});
            Types.push_back(contract);
        });
        if (!ScriptBindings.empty()) Ports.push_back(ScriptPorts[0]);
#endif
    }
    static const ContentDefinitions& Get(){static const ContentDefinitions value;return value;}
    static tye::Result<void> ValidateEntityMetadata(const tye::scene_document::ContentDocument& document){return tye::scene_content::ValidateEntityNames(document,sizeof(ObjectName::Value)-1);}
    static std::uint32_t ValidateBytes(const char* bytes,std::uint64_t count,tye::abi::ModuleError* error)noexcept{
        try{const auto& definitions=Get();return tye::scene_content::ValidateSourceText(bytes,count,definitions.Types,definitions.Ports,sizeof(ObjectName::Value)-1,error);}
        catch(...){tye::abi::SetModuleError(error,"content.validation_catalog_failed","Could not prepare this project's author catalog.");return 0;}
    }
    static const tye::scene_content::ContentValidationApi Validation;
    // Explicit new-content recipe for author tools; runtime loading never
    // recreates these defaults when a source is absent or an entity is removed.
    static tye::scene_document::ContentDocument NewDefaultContent(){
        using namespace tye;using namespace scene_content;using namespace scene_document;
        const auto& d=Get();ContentDocument content;
        render::Light light{};light.Intensity=1.2f;
        const TyeTransformTrsV3 lightTrs{{0,3,0},{-.326f,.326f,.135f,.877f},{1,1,1}};
        const TyeTransformTrsV3 left{{-1,0,0},{0,0,0,1},{1,1,1}},right{{1,0,0},{0,.258819f,0,.965926f},{1,1,1}};
        const ContentRecord cube{d.Types[3].Type,d.Types[3].Version,d.Types[3].Schema,RecordKind::Component,true,{{1,std::uint32_t{1}},{2,AssetReference{{DefaultMaterial::MaterialAsset.High,DefaultMaterial::MaterialAsset.Low},"Material"}}}};
        content.Entities={{{1,2},{},"Directional Light",{LightAdapter::Capture(light),LocalTransformRecord(lightTrs)}},
            {{1,3},{},"Cube",{cube,LocalTransformRecord(left)}},{{1,4},{},"Cube (1)",{cube,LocalTransformRecord(right)}}};
        CanonicalizeContent(content);return content;
    }
};
inline const tye::scene_content::ContentValidationApi ContentDefinitions::Validation{
    sizeof(tye::scene_content::ContentValidationApi),tye::scene_content::ContentValidationApi::TyeCapabilityVersion,
    tye::scene_content::ContentValidationApi::TyeCapabilityContractHash,&ContentDefinitions::ValidateBytes};
} // namespace workspace

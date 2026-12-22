#pragma once
#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include <RenderEcs/include/Data/tye/render_ecs/Camera.hpp>
#include <Render/include/Support/tye/render/LightingValidation.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentFieldAccess.hpp>
#include <tuple>
namespace tye::render_ecs {
namespace fields=ecs::data;
template<class T>struct Definition;
template<> struct Definition<Camera> {
    static constexpr auto Type = CameraType, Layout = CameraLayout;
    static constexpr std::uint32_t Version = 1;
    static constexpr bool NativeSnapshot = false;
    static constexpr bool StableFieldsSnapshot = true;
    static constexpr auto StableName = "tye.render.camera", Name = "Camera";
    static constexpr std::array Fields{
        fields::Field{"Pipeline asset ID (high)", fields::FieldKind::Unsigned64, offsetof(Camera,PipelineHigh),1,true},
        fields::Field{"Pipeline asset ID (low)", fields::FieldKind::Unsigned64, offsetof(Camera,PipelineLow),2,true},
        fields::Field{"View identity", fields::FieldKind::Unsigned64, offsetof(Camera,View),3,true},
        fields::Field{"Enabled", fields::FieldKind::Boolean32, offsetof(Camera,Enabled),4,true},
        fields::Field{"Vertical FOV (rad)", fields::FieldKind::Float32, offsetof(Camera,VerticalFov),5,true},
        fields::Field{"Near", fields::FieldKind::Float32, offsetof(Camera,Near),6,true},
        fields::Field{"Far", fields::FieldKind::Float32, offsetof(Camera,Far),7,true},
        fields::Field{"Orthographic height (0 for perspective)", fields::FieldKind::Float32, offsetof(Camera,OrthographicHeight),8,true}};

    static bool Encode(const Camera& value, std::vector<std::uint8_t>& output) noexcept {
        return fields::Encode(value,Type,Version,Fields,output);
    }
    static bool Decode(std::span<const std::uint8_t> bytes, Camera& output) noexcept {
        return fields::Decode(bytes,Type,Version,Fields,output);
    }
    static const char* Help() noexcept {
        return "位置和朝向由 Transform 提供。启用前指定 View 与渲染配置资产。";
    }
};
template<>struct Definition<render::StaticMeshRenderer> {
    static constexpr auto Type=render::StaticMeshRendererType,Layout=render::StaticMeshRendererLayout;
    static constexpr std::uint32_t Version=1;static constexpr bool NativeSnapshot=false;
    static constexpr auto StableName="tye.render.static_mesh_renderer",Name="Static Mesh Renderer";
    static constexpr std::array Fields{fields::Field{"Source (runtime)",fields::FieldKind::Unsigned64,offsetof(render::StaticMeshRenderer,Source),1,false}};
    static const char* Help()noexcept{return "组件只持有资源句柄；Transform 和动画由项目 Pass 读取。";}
};
template<>struct Definition<render::SkinMeshRenderer> {
    static constexpr auto Type=render::SkinMeshRendererType,Layout=render::SkinMeshRendererLayout;
    static constexpr std::uint32_t Version=1;static constexpr bool NativeSnapshot=false;
    static constexpr auto StableName="tye.render.skin_mesh_renderer",Name="Skin Mesh Renderer";
    static constexpr std::array Fields{fields::Field{"Source (runtime)",fields::FieldKind::Unsigned64,offsetof(render::SkinMeshRenderer,Source),1,false}};
    static const char* Help()noexcept{return "组件只持有资源句柄；蒙皮输出由动画 Pass 保活。";}
};
template<>struct Definition<render::Light> {
    static constexpr bool DataAssetValue=true;
    static constexpr auto Type=MakeTypeId("tye.render.component.light"),Layout=MakeTypeId("tye.render.light.v1");
    static constexpr std::uint32_t Version=1;static constexpr bool NativeSnapshot=false;
    static constexpr auto StableName="tye.render.light",Name="Light";
    static constexpr std::array Fields{
        fields::Field{"Type (0 Directional, 1 Point, 2 Spot)",fields::FieldKind::Unsigned32,offsetof(render::Light,Kind),1,true},
        fields::Field{"Color",fields::FieldKind::Float3,offsetof(render::Light,Color),2,true},
        fields::Field{"Intensity",fields::FieldKind::Float32,offsetof(render::Light,Intensity),3,true},
        fields::Field{"Range",fields::FieldKind::Float32,offsetof(render::Light,Range),4,true},
        fields::Field{"Inner cosine",fields::FieldKind::Float32,offsetof(render::Light,InnerCos),5,true},
        fields::Field{"Outer cosine",fields::FieldKind::Float32,offsetof(render::Light,OuterCos),6,true},
        fields::Field{"Enabled",fields::FieldKind::Boolean32,offsetof(render::Light,Enabled),7,true}};
    static bool Validate(std::span<const std::byte> bytes)noexcept{if(bytes.size()!=sizeof(render::Light))return false;render::Light value;std::memcpy(&value,bytes.data(),sizeof(value));render::LightingView view{};view.Lights=&value;view.Count=1;return render::ValidLighting(view);}
    static const char* Help()noexcept{return "位置和方向使用 Transform；颜色范围 0–1。";}
};
template<>struct Definition<render::Environment> {
    static constexpr bool DataAssetValue=true;
    static constexpr auto Type=MakeTypeId("tye.render.component.environment"),Layout=MakeTypeId("tye.render.environment.v1");
    static constexpr std::uint32_t Version=1;static constexpr bool NativeSnapshot=false;
    static constexpr auto StableName="tye.render.environment",Name="Skybox";
    static constexpr std::array Fields{
        fields::Field{"Sky enabled",fields::FieldKind::Boolean32,offsetof(render::Environment,SkyEnabled),1,true},
        fields::Field{"Sky top",fields::FieldKind::Float3,offsetof(render::Environment,SkyTop),2,true},
        fields::Field{"Sky horizon",fields::FieldKind::Float3,offsetof(render::Environment,SkyHorizon),3,true},
        fields::Field{"Sky ground",fields::FieldKind::Float3,offsetof(render::Environment,SkyGround),4,true},
        fields::Field{"Exposure",fields::FieldKind::Float32,offsetof(render::Environment,Exposure),5,true},
        fields::Field{"Ambient intensity",fields::FieldKind::Float32,offsetof(render::Environment,AmbientIntensity),6,true}};
    static bool Validate(std::span<const std::byte> bytes)noexcept{if(bytes.size()!=sizeof(render::Environment))return false;render::LightingView view{};std::memcpy(&view.Sky,bytes.data(),sizeof(view.Sky));return render::ValidLighting(view);}
    static const char* Help()noexcept{return "颜色范围 0–1；曝光和环境强度范围 0–8。";}
};
using ComponentTypes=std::tuple<render::StaticMeshRenderer,render::SkinMeshRenderer,render::Light,render::Environment,Camera>;
}

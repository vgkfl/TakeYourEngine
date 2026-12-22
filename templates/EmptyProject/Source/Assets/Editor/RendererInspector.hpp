#pragma once
#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include <Render/include/Interface/tye/render/RenderScene.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentFieldAccess.hpp>
#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <Editor/include/Support/tye/editor/PropertyControls.hpp>
#include <Render/include/Support/tye/render/ShaderSchema.hpp>
#include <array>
#include <cstdio>
#include <string>
#include <vector>
#include "MaterialInspector.hpp"

namespace workspace_renderer {
using namespace tye;

// Read-only summaries need no authoring round-trip representation. Keep the
// copied float unchanged; display enough digits without binary float noise.
inline std::string SummaryFloat(float value) {
    char text[48]; std::snprintf(text, sizeof(text), "%.6g", value);
    return text;
}

// Project-owned copied presentation. No registry row, registration array,
// resource lease, renderer object or callback closure is stored here.
struct Description final {
    std::string Name, Address, SkeletonAddress;
    std::array<float,4> PreviewOrientation{0,0,0,1};
    std::array<std::string, render::InspectionMaterialPage> Materials, BaseColors;
    std::uint32_t SkeletonBones = 0, PoseBones = 0;
    std::uint64_t PoseTick = 0;
    bool Available = false, PoseAvailable = false, MappingValid = false;
};

inline bool ReadHandle(const TyeEcsReadApiV1& api, const void* world,
                       TyeEcsEntityV1 entity, bool skin, render::SourceHandle& output) {
    const TyeEcsComponentContractV1 expected{skin ? render::SkinMeshRendererType : render::StaticMeshRendererType,
        skin ? render::SkinMeshRendererLayout : render::StaticMeshRendererLayout, 1, sizeof(render::SourceHandle)};
    TyeEcsComponentContractV1 actual{};
    if (!api.ComponentContract || !api.VisitPage || !api.Alive || !api.Alive(world, entity) ||
        api.ComponentContract(world, expected.TypeId, &actual) != TYE_ECS_OK_V1 ||
        !ecs::data::SameContract(actual, expected)) return false;
    struct Capture {
        TyeEcsEntityV1 Entity; render::SourceHandle Value{}; bool Found = false, Invalid = false;
        static std::uint32_t Visit(void* raw, const TyeEcsEntityV1* entities, const void* rows,
                                   std::uint32_t count, std::uint32_t stride) noexcept {
            auto& self = *static_cast<Capture*>(raw);
            if (!entities || !rows || stride != sizeof(render::SourceHandle)) { self.Invalid = true; return 0; }
            for (std::uint32_t i = 0; i < count; ++i) if (ecs::data::SameEntity(entities[i], self.Entity)) {
                std::memcpy(&self.Value, static_cast<const std::byte*>(rows) + std::size_t{i} * stride, sizeof(self.Value));
                self.Found = true; return 0;
            }
            return 1;
        }
    } capture{entity};
    const auto status = api.VisitPage(world, expected.TypeId, 1, &Capture::Visit, &capture);
    if (!capture.Found || capture.Invalid || (status != TYE_ECS_OK_V1 && status != TYE_ECS_ABORTED_V1)) return false;
    output = capture.Value; return true;
}

struct Inspector final {
    render::SourceInspectionRequest Request{};
    render::SourceInspection Data{};
    render::Status Status = render::Status::NotFound;
    Description Project;
    struct MaterialRow final {
        render::MaterialInspection Data{};
        std::string Name, BaseColorAddress;
    };
    std::vector<MaterialRow> Materials;
    std::string MaterialStatus;
    bool Skinned = false, HasTransform = false, Backend = false, ComponentValid = false;
    std::uint64_t Key = 0;

    std::uint64_t Id(std::uint64_t field) const noexcept {
        auto hash = Key ^ (std::uint64_t{field} * 0x9e3779b97f4a7c15ull);
        return 0x5000000000000000ull | (hash & 0x0fffffffffffffffull);
    }
    void Capture(const TyeEcsReadApiV1& ecs, const void* world, TyeEcsEntityV1 entity, bool skin,
                 bool transform, const render::RenderControlApi* api, const void* renderInstance) {
        render::SourceHandle source{};
        ComponentValid = ReadHandle(ecs, world, entity, skin, source);
        const render::InstanceTarget target{(std::uint64_t{entity.Slot} << 32) | entity.Generation,
            (std::uint64_t{entity.WorldIndex} << 32) | entity.WorldGeneration};
        if (source != Request.Source || target != Request.Target || skin != Skinned) {
            Request = {}; Request.Source = source; Request.Target = target;
        }
        auto hash = 1469598103934665603ull;
        const std::array<std::uint64_t, 9> words{target.Low, target.High, source.Value, source.CodeGeneration,
            source.ModuleIndex, source.ModuleGeneration, source.WorldIndex, source.WorldGeneration, skin};
        for (auto word : words) { hash ^= word; hash *= 1099511628211ull; }
        Key = hash; Skinned = skin; HasTransform = transform; Project = {}; Data = {};
        Materials.clear(); MaterialStatus.clear(); Request.MaterialOffset = Request.RangeOffset = 0;
        Backend = api && api->InspectSource;
        Status = source.Value && ComponentValid && Backend
            ? api->InspectSource(renderInstance, &Request, &Data) : render::Status::NotFound;
        if (Status == render::Status::Ok) {
            for (std::uint32_t offset = 0; offset < Data.MaterialTotal;) {
                render::SourceInspection page = Data;
                if (offset) {
                    auto request = Request; request.MaterialOffset = offset;
                    if (api->InspectSource(renderInstance, &request, &page) != render::Status::Ok ||
                        page.Source != Data.Source || page.Version != Data.Version || page.MaterialTotal != Data.MaterialTotal) {
                        Materials.clear(); MaterialStatus = "材质描述已失效，请刷新"; break;
                    }
                }
                if (page.MaterialOffset != offset || !page.MaterialCount || page.MaterialCount > render::InspectionMaterialPage ||
                    page.MaterialCount > Data.MaterialTotal-offset) {
                    Materials.clear(); MaterialStatus = "材质描述不完整"; break;
                }
                for (std::uint32_t i = 0; i < page.MaterialCount; ++i) Materials.push_back({page.Materials[i],{}, {}});
                offset += page.MaterialCount;
            }
        }
    }
    void SetMaterialDescription(std::uint32_t index, std::string name, std::string address) {
        for (auto& row : Materials) if (row.Data.Index == index) { row.Name = std::move(name); row.BaseColorAddress = std::move(address); return; }
    }
    bool OnEvent(const editor::ButtonEvent& event, MaterialInspector* target = nullptr) {
        if(!target || event.Kind!=editor::ButtonEvent::Action::Activate || Status!=render::Status::Ok || !ComponentValid)return false;
        for(const auto& row:Materials)if(event.WidgetId==Id(10000ull+std::uint64_t(row.Data.Index)*128+90))
            return target->Select(Data.ResourceNamespace,row.Data.Asset.Asset);
        return false;
    }
    std::string State() const {
        if (!ComponentValid) return "组件契约不匹配 / 读取失败";
        if (!Request.Source.Value) return "未绑定";
        if (!Backend) return "后端未接入";
        if (Status == render::Status::NotFound) return "失效：资源已更新或退休";
        if (Status == render::Status::Invalid) return "失效：句柄代际或查询范围不匹配";
        if (Status == render::Status::Busy) return "查询暂不可用：Render 正在退出或繁忙";
        if (Status != render::Status::Ok) return "查询失败";
        return "资源有效（Render owner 已校验）";
    }
    void Build(editor::EditorWindowFrame& frame) const {
        if (frame.RemainingWidgets()<26) {
            frame.Add({Id(900),editor::Text,"Renderer详情超过当前控件预算；请切换单组件模式，大集合浏览待接入"});return;
        }
        const auto group = [&](std::uint64_t id, std::string_view name, std::uint32_t depth, bool open = true, std::string_view badge = {}, editor::WidgetIcon icon = editor::WidgetIcon::Cube) {
            editor::EditorWidget widget{Id(id), editor::Section, name, true, badge, 0, depth, false, false, open};
            widget.Icon=icon;frame.Add(widget);
        };
        const auto value = [&](std::uint64_t id, std::string_view name, const std::string& content, std::uint32_t depth = 0, editor::WidgetVisual visual=editor::WidgetVisual::Default) {
            editor::EditorWidget widget{Id(id), editor::Property, name, false, content.empty() ? "未提供" : std::string_view(content), 0, depth};
            widget.Visual=visual;frame.Add(widget);
        };
        const auto number = [&](std::uint64_t id, std::string_view name, auto n, std::uint32_t depth = 0) {
            value(id, name, std::to_string(n), depth);
        };
        const auto text = [&](std::uint64_t id, std::string_view content, std::uint32_t depth = 0) {
            editor::EditorWidget note{Id(id),editor::Text,content,true,{},0,depth};note.Visual=editor::WidgetVisual::Note;frame.Add(note);
        };
        const auto preview=[&](std::uint32_t kind,std::uint32_t material=0){
            const auto& h=Request.Source;
            return Status==render::Status::Ok?editor::WidgetPreview{h.Value,h.CodeGeneration,
                {h.ModuleIndex,h.ModuleGeneration},{h.WorldIndex,h.WorldGeneration},kind,material,kind==1?Project.PreviewOrientation:std::array<float,4>{0,0,0,1}}:editor::WidgetPreview{};
        };
        group(1, Skinned ? "Skin Mesh Renderer" : "Static Mesh Renderer", 0, true, "资源");
        const auto name = Project.Available && !Project.Name.empty() ? Project.Name : "渲染资源";
        editor::EditorWidget resource{Id(2),editor::ResourceReference,"模型",false,name};
        resource.Visual=editor::WidgetVisual::ResourceField;resource.AssetPreview=preview(1);
        resource.Help=MaterialInspector::Display(Project.Address.empty()?"程序生成网格 · 无资产文件":std::string_view(Project.Address));frame.Add(resource);
        if (Status == render::Status::Ok) {
            group(60, "材质槽", 1, true, "共享资源");
            number(61, "绑定数量", Data.MaterialTotal, 1);
            if (!MaterialStatus.empty()) text(62, MaterialStatus, 1);
            for (std::size_t i = 0; i < Materials.size(); ++i) {
                if (frame.RemainingWidgets() < 24) {
                    text(64, std::to_string(Materials.size()-i)+" 个材质绑定未展示：当前帧预算不足",1); break;
                }
                const auto& row=Materials[i];const auto& material=row.Data;
                const auto base=10000ull+std::uint64_t(material.Index)*128;
                const std::string name=*material.Asset.Name?material.Asset.Name:!row.Name.empty()?row.Name:
                    i<Project.Materials.size()&&!Project.Materials[i].empty()?Project.Materials[i]:"未命名材质";
                const bool navigable=render::ValidReference(material.Asset.Asset,true);
                const auto index=std::to_string(material.Index);
                editor::EditorWidget reference{Id(base+90),editor::ResourceReference,index,navigable,name,0,1};
                reference.Visual=editor::WidgetVisual::ResourceField;reference.AssetPreview=preview(2,material.Index);
                reference.Help=navigable?MaterialInspector::Display(material.Asset.Asset.Source):std::string_view("材质资产身份未提供");frame.Add(reference);
            }
            group(400, "本实体覆盖", 1, false);
            value(401, "持久作者记录", "未提供", 1);
            frame.Add({Id(402), editor::Button, "编辑本实体覆盖", false, {}, 0, 1});
        }
        group(500, "运行诊断", 1, false);
        value(3, "模型来源", Project.Address, 1);
        value(4, "资源状态", State(), 1);
        value(501, "本地 Transform", HasTransform ? "可用" : "缺失", 1);
        number(502, "句柄 Value", Request.Source.Value, 1); number(503, "代码代际", Request.Source.CodeGeneration, 1);
        value(504, "模块 index / generation", std::to_string(Request.Source.ModuleIndex) + " / " + std::to_string(Request.Source.ModuleGeneration), 1);
        value(505, "World index / generation", std::to_string(Request.Source.WorldIndex) + " / " + std::to_string(Request.Source.WorldGeneration), 1);
        if (Status == render::Status::Ok) {
            number(506, "资源 Namespace", Data.ResourceNamespace, 1); number(507, "资源 Identity", Data.Identity, 1);
            number(508, "资源版本", Data.Version, 1); number(509, "World 最近接受快照", Data.AcceptedSnapshot, 1);
            value(510, "实体最近接受快照", Data.TargetPresent ? "包含此实体与此资源" : "未包含此实体与此资源", 1);
            value(511, "瞬时覆盖数量", Data.TargetPresent ? std::to_string(Data.OverrideCount) : "未提供", 1);
            if (Skinned) {
                value(515, "当前实体输出", Project.Available && Project.PoseAvailable ? std::to_string(Project.PoseBones) : "未提供",1);
                value(516, "当前映射", !Project.Available ? "未提供" : !Project.PoseAvailable ? "pose 缺失" : !Project.MappingValid ? "映射未通过校验" : "项目映射校验通过",1);
            }
        }
        value(512, "实体 draw call / GPU 时间", "未提供", 1);
        text(514, "接受快照不表示GPU完成", 1);
    }
};
} // namespace workspace_renderer

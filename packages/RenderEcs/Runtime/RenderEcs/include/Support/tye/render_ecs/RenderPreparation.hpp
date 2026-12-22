#pragma once
#include <RenderEcs/include/Support/tye/render_ecs/ComponentTraits.hpp>
#include <Render/include/Interface/tye/render/RenderScene.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <vector>
#include <stdexcept>
namespace tye::render_ecs {
using namespace render;
inline constexpr TypeId PreparePort=MakeTypeId("tye.project.render.prepare");
struct PrepareCommand final {
    // Runs in the project during the first publication. Shader source added
    // by this function must live through PublishGpuGraph (e.g. a literal).
    using ConfigureGraph = bool (*)(ForwardGraph&) noexcept;
    // Project-owned producers can append procedural instances to the same
    // snapshot as ECS data. The callable never crosses the Render interface.
    using AppendInstances = std::function<void(const RenderControlApi&, void*,
                                               std::vector<PreparedInstance>&)>;

    enum class GraphPublication { World, PerView };
    explicit PrepareCommand(ConfigureGraph configureGraph = nullptr, std::uint64_t graphVersion = 1,
        GraphPublication publication = GraphPublication::World, AppendInstances append = {}) noexcept
        : _configureGraph(configureGraph), _graphVersion(graphVersion), _publication(publication),
          _append(std::move(append)) {}

    using StaticJob=decltype(ecs::Job("Render.Static").Read<StaticMeshRenderer>());
    using SkinJob=decltype(ecs::Job("Render.Skin").Read<SkinMeshRenderer>());
    StaticJob::Binding Statics;
    SkinJob::Binding Skins;
    ControlBinding<RenderControlApi> Render;
    ControlBinding<ecs::EcsControlApi> Ecs;
    transform::TransformDataBinding Transform;
    bool GraphPublished=false,SkipForMeasurement=false;
    Result<void> Bind(CommandBindContext& context){
        const auto* mode=std::getenv("TYE_TEST_STAGE2_RENDER_MODE");
        const auto* trace=std::getenv("TYE_TEST_STAGE2_FRAME_TIMING_TRACE");
        SkipForMeasurement=mode && std::string_view(mode)=="logic-only" && trace && *trace;
        auto& world=context.Get<WorldContext>();
        auto r=context.Write(world.Get<RenderControlApi>());
        auto e=context.Read(world.Get<ecs::EcsControlApi>());
        auto t=Transform.Bind(context);
        if(!r || !e || !t)return Result<void>::Failure("render.prepare_bind","Render preparation providers are missing.");
        Render=std::move(r).Value();Ecs=std::move(e).Value();
        auto statics=ecs::Job("Render.Static").Read<StaticMeshRenderer>().Build(context,Statics);
        if(!statics)return statics;
        return ecs::Job("Render.Skin").Read<SkinMeshRenderer>().Build(context,Skins);
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        if(SkipForMeasurement)return CommandResult::Success();
        try {
            auto rb=context.Write(Render);auto eb=context.Read(Ecs);auto tb=Transform.Borrow(context);
            if(!rb || !eb || !tb)throw std::runtime_error("Render preparation borrow failed");
            auto r=std::move(rb).Value();auto e=std::move(eb).Value();auto t=std::move(tb).Value();
            const auto* ew=e.Api().GetWorld(e.Instance());
            if(_publication == GraphPublication::World && !GraphPublished){
                const auto* trace=std::getenv("TYE_TEST_STAGE2_FRAME_TIMING_TRACE");
                const auto* option=std::getenv("TYE_TEST_RENDER_SHADOWS");
                const bool shadows=!(trace && *trace && option && std::string_view(option)=="0");
                ForwardGraph graph(shadows);
                if (_configureGraph && !_configureGraph(graph))
                    throw std::runtime_error("Project GPU graph configuration rejected");
                const auto view = graph.View(shadows, _graphVersion);
                if(r.Api().PublishGpuGraph(r.Instance(),&view)!=Status::Ok)
                    throw std::runtime_error("Project GPU graph rejected");
                GraphPublished=true;
            }
            std::vector<PreparedInstance> draws;
            auto statics=Statics.ForEachBatch(context,[&](const auto& batch){
                for(auto row:batch.Rows()){
                    const auto source=batch.template Read<StaticMeshRenderer>(row).Source;
                    if(!source.Value)continue;
                    if(draws.size()==MaxDrawItems)throw std::length_error("Render instance budget");
                    const auto entity=batch.At(row).Entity();
                    std::uint32_t duplicate=0;
                    if(e.Api().Query.Contains(ew,SkinMeshRendererType,entity,&duplicate)!=TYE_ECS_OK_V1 || duplicate)
                        throw std::runtime_error("An entity cannot have both renderer types");
                    TyeTransformTrsV3 world{};
                    if(t.GetWorld(e,entity,world)!=TYE_TRANSFORM_OK_V3)
                        throw std::runtime_error("Mesh Transform missing");
                    const auto q=world.Rotation;const float x=q.X,y=q.Y,z=q.Z,w=q.W;
                    const float norm=x*x+y*y+z*z+w*w;
                    if(!std::isfinite(norm) || norm<1e-12f)throw std::runtime_error("Invalid mesh rotation");
                    const float s=2/norm;
                    PreparedInstance draw{};draw.Instance.Source=source;draw.Instance.Enabled=1;
                    draw.Instance.Order=entity.Slot;
                    const float matrix[16]{
                        (1-s*(y*y+z*z))*world.Scale.X,s*(x*y+w*z)*world.Scale.X,s*(x*z-w*y)*world.Scale.X,0,
                        s*(x*y-w*z)*world.Scale.Y,(1-s*(x*x+z*z))*world.Scale.Y,s*(y*z+w*x)*world.Scale.Y,0,
                        s*(x*z+w*y)*world.Scale.Z,s*(y*z-w*x)*world.Scale.Z,(1-s*(x*x+y*y))*world.Scale.Z,0,
                        world.Position.X,world.Position.Y,world.Position.Z,1};
                    std::copy_n(matrix,16,draw.Instance.WorldFromLocal);
                    draw.Target={(std::uint64_t{entity.Slot}<<32)|entity.Generation,
                        (std::uint64_t{entity.WorldIndex}<<32)|entity.WorldGeneration};
                    draw.InstanceGroup=1;draws.push_back(draw);
                }
            });
            if(!statics)return CommandResult::Fatal(statics.GetError().Code(),statics.GetError().Message());
            auto skins=Skins.Each(context,[](TyeEcsEntityV1,const SkinMeshRenderer& skin){
                if(skin.Source.Value)throw std::runtime_error("This World requires an animation Pass for its skin renderer");
            });
            if(!skins)return CommandResult::Fatal(skins.GetError().Code(),skins.GetError().Message());
            if (_append) _append(r.Api(), r.Instance(), draws);
            if (draws.size() > MaxDrawItems) throw std::length_error("Render instance budget");
            const PreparedSnapshot snapshot{sizeof(PreparedSnapshot),draws.empty()?nullptr:draws.data(),
                static_cast<std::uint32_t>(draws.size())};
            // Render validates scoped handles, resolves immutable resources and
            // copies the borrowed batch/palette before returning.
            if(r.Api().PublishSnapshot(r.Instance(),&snapshot)!=Status::Ok)
                throw std::runtime_error("Prepared resource snapshot rejected");
            return CommandResult::Success();
        } catch(const std::exception& error){return CommandResult::Fatal("render.prepare_failed",error.what());}
        catch(...){return CommandResult::Fatal("render.prepare_failed","Render preparation failed without publication.");}
    }
private:
    ConfigureGraph _configureGraph;
    std::uint64_t _graphVersion;
    GraphPublication _publication;
    AppendInstances _append;
};
} // namespace tye::render_ecs

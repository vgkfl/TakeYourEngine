#pragma once
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>

namespace tye::scene_channels {
class Selector {
    CapabilityLeaseData lease;
    const editor::SceneChannelsApi* api=nullptr;
public:
    void Bind(CommandBindContext& context) {
        using A=editor::SceneChannelsApi;
        auto acquired=context.RequireCapabilityData({A::Id,1,sizeof(A),A::Contract});
        if (acquired) {
            lease=std::move(acquired).Value();
            api=static_cast<const A*>(lease.Interface);
        }
    }
    unsigned Read(WorldHandle world) const noexcept { return api ? api->Read(world) : 0; }
};

// Mirror the actual forward layer mask and shadow map, without sky or post processing.
inline render::Status Publish(const render::GpuGraphView& source, unsigned channel,
                              const render::RenderControlApi& api,void* control,
                              std::uint64_t view) noexcept {
    using namespace render;
    if (!channel || channel>9 || !api.PublishViewGpuGraph || !control || !view ||
        !source.Passes || source.PassCount>MaxGpuPasses || !source.Resources ||
        source.ResourceCount>MaxGpuResources) return Status::Invalid;
    const GpuPass *geometry=nullptr,*shadow=nullptr;
    for(unsigned i=0;i<source.PassCount;++i) {
        auto& pass=source.Passes[i];
        if(pass.Operation==GpuOperation::Forward && !geometry) geometry=&pass;
        if(pass.Operation==GpuOperation::DirectionalShadow) shadow=&pass;
    }
    if (!geometry) return Status::Invalid;
    const bool shadows=shadow && geometry->SampleDepth==shadow->Depth;
    ForwardGraph diagnostic(shadows);
    if(shadows) {
        diagnostic.Passes[0].DrawLayers=shadow->DrawLayers;
        for(unsigned i=0;i<source.ResourceCount;++i) if(source.Resources[i].Id==shadow->Depth) {
            diagnostic.Resources[2].Width=source.Resources[i].Width;
            diagnostic.Resources[2].Height=source.Resources[i].Height;
        }
    }
    auto graph=diagnostic.View();
    auto& forward=diagnostic.Passes[shadows?3:2];
    forward.DrawLayers=geometry->DrawLayers;
    forward.Parameters[0]=float(channel);
    forward.DependsOn[0]=1;
    const unsigned sky=shadows?2:1;
    diagnostic.Passes[sky]=forward;
    diagnostic.Passes[sky+1]=diagnostic.Passes[sky+2];
    --graph.PassCount;
    graph.Identity=(MakeTypeId("tye.scene.channels") ^ (source.Identity*1099511628211ull) ^ channel);
    if (!graph.Identity) graph.Identity=channel;
    graph.Version=source.Version;
    return api.PublishViewGpuGraph(control,view,&graph);
}
}

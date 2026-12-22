#pragma once
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include "DefaultPipeline.hpp"

namespace workspace {
class PassPreview {
    tye::CapabilityLeaseData Lease;
    const tye::editor::PassAuthorApi* Api=nullptr;
    std::uint64_t Seen=0;
    std::size_t Index=SIZE_MAX;
    std::optional<tye::render_pipeline::PreparedPipeline> Current;
public:
    void Bind(tye::CommandBindContext& context) {
        using A=tye::editor::PassAuthorApi;
        auto lease=context.RequireCapabilityData({A::Id,1,sizeof(A),A::Contract});
        if (lease) {
            Lease=std::move(lease).Value();
            Api=static_cast<const A*>(Lease.Interface);
        }
    }
    const auto& Read(std::size_t index,const tye::render_pipeline::PreparedPipeline& built,
                     const tye::render::RenderControlApi& render,void* control,std::uint64_t view,bool published) noexcept {
        using namespace tye;
        if (!Api || view!=2 || !published) return built;
        const auto name=default_pipeline::Pipelines[index].Name;
        try {
            std::map<std::string,std::string,std::less<>> snapshot;
            auto version=Api->Read({name.data(),name.size()},Seen,&snapshot,
                [](void* ctx,const editor::PassSource* sources,std::uint32_t count) noexcept {
                    auto& out=*static_cast<decltype(snapshot)*>(ctx);
                    try {
                        for (std::uint32_t i=0;i<count;++i) {
                            auto [k,v]=sources[i];
                            out.emplace(std::string(k.Data,k.Size),std::string(v.Data,v.Size));
                        }
                    } catch (...) {out.clear();}
                });
            if (version!=Seen) {
                Seen=version;
                auto resolve=[&](std::string_view key)->std::optional<std::string_view> {
                    auto it=snapshot.find(key);
                    if (it==snapshot.end()) return std::nullopt;
                    return it->second;
                };
                auto result=render_pipeline::PreparedPipeline::Prepare(resolve(name).value_or(""),
                    MakeTypeId(std::string(name)+".preview."+std::to_string(version)),version,resolve,default_pipeline::Types(),
                    {default_pipeline::Pipelines[index].High,default_pipeline::Pipelines[index].Low});
                std::string_view message;
                if (!result) message=result.GetError().Message();
                else if (!result.Value().CompatiblePreview(built)) message="新增控制器或原生能力需要重新构建";
                else if (result.Value().Publish(render,control,view)!=render::Status::Ok)
                    message="预览编译失败，保留上一次画面";
                else {
                    Current.emplace(std::move(result).Value());
                    Index=index;
                    message="已应用到 Scene";
                }
                Api->Report({message.data(),message.size()});
            }
        } catch (...) {
            constexpr std::string_view failure="预览失败，保留上一次画面";
            Api->Report({failure.data(),failure.size()});
        }
        return Current && Index==index?*Current:built;
    }
};
}

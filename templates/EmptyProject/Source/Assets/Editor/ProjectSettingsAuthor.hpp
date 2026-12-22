#pragma once
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>

namespace workspace_renderer {
class ProjectSettingsAuthor final {
    tye::CapabilityLeaseData Lease;
    tye::project::abi::ProjectSettingsApi Api;
    tye::project::abi::ProjectSessionHandle Session;
    tye::project::abi::ProjectSettingsView Baseline;
    std::string Name,Status;
    bool History=true,Dirty=false,Allowed=true;
    static constexpr std::uint64_t NameId=0x76001,HistoryId=0x76002,Save=0x76003,Reload=0x76004;
    static std::string_view Clip(std::string_view value){auto size=std::min(value.size(),std::size_t{tye::editor::MaxTextBytes});if(size<value.size())while(size && (static_cast<unsigned char>(value[size])&0xc0u)==0x80u)--size;return value.substr(0,size);}
    void Read(){
        tye::project::abi::ProjectSettingsView values;tye::abi::ModuleError error{};
        if(!Api.Read || !Api.Read(Api.Context,Session,&values,&error) || values.StructSize<sizeof(values) || !values.Revision || values.RetainHistory>1 ||
            values.Reserved0 || values.Reserved1 || !std::memchr(values.Name,0,sizeof(values.Name))){Status=std::string(tye::scene_content::FileError(error,"Project settings are unavailable; the draft is retained.").Message());return;}
        Baseline=values;Name=values.Name;History=values.RetainHistory!=0;Dirty=false;
    }
public:
    tye::Result<void> Bind(tye::CommandBindContext& context){
        using namespace tye;
        const auto* author=static_cast<const project::abi::ProjectAuthorContextV1*>(context.Resolve(StableTypeIdOf<project::abi::ProjectAuthorContextV1>()));
        auto* capabilities=static_cast<CapabilityContext*>(context.Resolve(StableTypeIdOf<CapabilityContext>()));
        if(!author || !capabilities)return Result<void>::Failure("project.settings_context_missing","Project settings require the original project session context.");
        auto settings=capabilities->AcquireDataForOwner({project::abi::ProjectSettingsApi::TyeCapabilityId,project::abi::ProjectSettingsApi::TyeCapabilityVersion,
            sizeof(Api),project::abi::ProjectSettingsApi::TyeCapabilityContractHash},author->Manager);
        if(!settings)return Result<void>::Failure(settings.GetError());auto value=std::move(settings).Value();
        if(value.Owner!=author->Manager || !value.Lifetime || !value.Interface || value.InterfaceSize<sizeof(Api) || value.Version!=project::abi::ProjectSettingsApi::TyeCapabilityVersion || value.ContractHash!=project::abi::ProjectSettingsApi::TyeCapabilityContractHash)
            return Result<void>::Failure("project.settings_provider_mismatch","Project settings differ from the original session provider.");
        auto api=*static_cast<const project::abi::ProjectSettingsApi*>(value.Interface);
        if(api.StructSize<sizeof(api) || api.Reserved || !api.Context || !api.Read || !api.Write)return Result<void>::Failure("project.settings_provider_invalid","The original settings provider is incomplete.");
        Lease=std::move(value);Api=api;Session=author->Session;Read();return Result<void>::Success();
    }
    void SetWritePermission(bool value)noexcept{Allowed=value;}
    bool Unsaved()const noexcept{return Dirty;}
    bool OnEvent(const tye::editor::ButtonEvent& event){
        using namespace tye;using A=editor::ButtonEvent::Action;
        if(event.WidgetId==NameId && event.Kind==A::EditText){Name.assign(event.Text,event.TextSize);Dirty=Name!=Baseline.Name || History!=(Baseline.RetainHistory!=0);return true;}
        if(event.WidgetId==HistoryId && event.Kind==A::Activate){History=!History;Dirty=Name!=Baseline.Name || History!=(Baseline.RetainHistory!=0);return true;}
        if(event.WidgetId==Reload && event.Kind==A::Activate){Read();if(!Dirty)Status="已重新载入项目设置";return true;}
        if(event.WidgetId==Save && event.Kind==A::Activate){
            if(!Allowed){Status="停止播放后再保存项目设置；草稿保留";return true;}
            if(Name.size()>=sizeof(Baseline.Name)){Status="项目名称过长；草稿保留";return true;}
            auto candidate=Baseline;candidate.RetainHistory=History;std::memset(candidate.Name,0,sizeof(candidate.Name));std::memcpy(candidate.Name,Name.data(),Name.size());
            project::abi::ProjectSettingsWriteStatus result{};abi::ModuleError error{};
            if(!Api.Write || !Api.Write(Api.Context,Session,&candidate,&result,&error)){Status=std::string(scene_content::FileError(error,"Project settings could not be saved; the draft is retained.").Message());return true;}
            if(result!=project::abi::ProjectSettingsWriteStatus::Committed){Status=result==project::abi::ProjectSettingsWriteStatus::Stale?"项目设置保存冲突；文件与草稿保留":"项目设置暂未保存；草稿保留";return true;}
            Read();if(!Dirty)Status="项目设置已保存；名称在下次打开项目时显示";return true;
        }
        return false;
    }
    void Build(tye::editor::EditorWindowFrame& frame){
        tye::editor::EditorPanel ui(frame);ui.Section(0x76000,"项目设置");ui.TextField(NameId,"项目名称",Name);
        ui.Toggle(HistoryId,"保留构建历史",History);ui.Button(Save,"保存项目设置",Api.Write && Baseline.Revision);
        ui.Button(Reload,Dirty?"放弃项目设置草稿并重新载入":"重新载入项目设置",Api.Read!=nullptr);
        if(!Status.empty())ui.Label(0x76005,Clip(Status));
    }
};
}

#pragma once
#include "MaterialAuthor.hpp"
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include "DefaultPipeline.hpp"

namespace workspace_renderer {
class PassAuthor {
    using Bridge=tye::editor::PassAuthorApi;
    using Json=tye::json::Json;
    using File=tye::scene_content::ObservedFile;
    tye::project::AuthoringAccess Access;
    tye::CapabilityLeaseData Lease;
    const Bridge* Api=nullptr;
    std::optional<File> Source;
    std::string Path,Message,Instance;
    std::size_t Position=0;
    static std::string_view Clip(std::string_view text) {
        auto n=std::min<std::size_t>(text.size(),tye::editor::MaxTextBytes);
        while (n<text.size() && n && (static_cast<unsigned char>(text[n])&192)==128) --n;
        return text.substr(0,n);
    }
    std::vector<std::pair<std::string,std::string>> Fields;
    bool Published=false;
    static constexpr std::uint64_t Base=0x78000;
    static constexpr std::string_view Root="Source/Assets/Rendering/";
    void Report(std::string_view message) {
        Message=message;
        if (Api) Api->Report({Message.data(),Message.size()});
    }
    void Open() {
        Source.reset();
        Fields.clear();Position=0;
        auto read=File::Read(Access,Path);
        if (!read) {Report(read.GetError().Message()); return;}
        auto object=tye::render_assets::DecodeObject(read.Value().Bytes,Path);
        if (!object) {Report(object.GetError().Message());return;}
        for (auto& [key,value]:object.Value()) {
            if (key=="passes" && value.AsArray()) {
                for (const auto& pass:*value.AsArray()) {
                    auto& item=Fields.emplace_back("passes","");
                    tye::json::AppendJson(item.second,pass);
                }
            } else {
                auto& item=Fields.emplace_back(key,"");
                tye::json::AppendJson(item.second,value);
            }
        }
        Source.emplace(std::move(read).Value());
    }
    std::string Encode() {
        Json::Object root;
        Json::Array passes;
        for (auto& [key,text]:Fields) {
            Json value(nullptr);std::string error;
            if (!tye::json::Parser(text).Parse(value,error)) {Report("请检查字段格式 "+key);return {};}
            if (key=="passes") passes.push_back(std::move(value));
            else root.emplace(key,std::move(value));
        }
        if (!passes.empty()) root.emplace("passes",Json(std::move(passes)));
        std::string data;
        tye::json::AppendJson(data,Json(std::move(root)));
        return data+"\n";
    }
    bool Validate(const std::string& data,bool preview) {
        using namespace tye;
        if ((preview && !Api) || data.empty()) return false;
        auto decoded=render_assets::DecodeObject(data,Path);
        if (!decoded) {Report(decoded.GetError().Message());return false;}
        if (Path.ends_with(".pass.json")) {
            const auto* enabled=json::Find(decoded.Value(),"enabled");
            if (!enabled || !enabled->AsBool()) {Report("enabled 必须是 true 或 false");return false;}
        }
        std::map<std::string,std::string,std::less<>> snapshot;
        auto resolve=[&](std::string_view key)->std::optional<std::string_view> {
            if (auto it=snapshot.find(key);it!=snapshot.end()) return it->second;
            if (key.empty() || key.starts_with("/") || key.find("..")!=key.npos || key.find('\\')!=key.npos) return {};
            std::string path=std::string(Root)+std::string(key);
            if (path==Path) return snapshot.emplace(key,data).first->second;
            auto read=File::Read(Access,path);
            if (read && read.Value().Exists) return snapshot.emplace(key,read.Value().Bytes).first->second;
            if (auto bytes=workspace::default_pipeline::Resource(key);bytes && workspace::default_pipeline::PackageSource(key))
                return snapshot.emplace(key,*bytes).first->second;
            return {};
        };
        bool sent=false;
        for (const auto& file:workspace::default_pipeline::Pipelines) {
            auto name=file.Name;
            auto source=resolve(name);
            if (!source) continue;
            if (Path.ends_with(".pipeline.json") && name!=std::string_view(Path).substr(Root.size())) continue;
            if (Path.ends_with(".pass.json") && source->find(std::string_view(Path).substr(Root.size()))==source->npos) continue;
            auto plan=render_pipeline::PreparedPipeline::Prepare(*source,1,1,resolve,workspace::default_pipeline::Types());
            if (!plan) {Report(plan.GetError().Message());return false;}
            if (!preview) continue;
            std::vector<editor::PassSource> entries;
            for (auto& [k,v]:snapshot) entries.push_back({{k.data(),k.size()},{v.data(),v.size()}});
            sent=Api->Preview({name.data(),name.size()},entries.data(),entries.size());
            break;
        }
        if (preview) Report(sent?"预览已提交，结果见 Project":"请将实例接入 Scene 当前管线");
        return !preview || sent;
    }
public:
    std::string Navigate;
    bool Active=false,Dirty=false;
    void Bind(tye::CommandBindContext& context) {
        auto found=context.RequireCapabilityData({Bridge::Id,1,sizeof(Bridge),Bridge::Contract});
        if (found) {
            Lease=std::move(found).Value();
            Api=static_cast<const Bridge*>(Lease.Interface);
        }
    }
    void Bind(tye::project::AuthoringAccess access) {Access=std::move(access);}
    void Update(bool allowed) {
        if (!Api) return;
        if (!Published) {
            std::vector<tye::editor::DirectoryPanelText> types;
            for (auto& type:workspace::default_pipeline::Types()) types.push_back({type.Name.data(),type.Name.size()});
            Published=Api->Menu(types.data(),types.size());
        }
        tye::editor::PassRequest request{};
        if (!Api->Take(&request)) return;
        if (!allowed || Dirty) {Report("请停止播放并先保存当前草稿");return;}
        std::string path=request.Path;
        if (!path.starts_with(Root) || !path.ends_with(".pass.json") || path.find("..")!=path.npos) {
            Report("请选择 Rendering 目录中的实例路径");return;
        }
        for (auto& type:workspace::default_pipeline::Types()) if (type.Name==request.Type) {
            auto instance=type.Instantiate();
            if (!instance) {Report(instance.GetError().Message());return;}
            std::string data;
            tye::json::AppendJson(data,Json(std::move(instance).Value()));
            auto result=CreateRenderAssetPair(Access,path,data+"\n");
            if (!result) {Report(result.GetError().Message());return;}
            Navigate=path;
            Instance=path.substr(Root.size());
            Report("已创建 "+path);
            return;
        }
        Report("Pass 类型已变化，请刷新项目");
    }
    bool Handles(std::string_view path) const {
        return path.starts_with(Root) && (path.ends_with(".pass.json") || path.ends_with(".pipeline.json"));
    }
    void Select(std::string_view path) {
        Active=Handles(path);
        if (!Active || Path==path) return;
        if (Dirty) {Report("请先保存或放弃 "+Path);Navigate=Path;return;}
        Path=path;Message.clear();Open();
    }
    bool Event(const tye::editor::ButtonEvent& event,bool allowed) {
        using A=tye::editor::ButtonEvent::Action;
        auto key=event.WidgetId-Base;
        if (!Active || key>=512) return false;
        if (event.Kind==A::EditText && key==12) {Instance.assign(event.Text,event.TextSize);return true;}
        if (event.Kind==A::EditText && key>=16 && key-16<Fields.size()) {
            Fields[key-16].second.assign(event.Text,event.TextSize);Dirty=true;
        }
        if (event.Kind!=A::Activate && key!=15) return true;
        if (key==1) {Dirty=false;Message.clear();Open();return true;}
        if (key==15 && !Fields.empty()) {
            for (auto& [field,value]:Fields) if (field=="enabled") {
                value=value=="true"?"false":"true";Dirty=true;
            }
            return true;
        }
        if (!Source || !allowed) {Report("请停止播放后再操作");return true;}
        if (key==2) Validate(Encode(),true);
        if (key>=5 && key<=11 && Position<Fields.size()) {
            auto& [field,text]=Fields[Position];
            if (field!="passes") return true;
            bool next=Position+1<Fields.size() && Fields[Position+1].first=="passes";
            if (key==5 && Position) --Position;
            if (key==6 && next) ++Position;
            if (key==7 && Position) {std::swap(Fields[Position-1],Fields[Position]);--Position;Dirty=true;}
            if (key==8 && next) {std::swap(Fields[Position+1],Fields[Position]);++Position;Dirty=true;}
            if (key==11 && (Position || next)) {
                Fields.erase(Fields.begin()+Position);
                if (!next) --Position;
                Dirty=true;
            }
            if ((key==9 || key==10) && !Instance.empty()) {
                Json current(nullptr);std::string error,id;
                if (!tye::json::Parser(text).Parse(current,error) || !current.AsObject() ||
                    !tye::json::RequiredString(*current.AsObject(),"id",id)) {Report("请先修正当前步骤的 id");return true;}
                if (key==10) id=std::filesystem::path(Instance).stem().stem().string();
                Json::Object replacement;
                replacement.emplace("instance",Json(Instance));
                replacement.emplace("id",Json(id));
                std::string encoded;tye::json::AppendJson(encoded,Json(std::move(replacement)));
                if (key==9) text=encoded;
                else Fields.insert(Fields.begin()+Position,{"passes",encoded});
                Dirty=true;
            }
        }
        if (key==3) {
            auto data=Encode();
            if (!Validate(data,false)) return true;
            auto prepared=Source->Prepare(data);
            if (!prepared) {Report(prepared.GetError().Message());return true;}
            auto result=Source->Commit();
            if (!result || result.Value().Status!=tye::project::abi::AuthorFileWriteStatus::Committed) {
                Source->CancelPreparation();Report("保存冲突，已保留草稿");return true;
            }
            Dirty=false;Open();Report("已保存渲染配置");
        }
        return true;
    }
    void Build(tye::editor::EditorWindowFrame& frame) {
        tye::editor::EditorPanel ui(frame);
        ui.Heading(Base,Path.ends_with(".pass.json")?"Pass 实例":"渲染管线",Dirty?"未保存":"");
        ui.Button(Base+2,"应用到 Scene 预览",Api && bool(Source));
        ui.Button(Base+3,"保存",Dirty);
        ui.Button(Base+1,"重新载入");
        if (!Message.empty()) ui.Label(Base+4,Clip(Message));
        if (Path.ends_with(".pipeline.json") && Position<Fields.size() && Fields[Position].first=="passes") {
            const bool next=Position+1<Fields.size() && Fields[Position+1].first=="passes";
            ui.Section(Base+13,"步骤");
            ui.TextField(Base+12,"实例路径",Clip(Instance));
            ui.Label(Base+14,Clip(Fields[Position].second));
            ui.Button(Base+5,"上一步",Position>0);
            ui.Button(Base+6,"下一步",next);
            ui.Button(Base+7,"向前移动",Position>0);
            ui.Button(Base+8,"向后移动",next);
            ui.Button(Base+9,"替换当前步骤",!Instance.empty());
            ui.Button(Base+10,"插入到当前步骤前",!Instance.empty());
            ui.Button(Base+11,"移除当前步骤",Position || next);
        }
        for (const auto& [field,value]:Fields)
            if (field=="enabled") ui.Toggle(Base+15,"启用",value=="true");
        std::uint64_t i=0;
        for (auto& [key,value]:Fields) {
            const auto id=Base+16+i++;
            if (key=="enabled" || (key=="passes" && i-1!=Position)) continue;
            if (value.size()>tye::editor::MaxTextBytes || key=="type" || key=="operation" || key=="schemaVersion" || key=="native")
                ui.Property(id,Clip(key),Clip(value));
            else ui.TextField(id,Clip(key),value);
        }
    }
};
}

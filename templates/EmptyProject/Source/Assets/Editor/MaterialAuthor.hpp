#pragma once
#include "DefaultPipeline.hpp"
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>
#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <Render/include/Interface/tye/render/AssetResourceView.hpp>
#include <Editor/include/Support/tye/editor/EditorValue.hpp>
#include <deque>
#include <optional>
#include <cstdlib>
#include <cstdio>
#include <set>
#include <tuple>
#if __has_include(<ImageView/include/Interface/tye/image/ImageView.h>)
#include <ImageView/include/Interface/tye/image/ImageView.h>
#define TYE_MATERIAL_AUTHOR_IMAGE_VIEW 1
#endif

namespace workspace_renderer {
inline tye::Result<void> CreateRenderAssetPair(const tye::project::AuthoringAccess& access,const std::string& path,std::string_view bytes){
    using namespace tye;
    if(!path.ends_with(".material") && !path.ends_with(".shader") && !path.ends_with(".pass.json"))return Result<void>::Failure("render.asset_path_invalid","Choose a new project-relative .material or .shader path.");
    project::abi::ProjectAssetPath location;abi::ModuleError error{};
    if(!access.Assets.LocatePath || !access.Assets.LocatePath(access.Assets.Context,access.Session,{path.data(),path.size()},&location,&error))
        return Result<void>::Failure(scene_content::FileError(error,"The new render asset must belong to the committed project asset root."));
    auto source=scene_content::ObservedFile::Read(access,path);if(!source)return Result<void>::Failure(source.GetError());
    auto metadata=scene_content::ObservedFile::Read(access,path+".tyemeta");if(!metadata)return Result<void>::Failure(metadata.GetError());
    if(source.Value().Exists || metadata.Value().Exists)return Result<void>::Failure("render.asset_exists","The new render asset or its metadata already exists; both original files are retained.");
    project::abi::ProjectAssetId identity;
    if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&identity,&error))return Result<void>::Failure(scene_content::FileError(error,"Could not propose a new render asset identity."));
    auto meta=project::EncodeProjectAssetMetadata(identity);if(!meta)return Result<void>::Failure(meta.GetError());
    const std::array changes{
        project::abi::AuthorFileChange{source.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(bytes.data()),bytes.size()},
        project::abi::AuthorFileChange{metadata.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(meta.Value().data()),meta.Value().size()}};
    return scene_content::ApplyAuthorFiles(access,changes);
}
// Project-owned author draft. Render validates/encodes the portable material;
// ProjectManager alone observes, prepares and atomically publishes its file.
class MaterialAuthor final:public tye::scene_content::ContentEditorExtension {
    using Material=tye::render::MaterialData;
public:
    struct Reader final:tye::ResourceReader {
        std::string_view Bytes;std::size_t Offset=0;std::uint32_t Version;
        explicit Reader(std::string_view bytes,std::uint32_t version=2):Bytes(bytes),Version(version){}
        bool ReadBytes(void* output,std::size_t count)noexcept override{if(count>Remaining())return false;if(count)std::memcpy(output,Bytes.data()+Offset,count);Offset+=count;return true;}
        std::size_t Remaining()const noexcept override{return Bytes.size()-Offset;}
        std::uint32_t SourceSchemaVersion()const noexcept override{return Version;}
    };
    struct Writer final:tye::ResourceWriter {
        std::string Bytes;
        bool WriteBytes(const void* input,std::size_t count)noexcept override{
            if(count>4096-Bytes.size())return false;
            try{Bytes.append(static_cast<const char*>(input),count);return true;}catch(...){return false;}
        }
    };
    static std::uint32_t ValidateAsset(tye::TypeId type,const char* bytes,std::uint64_t count,const tye::scene_content::ContentResourcePrepareApi* resources,tye::abi::ModuleError* error)noexcept{
        using namespace tye;
        const auto reject=[&](std::string_view code,std::string_view message){abi::SetModuleError(error,code,message);return 0u;};
        try{
            if(type!=MakeTypeId(Material::TyeStableTypeName) || !bytes || !count || count>4096 || !resources || resources->StructSize<sizeof(*resources) || resources->InterfaceVersion!=scene_content::ContentResourcePrepareApi::Version || resources->ContractHash!=scene_content::ContentResourcePrepareApi::Contract || !resources->Context || !resources->Read)
                return reject("material.dependency_request_invalid","Material dependency validation requires its complete original portable source and Host capture service.");
            Reader reader({bytes,static_cast<std::size_t>(count)});Material material;render::MaterialCodec codec;ResourceModuleError decoded{};
            if(!codec.Deserialize(reader,{&material,sizeof(material),alignof(Material)},&decoded))return reject(decoded.Code,decoded.Message);
            scene_content::ContentResourceRequest request;request.AssetHigh=material.Shader.High;request.AssetLow=material.Shader.Low;request.StableType=MakeTypeId(render::ShaderData::TyeStableTypeName);
            std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",material.Shader.Subresource);request.View={render::ShaderViewId,render::ShaderViewLayout,render::AssetViewVersion,0};
            render::ShaderData shader;
            if(!resources->Read(resources->Context,&request,&shader,+[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
                if(!view || view->StructSize<sizeof(*view) || !revision || view->ArrayCount!=1 || !view->Arrays[0].Data || view->Arrays[0].Count!=1 || view->Arrays[0].StrideBytes!=sizeof(render::ShaderData) || view->Arrays[0].ExtentBytes!=sizeof(render::ShaderData) ||
                    view->Arrays[0].Layout.ArrayId!=render::AssetRecordId || view->Arrays[0].Layout.ElementFormat!=render::ShaderViewLayout || view->Arrays[0].Layout.ElementBytes!=sizeof(render::ShaderData) || view->Arrays[0].Layout.Alignment!=alignof(render::ShaderData)){
                    abi::SetModuleError(error,"material.shader_view_invalid","The original Shader provider returned an incompatible portable record.");return 0;}
                std::memcpy(raw,view->Arrays[0].Data,sizeof(render::ShaderData));return 1;
            },error))return 0;
            if(!render::ValidShader(shader) || !render::ValidMaterialData(material) || material.ShaderInterface!=shader.InterfaceHash)return reject("material.shader_contract_mismatch","The proposed material does not match its original Shader parameter contract.");
            std::set<std::tuple<std::uint64_t,std::uint64_t,std::string>> outputs;std::uint64_t residentBytes=0;
            for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot)if(material.Textures[slot].IsValid()){
                const auto& asset=material.Textures[slot];const bool color=render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb;
                if(std::string_view(asset.Subresource)!=(color?"Image":"LinearImage"))return reject("material.image_output_invalid","Choose the explicit color or linear PNG output required by this material slot.");
                if(!outputs.emplace(asset.High,asset.Low,asset.Subresource).second)continue;
#ifdef TYE_MATERIAL_AUTHOR_IMAGE_VIEW
                struct Capture {std::uint64_t Capacity,Bytes=0;std::uint32_t Format;};Capture capture{render::MaxResidentImageBytes-residentBytes,0,color?TYE_IMAGE_FORMAT_RGBA8_SRGB:TYE_IMAGE_FORMAT_RGBA8_LINEAR};
                request={};request.AssetHigh=asset.High;request.AssetLow=asset.Low;request.StableType=MakeTypeId("tye.image.rgba8");std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",asset.Subresource);request.View={TYE_IMAGE_VIEW_ID,TYE_IMAGE_VIEW_LAYOUT_HASH,TYE_IMAGE_VIEW_VERSION,0};
                if(!resources->Read(resources->Context,&request,&capture,+[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
                    const auto invalid=[&]{abi::SetModuleError(error,"material.image_view_invalid","The original PNG output has an incompatible format, extent or bounded pixel array.");return 0u;};
                    if(!view || view->StructSize<sizeof(*view) || !revision || view->ArrayCount!=2)return invalid();
                    const TyeResourceViewArrayV1* info=nullptr;const TyeResourceViewArrayV1* pixels=nullptr;
                    for(std::uint32_t i=0;i<2;++i){const auto& row=view->Arrays[i];if(row.Layout.ArrayId==TYE_IMAGE_INFO_ARRAY_ID)info=&row;else if(row.Layout.ArrayId==TYE_IMAGE_PIXEL_ARRAY_ID)pixels=&row;}
                    if(!info || !pixels || !info->Data || info->Count!=1 || info->StrideBytes!=sizeof(TyeImageInfoV1) || info->ExtentBytes!=sizeof(TyeImageInfoV1) || info->Layout.ElementFormat!=TYE_IMAGE_INFO_FORMAT || info->Layout.ElementBytes!=sizeof(TyeImageInfoV1) || info->Layout.Alignment!=alignof(TyeImageInfoV1) ||
                        !pixels->Data || pixels->StrideBytes!=1 || pixels->Count!=pixels->ExtentBytes || pixels->Layout.ElementFormat!=TYE_IMAGE_PIXEL_FORMAT || pixels->Layout.ElementBytes!=1 || pixels->Layout.Alignment!=1)return invalid();
                    TyeImageInfoV1 header;std::memcpy(&header,info->Data,sizeof(header));auto& capture=*static_cast<Capture*>(raw);
                    if(!header.Width || !header.Height || header.RowBytes!=std::uint64_t{header.Width}*4 || header.Format!=capture.Format || pixels->Count!=std::uint64_t{header.RowBytes}*header.Height || pixels->Count>capture.Capacity)return invalid();
                    capture.Bytes=pixels->Count;return 1;
                },error))return 0;
                residentBytes+=capture.Bytes;
#else
                return reject("material.image_provider_missing","Enable the Image package and rebuild these author tools before assigning PNG dependencies.");
#endif
            }
            if(error)*error={};return 1;
        }catch(const std::exception& exception){return reject("material.dependency_validation_failed",exception.what());}
        catch(...){return reject("material.dependency_validation_failed","Could not retain the bounded original material dependency validation.");}
    }
private:
    tye::project::AuthoringAccess Access;
    std::optional<tye::scene_content::ObservedFile> File;
    Material Draft{},Baseline{};
    std::vector<Material> Undo,Redo;
    std::deque<std::string> Strings;
    std::string Path,Selected,Status,Attempted,NewPath,PendingSelection,DefaultShader,NewShaderPath;
    std::array<std::string,tye::render::TextureSlotCount> NewTexturePaths;
    std::string ShaderPath;
    std::array<std::string,tye::render::TextureSlotCount> TexturePaths;
    tye::scene_content::ContentPublishApi Publisher;
    tye::ModuleGenerationOwner Producer;
    tye::scene_content::ContentPublishTicket Publication;
    bool PublicationHandled=false,PublicationSaved=false;
    bool Active=false,Dirty=false,Stale=false,Prepared=false;
    static constexpr std::uint64_t Save=0x71001,Revert=0x71002,UndoId=0x71003,RedoId=0x71004,OpenSelected=0x71005;
    static constexpr std::uint64_t Alpha=0x71006,Sided=0x71007,Shader=0x71008,ParameterBase=0x71100,TextureBase=0x71200;
    static constexpr std::uint64_t SaveAsPath=0x71013,SaveAs=0x71014;
    static constexpr std::uint64_t Create=0x71015;
    static constexpr std::uint64_t CreationShaderPath=0x71016;
    static constexpr std::uint64_t CancelPublication=0x71017;
    static constexpr std::uint64_t CreationTexturePath=0x71300;
    using Layout=tye::render_pipeline::PreparedPipeline::MaterialLayout;
    struct RouteChoice {
        tye::render::PipelineId Pipeline;
        Layout Info;
        std::string Name;
    };
    std::vector<RouteChoice> Routes;
    std::string RouteShader,RouteMessage;
    static constexpr std::uint64_t RoutesId=0xA4000,AddRoute=0xA5000,EditRoute=0xA6000;
    void RefreshRoutes() {
        using namespace tye;
        Routes.clear();RouteShader=ShaderPath;RouteMessage.clear();
        auto input=scene_content::ObservedFile::Read(Access,ShaderPath);
        if (!input || !input.Value().Exists) { RouteMessage="无法读取当前 Shader";return; }
        auto shader=render::DecodeShaderSource(input.Value().Bytes);
        if (!shader) { RouteMessage="Shader 声明无效";return; }
        const auto& tags=shader.Value().PassTags;
        if (!tags.Count) { RouteMessage="当前 Shader 未声明 Pass 标签";return; }
        std::map<std::string,std::string,std::less<>> cache;
        auto resolve=[&](std::string_view key)->std::optional<std::string_view> {
            if(auto it=cache.find(key);it!=cache.end())return it->second;
            if(key.empty() || key.front()=='/' || key.find("..")!=key.npos || key.find('\\')!=key.npos)return {};
            auto file=scene_content::ObservedFile::Read(Access,"Source/Assets/Rendering/"+std::string(key));
            if(file && file.Value().Exists)return cache.emplace(key,file.Value().Bytes).first->second;
            if(workspace::default_pipeline::PackageSource(key))return workspace::default_pipeline::Resource(key);
            return {};
        };
        for(const auto& asset:workspace::default_pipeline::Pipelines) {
            auto source=resolve(asset.Name);
            if(!source)continue;
            render::PipelineId id{asset.High,asset.Low};
            auto plan=render_pipeline::PreparedPipeline::Prepare(*source,1,1,resolve,workspace::default_pipeline::Types(),id);
            if (!plan) {RouteMessage=std::string(asset.Name)+" 的布局暂不可用";continue;}
            for(const auto& layout:plan.Value().MaterialLayouts()) {
                if(std::find(tags.Entries,tags.Entries+tags.Count,layout.Target)==tags.Entries+tags.Count)continue;
                const std::string title=layout.Tag+":"+std::to_string(layout.Target.Slot);
                if(!FindRoute({},layout.Target))Routes.push_back({{},layout,title+" · 所有管线"});
                else for(auto& common:Routes) {
                    if (common.Pipeline!=render::PipelineId{} || common.Info.Target!=layout.Target)continue;
                    // Only expose keys shared by every matching layout as universal controls.
                    common.Info.Source="共用参数";
                    for(auto& f:common.Info.Fields)
                        if(f.Id && std::none_of(layout.Fields.begin(),layout.Fields.end(),
                            [&](const auto& other){return other.Id==f.Id;}))f={};
                }
                std::string_view name=asset.Name;
                if(name.ends_with(".pipeline.json"))name.remove_suffix(14);
                Routes.push_back({id,layout,title+" · "+std::string(name)});
            }
        }
        if(Routes.empty() && RouteMessage.empty())RouteMessage="没有匹配的已启用 Pass 材质";
    }
    const RouteChoice* FindRoute(tye::render::PipelineId id,tye::render::ShaderPassTag target) const {
        for(const auto& r:Routes)if(r.Pipeline==id && r.Info.Target==target)return &r;
        return nullptr;
    }
    static int FieldIndex(const tye::render::PassOverride& row,tye::TypeId key) {
        for(int j=0;j<4;++j)if(row.Fields[j]==key)return j;
        return -1;
    }
    bool HandleRoute(const tye::editor::ButtonEvent& e) {
        using namespace tye;
        using Action=editor::ButtonEvent::Action;
        if(e.WidgetId<RoutesId || e.WidgetId>=EditRoute+render::MaxPassOverrides*32)return false;
        if(!File || Prepared)return true;
        if(e.WidgetId==RoutesId+1 && e.Kind==Action::Activate){RefreshRoutes();return true;}
        Material next=Draft;
        auto& values=next.PassValues;
        if(e.WidgetId>=AddRoute && e.WidgetId<EditRoute && e.Kind==Action::Activate) {
            auto i=e.WidgetId-AddRoute;
            if(i>=Routes.size() || values.Count>=render::MaxPassOverrides)return true;
            const auto& route=Routes[i];
            values.Rows[values.Count++]={route.Pipeline,route.Info.Target};
            Change(next);return true;
        }
        if(e.WidgetId<EditRoute)return true;
        unsigned index=(e.WidgetId-EditRoute)/32,action=(e.WidgetId-EditRoute)%32;
        if(index>=values.Count)return true;
        auto& row=values.Rows[index];
        if(action==1 && e.Kind==Action::Activate) {
            for(unsigned i=index+1;i<values.Count;++i)values.Rows[i-1]=values.Rows[i];
            values.Rows[--values.Count]={};
        } else if(action>=12 && action<16 && e.Kind==Action::Activate) {
            row.Fields[action-12]=0;row.Values[action-12]=0;
        } else {
            auto* route=FindRoute(row.Pipeline,row.Target);
            if(!route || action<4 || action>=8 || e.Kind!=Action::EditText)return true;
            const auto id=route->Info.Fields[action-4].Id;
            if(!id)return true;
            int pos=FieldIndex(row,id);
            if(pos<0)pos=FieldIndex(row,0);
            if(pos<0){Status="请先清除已失效的字段";return true;}
            editor::EditorValue parsed;
            if(!editor::ParseEditorValue(editor::FloatField,{e.Text,e.TextSize},parsed)){
                Status="Pass 参数需要有效数值";return true;
            }
            row.Fields[pos]=id;row.Values[pos]=parsed.Floats[0];
        }
        Change(next);return true;
    }
    void BuildRoutes(tye::editor::EditorWindowFrame& frame,bool busy) {
        using namespace tye;
        editor::EditorPanel ui(frame);
        if(RouteShader!=ShaderPath)RefreshRoutes();
        const auto& values=Draft.PassValues;
        ui.Section(RoutesId,"Pass 材质覆盖",Own(std::to_string(values.Count)+" / "+std::to_string(render::MaxPassOverrides)));
        auto button=[&](std::uint64_t id,std::string_view text,unsigned depth){
            editor::EditorWidget b{id,editor::Button,text,!busy};b.Depth=depth;frame.Add(b);
        };
        button(RoutesId+1,"刷新管线布局",1);
        if(!RouteMessage.empty())ui.Property(RoutesId+2,"布局",Display(RouteMessage),{.Enabled=false,.Depth=1});
        for(unsigned i=0;i<Routes.size() && values.Count<render::MaxPassOverrides;++i) {
            const auto& choice=Routes[i];
            if (std::none_of(choice.Info.Fields.begin(),choice.Info.Fields.end(),[](const auto& f){return bool(f.Id);}))continue;
            if(std::any_of(values.Rows,values.Rows+values.Count,[&](const auto& r){
                return r.Pipeline==choice.Pipeline && r.Target==choice.Info.Target;}))continue;
            button(AddRoute+i,Display(Own("＋ "+choice.Name)),1);
        }
        for(unsigned i=0;i<values.Count;++i) {
            const auto& row=values.Rows[i];
            const auto* route=FindRoute(row.Pipeline,row.Target);
            const auto base=EditRoute+32*i;
            ui.Section(base,route?Display(route->Name):Own("未匹配的覆盖 "+std::to_string(i+1)),
                       route?Display(route->Info.Source):"保留原值",editor::WidgetIcon::Cube,1);
            bool used[4]{};
            if(route) for(unsigned j=0;j<4;++j) {
                const auto& f=route->Info.Fields[j];if(!f.Id)continue;
                int at=FieldIndex(row,f.Id);
                float v=f.Default;std::string source="默认";
                if(row.Pipeline!=render::PipelineId{}) {
                    for(unsigned k=0;k<values.Count;++k) {
                        const auto& fallback=values.Rows[k];
                        if(fallback.Pipeline!=render::PipelineId{} || fallback.Target!=row.Target)continue;
                        int slot=FieldIndex(fallback,f.Id);
                        if(slot>=0){v=fallback.Values[slot];source="通用";}
                    }
                }
                if(row.Pipeline==render::PipelineId{} && at<0) {
                    for(const auto& choice:Routes)if(choice.Info.Target==row.Target)
                        for(const auto& other:choice.Info.Fields)
                            if(other.Id==f.Id && other.Default!=v)source="各管线默认";
                }
                if(at>=0){used[at]=true;v=row.Values[at];source="覆盖";}
                ui.TextField(base+4+j,Own(f.Name+" · "+source),source=="各管线默认"?std::string_view{}:Own(Number(v)),{.Enabled=!busy,.Depth=2});
                if(at>=0)button(base+12+at,Own("重置 "+f.Name),2);
            }
            for(unsigned k=0;k<4;++k)if(!used[k] && row.Fields[k])
                button(base+12+k,Own("清除失效字段 "+std::to_string(k+1)+"  ("+Number(row.Values[k])+")"),2);
            button(base+1,"移除此项覆盖",2);
        }
    }
    static bool Same(const Material& a,const Material& b){
        Writer left,right;return tye::render::asset_codec::Write(left,a) && tye::render::asset_codec::Write(right,b) && left.Bytes==right.Bytes;
    }
    void RefreshPaths(){
        const auto path=[&](const tye::render::AssetIdentityReference& reference){
            if(!reference.IsValid())return std::string{};
            const tye::project::abi::ProjectAssetId id{reference.High,reference.Low};tye::project::abi::ProjectAssetLocation location;tye::abi::ModuleError error{};
            if(Access.Assets.Resolve(Access.Assets.Context,Access.Session,&id,1,&location,1,&error) && location.Asset==id && std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))return std::string(location.ProjectPath);
            return ReferenceText(reference);
        };
        ShaderPath=path(Draft.Shader);for(std::size_t i=0;i<TexturePaths.size();++i)TexturePaths[i]=path(Draft.Textures[i]);
    }
    tye::Result<tye::render::AssetIdentityReference> ResolveReference(std::string_view text,std::string_view extension,const char* output){
        using namespace tye;using Out=Result<render::AssetIdentityReference>;
        project::abi::ProjectAssetPath path;abi::ModuleError error{};
        if(!text.ends_with(extension) || !Access.Assets.LocatePath(Access.Assets.Context,Access.Session,{text.data(),text.size()},&path,&error) || !std::memchr(path.ProjectPath,0,sizeof(path.ProjectPath)))
            return Out::Failure("material.dependency_path_invalid","Choose a matching source inside the original project asset root.");
        auto meta=scene_content::ObservedFile::Read(Access,std::string(path.ProjectPath)+".tyemeta");if(!meta)return Out::Failure(meta.GetError());
        auto id=project::DecodeProjectAssetMetadata(meta.Value().Bytes);if(!id)return Out::Failure(id.GetError());
        project::abi::ProjectAssetLocation location;
        if(!Access.Assets.Resolve(Access.Assets.Context,Access.Session,&id.Value(),1,&location,1,&error))return Out::Failure(scene_content::FileError(error,"The selected dependency identity is unavailable."));
        if(location.Asset!=id.Value() || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)) || std::string_view(location.ProjectPath)!=path.ProjectPath)return Out::Failure("material.dependency_location_changed","The selected dependency moved; select its current original source again.");
        render::AssetIdentityReference reference;reference.High=id.Value().High;reference.Low=id.Value().Low;std::snprintf(reference.Subresource,sizeof(reference.Subresource),"%s",output);return Out::Success(reference);
    }
    tye::Result<void> Open(std::string path){
        using namespace tye;
        Attempted=path;
        auto file=scene_content::ObservedFile::Read(Access,path);if(!file)return Result<void>::Failure(file.GetError());
        if(!file.Value().Exists)return Result<void>::Failure("material.source_missing","The selected material source does not exist.");
        Reader reader(file.Value().Bytes);Material candidate;ResourceModuleError error{};render::MaterialCodec codec;
        if(!codec.Deserialize(reader,{&candidate,sizeof(candidate),alignof(Material)},&error))return Result<void>::Failure(Error::FromBuffers(error.Code,error.Message,"material.decode_failed","Material source is invalid."));
        if(File){auto closed=File->Close();if(!closed)return closed;File.reset();}
        File.emplace(std::move(file).Value());RouteShader.clear();Routes.clear();Draft=candidate;Baseline=candidate;Path=std::move(path);Dirty=Stale=Prepared=false;Undo.clear();Redo.clear();Status="已打开材质源资产";
        RefreshPaths();return Result<void>::Success();
    }
    void ResultStatus(tye::Result<void> result,std::string_view success){Status=result?std::string(success):std::string(result.GetError().Message());}
    void Change(Material value){
        if(!tye::render::ValidMaterialData(value)){Status="参数无效；保留原材质草稿";return;}
        if(Same(value,Draft))return;
        Undo.reserve(std::min<std::size_t>(65,Undo.size()+1));Undo.push_back(Draft);if(Undo.size()>64)Undo.erase(Undo.begin());Redo.clear();Draft=value;Dirty=!Same(Draft,Baseline);RefreshPaths();Status="材质有未保存修改";
    }
    void Replay(bool redo){
        auto& from=redo?Redo:Undo;auto& to=redo?Undo:Redo;if(from.empty())return;
        to.push_back(Draft);Draft=from.back();from.pop_back();Dirty=!Same(Draft,Baseline);RefreshPaths();Status=redo?"已重做材质修改":"已撤销材质修改";
    }
    void Publish(){
        using namespace tye;
        if(Publication.IsValid())return;
        if(!File || Stale){Status="源文件已变化；重新载入后再保存";return;}
        Writer writer;render::MaterialCodec codec;ResourceModuleError error{};
        if(!codec.Serialize(&Draft,writer,&error)){Status=error.Message;return;}
        const bool dependencies=Draft.Shader!=Baseline.Shader || !std::equal(std::begin(Draft.Textures),std::end(Draft.Textures),std::begin(Baseline.Textures));
        if(dependencies){
            if(!Publisher.Context || !Publisher.PublishAsset || !Producer.IsValid()){Status="原 Host 依赖发布服务尚未绑定；材质草稿保留";return;}
            auto metadata=scene_content::ObservedFile::Read(Access,Path+".tyemeta");if(!metadata){Status=std::string(metadata.GetError().Message());return;}
            auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!id){Status=std::string(id.GetError().Message());return;}
            scene_content::AssetDependencyPublishRequest request;request.Producer=Producer;request.Asset=id.Value();request.ResourceType=MakeTypeId(Material::TyeStableTypeName);request.Observation=File->Observation();
            request.Expected=File->Bytes.data();request.ExpectedBytes=File->Bytes.size();request.Candidate=writer.Bytes.data();request.CandidateBytes=writer.Bytes.size();abi::ModuleError rejected{};
            if(!Publisher.PublishAsset(Publisher.Context,&request,&Publication,&rejected)){Status=std::string(scene_content::FileError(rejected,"Material dependency publication was rejected; the draft is retained.").Message());return;}
            PublicationHandled=PublicationSaved=false;Status="材质依赖保存已排队";
            if(const auto* path=std::getenv("TYE_TEST_CONTENT_PUBLICATION_FAULT_PATH"))if(auto* file=std::fopen(path,"r")){
                char mode[32]{};const auto count=std::fscanf(file,"%31s",mode);std::fclose(file);
                if(count==1 && !std::strcmp(mode,"cancel"))if(!Publisher.Cancel(Publisher.Context,Publication,&rejected))Status=std::string(scene_content::FileError(rejected,"The original queued dependency cancellation was rejected.").Message());
            }
            return;
        }
        if(!WritesAllowed){Status="停止播放后再保存材质；草稿保留";return;}
        if(!Prepared){auto prepared=File->Prepare(writer.Bytes);if(!prepared){Status=std::string(prepared.GetError().Message());return;}Prepared=true;}
        auto saved=File->Commit();if(!saved){Status=std::string(saved.GetError().Message());return;}
        Prepared=saved.Value().DraftLive!=0;
        if(saved.Value().Status!=project::abi::AuthorFileWriteStatus::Committed){Stale=true;Status="材质源保存冲突；原文件和草稿保留";return;}
        Baseline=Draft;Dirty=false;Undo.clear();Redo.clear();
        auto reopened=Open(Path);ResultStatus(std::move(reopened),"材质源已保存；资源系统将采用新版本");
    }
    tye::Result<void> PublishAs(){
        using namespace tye;
        if(!File || Prepared || !NewPath.ends_with(".material"))return Result<void>::Failure("material.asset_path_invalid","Choose a new project-relative .material path after the original write settles.");
        Writer writer;render::MaterialCodec codec;ResourceModuleError encodedError{};
        if(!codec.Serialize(&Draft,writer,&encodedError))return Result<void>::Failure(Error::FromBuffers(encodedError.Code,encodedError.Message,"material.encode_failed","Material candidate is invalid."));
        auto saved=CreateRenderAssetPair(Access,NewPath,writer.Bytes);if(!saved)return saved;
        // File publication won. The old draft stays intact if the subsequent
        // opening cannot prepare; no rollback can discard the new asset pair.
        auto opened=Open(NewPath);if(opened)PendingSelection=Path;return opened;
    }
    std::string_view Own(std::string value){Strings.push_back(std::move(value));return Strings.back();}
    static std::string_view Display(std::string_view value){auto size=std::min(value.size(),std::size_t{tye::editor::MaxTextBytes});
        if(size<value.size())while(size && (static_cast<unsigned char>(value[size])&0xc0u)==0x80u)--size;return value.substr(0,size);}
    static std::string Number(float value){
        char text[48];
        const auto result=std::to_chars(text,text+sizeof(text),value);
        return std::string(text,result.ptr);
    }
    static std::string ReferenceText(const tye::render::AssetIdentityReference& reference){return reference.IsValid()?tye::project::AssetIdText({reference.High,reference.Low})+"#"+reference.Subresource:"未绑定";}
public:
    explicit MaterialAuthor(std::string newPath="Source/Assets/Materials/New.material",std::string defaultShader="Shaders/Standard.shader#Shader")
        :NewPath(std::move(newPath)),DefaultShader(std::move(defaultShader)){}
    std::string_view RequestedSelection()const noexcept override{return PendingSelection;}
    void CompleteSelection()noexcept override{PendingSelection.clear();}
    tye::Result<void> Bind(tye::project::AuthoringAccess access)override{Access=std::move(access);return tye::Result<void>::Success();}
    void BindPublication(const tye::scene_content::ContentPublishApi& publisher,tye::ModuleGenerationOwner producer)override{Publisher=publisher;Producer=producer;}
    void Update()override{
        using namespace tye;if(!Publication.IsValid())return;scene_content::ContentPublishResult result;abi::ModuleError error{};
        if(!Publisher.Poll(Publisher.Context,Publication,&result,&error)){Status=std::string(scene_content::FileError(error,"Material publication receipt is unavailable.").Message());return;}
        if(result.SourceSaved){PublicationSaved=true;Status="材质源已保存；正在采用依赖";}
        if(!scene_content::ContentPublishTerminal(result.Phase))return;
        if(!PublicationHandled){
            if(result.Phase==scene_content::ContentPublishPhase::Completed){Baseline=Draft;Dirty=false;Undo.clear();Redo.clear();ResultStatus(Open(Path),"材质依赖已保存并采用");}
            else Status=result.Phase==scene_content::ContentPublishPhase::Cancelled?"依赖保存已取消；材质草稿保留":std::string(scene_content::FileError(result.Error,"Material dependency preparation failed; original sources and draft are retained.").Message());
            PublicationHandled=true;
        }
        if(Publisher.Release(Publisher.Context,Publication,&error)){Publication={};PublicationSaved=PublicationHandled=false;}
    }
    bool Handles(std::string_view path)const noexcept override{return path.ends_with(".material");}
    void Select(std::string_view path)override{
        Active=Handles(path);Selected=path;if(!Active || path==Path || path==Attempted)return;
        if(Dirty || Prepared){Status="当前材质有未保存修改；保存或放弃后打开所选材质";return;}
        ResultStatus(Open(std::string(path)),"已打开材质源资产");
    }
    tye::editor::AuthorState State()const noexcept override{tye::editor::AuthorState state;state.Unsaved=Dirty && !PublicationSaved;state.Pending=Prepared || Publication.IsValid();return state;}
    bool OnEvent(const tye::editor::ButtonEvent& event)override{
        using namespace tye;using Action=editor::ButtonEvent::Action;
        if(!WritesAllowed && event.Kind==Action::Activate && (event.WidgetId==SaveAs || event.WidgetId==Create)){Status="停止播放后再创建材质；草稿保留";return true;}
        if(Publication.IsValid()){
            if(event.WidgetId==CancelPublication && event.Kind==Action::Activate && !PublicationSaved){abi::ModuleError error{};
                if(!Publisher.Cancel(Publisher.Context,Publication,&error))Status=std::string(scene_content::FileError(error,"The original dependency publication cannot be cancelled after saving.").Message());}
            return true;
        }
        if(event.WidgetId==SaveAsPath && event.Kind==Action::EditText){NewPath.assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId==CreationShaderPath && event.Kind==Action::EditText){NewShaderPath.assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId>=CreationTexturePath && event.WidgetId<CreationTexturePath+render::TextureSlotCount && event.Kind==Action::EditText){NewTexturePaths[event.WidgetId-CreationTexturePath].assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId==Create && event.Kind==Action::Activate){
            if(Dirty || Prepared){Status="先保存或放弃当前材质草稿";return true;}
            Material candidate;
            project::abi::ProjectAssetPath location;abi::ModuleError pathError{};
            if(!Access.Assets.LocatePath || !Access.Assets.LocatePath(Access.Assets.Context,Access.Session,{NewPath.data(),NewPath.size()},&location,&pathError) ||
                !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)) || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath))){Status=std::string(scene_content::FileError(pathError,"The new material needs a valid asset root.").Message());return true;}
            std::string shaderPath=NewShaderPath;
            if(shaderPath.empty()){
                const std::string_view resource(location.ResourcePath),projectPath(location.ProjectPath);const auto key=DefaultShader.rfind('#');
                if(!projectPath.ends_with(resource) || resource.empty() || key==DefaultShader.npos || std::string_view(DefaultShader).substr(key)!="#Shader"){Status="默认 Shader 资源地址无效";return true;}
                shaderPath=std::string(projectPath.substr(0,projectPath.size()-resource.size()))+DefaultShader.substr(0,key);
            }
            project::abi::ProjectAssetPath shaderLocation;
            if(!shaderPath.ends_with(".shader") || !Access.Assets.LocatePath(Access.Assets.Context,Access.Session,{shaderPath.data(),shaderPath.size()},&shaderLocation,&pathError) ||
                !std::memchr(shaderLocation.ProjectPath,0,sizeof(shaderLocation.ProjectPath))){Status="请选择当前项目资产根内的 Shader 文件";return true;}
            shaderPath=shaderLocation.ProjectPath;
            auto shaderFile=scene_content::ObservedFile::Read(Access,shaderPath);
            if(!shaderFile || !shaderFile.Value().Exists){Status="先创建有效的默认 Shader："+shaderPath;return true;}
            auto shaderMetadata=scene_content::ObservedFile::Read(Access,shaderPath+".tyemeta");
            if(!shaderMetadata || !shaderMetadata.Value().Exists){Status="默认 Shader 缺少资产身份元数据";return true;}
            auto identity=project::DecodeProjectAssetMetadata(shaderMetadata.Value().Bytes);if(!identity){Status=std::string(identity.GetError().Message());return true;}
            project::abi::ProjectAssetLocation resolved;
            if(!Access.Assets.Resolve(Access.Assets.Context,Access.Session,&identity.Value(),1,&resolved,1,&pathError) || resolved.Asset!=identity.Value() || !std::memchr(resolved.ProjectPath,0,sizeof(resolved.ProjectPath)) || shaderPath!=resolved.ProjectPath){
                Status=std::string(scene_content::FileError(pathError,"Shader 身份或位置已变化；请重新选择").Message());return true;}
            candidate.Shader.High=identity.Value().High;candidate.Shader.Low=identity.Value().Low;std::strcpy(candidate.Shader.Subresource,"Shader");
            auto shader=render::DecodeShaderSource(shaderFile.Value().Bytes);
            if(!shader){Status=std::string(shader.GetError().Message());return true;}
            candidate.ShaderInterface=shader.Value().InterfaceHash;
            for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot)if(!NewTexturePaths[slot].empty()){
                const auto& path=NewTexturePaths[slot];project::abi::ProjectAssetPath imageLocation;abi::ModuleError imageError{};
                if(!path.ends_with(".png") || !Access.Assets.LocatePath(Access.Assets.Context,Access.Session,{path.data(),path.size()},&imageLocation,&imageError) ||
                    !std::memchr(imageLocation.ProjectPath,0,sizeof(imageLocation.ProjectPath)) || !std::memchr(imageLocation.ResourcePath,0,sizeof(imageLocation.ResourcePath)) || std::string_view(imageLocation.ResourcePath).find_first_of("#?")!=std::string_view::npos){Status="请选择项目资产根内可定位的 PNG 文件";return true;}
                auto metadata=scene_content::ObservedFile::Read(Access,std::string(imageLocation.ProjectPath)+".tyemeta");if(!metadata || !metadata.Value().Exists){Status="PNG 缺少资产身份元数据；保留当前创建参数";return true;}
                auto imageId=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!imageId){Status=std::string(imageId.GetError().Message());return true;}
                project::abi::ProjectAssetLocation image;
                if(!Access.Assets.Resolve(Access.Assets.Context,Access.Session,&imageId.Value(),1,&image,1,&imageError) || image.Asset!=imageId.Value() || !std::memchr(image.ProjectPath,0,sizeof(image.ProjectPath)) || std::string_view(image.ProjectPath)!=imageLocation.ProjectPath){Status="PNG 身份或源位置已变化；保留当前创建参数";return true;}
                candidate.Textures[slot].High=imageId.Value().High;candidate.Textures[slot].Low=imageId.Value().Low;
                std::strcpy(candidate.Textures[slot].Subresource,render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb?"Image":"LinearImage");
            }
            Writer writer;render::MaterialCodec codec;ResourceModuleError error{};
            if(!codec.Serialize(&candidate,writer,&error)){Status=error.Message;return true;}
            auto saved=CreateRenderAssetPair(Access,NewPath,writer.Bytes);if(!saved){Status=std::string(saved.GetError().Message());return true;}
            auto opened=Open(NewPath);if(opened)PendingSelection=Path;ResultStatus(std::move(opened),"已创建新材质");return true;
        }
        if(!Active)return false;
        if(HandleRoute(event))return true;
        if(event.Kind==Action::Undo){if(!Prepared)Replay(false);return true;}
        if(event.Kind==Action::Redo){if(!Prepared)Replay(true);return true;}
        if(event.Kind==Action::Activate){
            if(event.WidgetId==Save)Publish();
            else if(event.WidgetId==SaveAs)ResultStatus(PublishAs(),"已另存新材质");
            else if(event.WidgetId==UndoId && !Prepared)Replay(false);
            else if(event.WidgetId==RedoId && !Prepared)Replay(true);
            else if(event.WidgetId==Revert || event.WidgetId==OpenSelected){
                if(File && Prepared){auto cancelled=File->CancelPreparation();if(!cancelled){Status=std::string(cancelled.GetError().Message());return true;}Prepared=false;}
                ResultStatus(Open(event.WidgetId==OpenSelected || Path.empty()?Selected:Path),"已重新载入材质源");
            }
            return true;
        }
        if(event.Kind!=Action::EditText || !File || Prepared)return true;
        if(event.WidgetId==SaveAsPath){NewPath.assign(event.Text,event.TextSize);return true;}
        Material value=Draft;const std::string_view text(event.Text,event.TextSize);
        if(event.WidgetId==Shader){
            auto reference=ResolveReference(text,".shader","Shader");if(!reference){Status=std::string(reference.GetError().Message());return true;}
            auto file=scene_content::ObservedFile::Read(Access,std::string(text));if(!file){Status=std::string(file.GetError().Message());return true;}
            auto shader=render::DecodeShaderSource(file.Value().Bytes);
            if(!shader){Status=std::string(shader.GetError().Message());return true;}
            value.Shader=reference.Value();value.ShaderInterface=shader.Value().InterfaceHash;
        }
        else if(event.WidgetId>=TextureBase && event.WidgetId<TextureBase+render::TextureSlotCount){
            const auto slot=event.WidgetId-TextureBase;
            if(text.empty())value.Textures[slot]={};
            else {auto reference=ResolveReference(text,".png",render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb?"Image":"LinearImage");if(!reference){Status=std::string(reference.GetError().Message());return true;}value.Textures[slot]=reference.Value();}
        }
        else if(event.WidgetId==Alpha){if(text=="Opaque" || text=="0")value.Alpha=render::AlphaMode::Opaque;else if(text=="Clip" || text=="1")value.Alpha=render::AlphaMode::Clip;else {Status="Alpha 需要 Opaque 或 Clip";return true;}}
        else if(event.WidgetId==Sided){editor::EditorValue parsed;if(!editor::ParseEditorValue(editor::BooleanField,text,parsed)){Status="双面值无效";return true;}value.DoubleSided=parsed.Boolean?1:0;}
        else {
            render::ShaderDeclaration declaration;if(!render::TryDescribeShader({render::BuiltinShader::StandardPbr,value.ShaderInterface},declaration))return true;
            const auto index=event.WidgetId-ParameterBase;if(event.WidgetId<ParameterBase || index>=declaration.Parameters.size())return true;
            const auto& parameter=declaration.Parameters[index];auto* bytes=reinterpret_cast<std::byte*>(&value.Parameters)+parameter.Offset;
            if(parameter.Kind==render::ParameterKind::Channel){editor::EditorValue parsed;if(!editor::ParseEditorValue(editor::UInt32Field,text,parsed) || parsed.Unsigned32>3){Status="纹理通道需要 0 至 3";return true;}std::memcpy(bytes,&parsed.Unsigned32,4);}
            else {
                const unsigned count=parameter.Kind==render::ParameterKind::Float4?4:parameter.Kind==render::ParameterKind::Float3?3:parameter.Kind==render::ParameterKind::Float2?2:1;
                std::array<float,4> numbers{};std::size_t offset=0;bool valid=true;
                for(unsigned i=0;i<count;++i){const auto end=text.find(',',offset);auto part=text.substr(offset,end==text.npos?text.size()-offset:end-offset);editor::EditorValue parsed;
                    if(!editor::ParseEditorValue(editor::FloatField,part,parsed) || (i+1<count && end==text.npos) || (i+1==count && end!=text.npos)){valid=false;break;}
                    numbers[i]=parsed.Floats[0];offset=end==text.npos?text.size():end+1;}
                if(!valid){Status="材质参数需要逗号分隔的有限数值";return true;}std::memcpy(bytes,numbers.data(),count*sizeof(float));
            }
        }
        Change(value);return true;
    }
    void Build(tye::editor::EditorWindowFrame& frame)override{
        using namespace tye;Strings.clear();editor::EditorPanel ui(frame);const bool busy=Prepared || Publication.IsValid();
        ui.Heading(0x71000,"材质",Dirty?"未保存":"源资产");
        if(!Path.empty())ui.Label(0x71010,Display(Path));
        ui.Button(Save,"保存材质",bool(File) && !Stale && !Publication.IsValid());ui.Button(Revert,Dirty?"放弃材质草稿并重新载入":"重新载入材质",!Selected.empty() && !Publication.IsValid());
        if(Publication.IsValid())ui.Button(CancelPublication,"取消依赖保存",!PublicationSaved);
        ui.Button(UndoId,"撤销材质修改",!Undo.empty() && !busy);ui.Button(RedoId,"重做材质修改",!Redo.empty() && !busy);
        ui.TextField(SaveAsPath,"新材质路径",NewPath,{.Enabled=!busy});ui.Button(SaveAs,"另存新材质",bool(File) && !busy);
        if(Selected!=Path)ui.Button(OpenSelected,"放弃草稿并打开所选材质",!Publication.IsValid());
        if(File){
            BuildRoutes(frame,busy);
            ui.Section(0x71012,"表面参数");
            ui.TextField(Shader,"Shader 项目路径",ShaderPath,{.Enabled=!busy});
            ui.TextField(Alpha,"Alpha",Draft.Alpha==render::AlphaMode::Clip?"Clip":"Opaque",{.Enabled=!busy});
            ui.ValueField(Sided,"双面",editor::PropertyValueType::Boolean,Draft.DoubleSided?"1":"0",{.Enabled=!busy});
            render::ShaderDeclaration declaration;
            if(render::TryDescribeShader({render::BuiltinShader::StandardPbr,Draft.ShaderInterface},declaration))for(std::size_t i=0;i<declaration.Parameters.size();++i){
                const auto& parameter=declaration.Parameters[i];if(!render::ParameterVisible(parameter,Draft.Alpha))continue;
                const auto* bytes=reinterpret_cast<const std::byte*>(&Draft.Parameters)+parameter.Offset;std::string text;
                if(parameter.Kind==render::ParameterKind::Channel){std::uint32_t value;std::memcpy(&value,bytes,4);text=std::to_string(value);}
                else {const unsigned count=parameter.Kind==render::ParameterKind::Float4?4:parameter.Kind==render::ParameterKind::Float3?3:parameter.Kind==render::ParameterKind::Float2?2:1;
                    std::array<float,4> values{};std::memcpy(values.data(),bytes,count*sizeof(float));for(unsigned component=0;component<count;++component){if(component)text+=',';text+=Number(values[component]);}}
                ui.TextField(ParameterBase+i,parameter.Name,Own(std::move(text)),{.Enabled=!busy});
            }
            for(std::size_t i=0;i<render::TextureSlotCount;++i)ui.TextField(TextureBase+i,Own(std::string(render::SurfaceTextures[i].Name)+" PNG 项目路径"),TexturePaths[i],{.Enabled=!busy});
        }
        if(!Status.empty())ui.Label(0x71011,Display(Status));
    }
    void BuildCreation(tye::editor::EditorWindowFrame& frame)override{
        const bool busy=Prepared || Publication.IsValid();Strings.clear();tye::editor::EditorPanel ui(frame);ui.TextField(SaveAsPath,"新材质路径",NewPath,{.Enabled=!busy});
        ui.TextField(CreationShaderPath,"Shader 项目路径（留空使用默认）",NewShaderPath,{.Enabled=!busy});ui.Button(Create,"新建材质",!Dirty && !busy);
        for(std::uint32_t slot=0;slot<tye::render::TextureSlotCount;++slot)ui.TextField(CreationTexturePath+slot,Own(std::string(tye::render::SurfaceTextures[slot].Name)+" PNG 项目路径"),NewTexturePaths[slot],{.Enabled=!busy});
        if(!Status.empty())ui.Label(0x71011,Display(Status));
    }
};
}

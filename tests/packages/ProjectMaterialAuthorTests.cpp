#define main ProjectIdentityFixtureMain
#include "../modules/ProjectManagerIdentityTests.cpp"
#undef main
#include "../../templates/EmptyProject/Source/Assets/Editor/ShaderAuthor.hpp"

namespace {
struct MaterialWriter final:tye::ResourceWriter {
    std::string Bytes;
    bool WriteBytes(const void* bytes,std::size_t count)noexcept override{try{Bytes.append(static_cast<const char*>(bytes),count);return true;}catch(...){return false;}}
};
std::string EncodeMaterial(const tye::render::MaterialData& data){MaterialWriter writer;tye::render::MaterialCodec codec;TyeResourceError error{};
    RequireIdentity(codec.Serialize(&data,writer,&error),"encode actual material source");return writer.Bytes;}
void MaterialEvent(workspace_renderer::MaterialAuthor& editor,std::uint64_t id,std::string_view text={}){
    tye::editor::ButtonEvent event;event.WidgetId=id;event.Kind=text.empty()?tye::editor::ButtonEvent::Action::Activate:tye::editor::ButtonEvent::Action::EditText;
    event.TextSize=text.size();std::memcpy(event.Text,text.data(),text.size());RequireIdentity(editor.OnEvent(event),"material intent was not consumed by its original draft");
}
void ShaderEvent(tye::scene_content::ContentEditorExtension& editor,std::uint64_t id,std::string_view text={}){
    tye::editor::ButtonEvent event;event.WidgetId=id;event.Kind=text.empty()?tye::editor::ButtonEvent::Action::Activate:tye::editor::ButtonEvent::Action::EditText;
    event.TextSize=text.size();std::memcpy(event.Text,text.data(),text.size());RequireIdentity(editor.OnEvent(event),"Shader author did not consume its original copied event");
}
std::string EncodeShader(const tye::render::ShaderData& data){MaterialWriter writer;tye::render::ShaderCodec codec;TyeResourceError error{};
    RequireIdentity(codec.Serialize(&data,writer,&error),"encode actual Shader source");return writer.Bytes;}
}
int main(){
    using namespace tye;IdentityFixture fixture;const auto session=fixture.Open();auto files=AuthorFileProvider;files.Context=&fixture.Owner;auto assets=AssetProvider;assets.Context=&fixture.Owner;
    project::AuthoringAccess access{files,assets,session,{},{}};
    render::MaterialData initial;initial.Shader={1,2,"Shader"};const auto original=EncodeMaterial(initial);fixture.Write("Assets/Test.material",original);
    workspace_renderer::MaterialAuthor editor;RequireIdentity(bool(editor.Bind(access)),"bind original material file owner");editor.Select("Assets/Test.material");
    editor::EditorFrameBuilder frame(1);editor.Build(frame.Frame());RequireIdentity(frame.Status()==editor::Ok && frame.Input().size()>20,"material author frame failed its actual copied widget validation");
    RequireIdentity(!editor.State().Unsaved && !editor.State().Pending,"opening material created an author modification");
    MaterialEvent(editor,0x71103,"0.25");RequireIdentity(editor.State().Unsaved,"parameter edit did not retain a material draft");
    MaterialEvent(editor,0x71003);RequireIdentity(!editor.State().Unsaved,"material undo did not restore its original portable value");
    MaterialEvent(editor,0x71004);RequireIdentity(editor.State().Unsaved,"material redo lost its edited value");
    editor.SetWritePermission(false);MaterialEvent(editor,0x71001);RequireIdentity(editor.State().Unsaved && scene_content::ObservedFile::Read(access,"Assets/Test.material").Value().Bytes==original,"playback permission allowed a direct material parameter save");editor.SetWritePermission(true);
    MaterialEvent(editor,0x71001);auto saved=scene_content::ObservedFile::Read(access,"Assets/Test.material");auto expected=initial;expected.Parameters.Roughness=.25f;
    RequireIdentity(saved && saved.Value().Bytes==EncodeMaterial(expected) && !editor.State().Unsaved && !editor.State().Pending,"material save did not publish through the original file transaction");saved.Value().Close();
    MaterialEvent(editor,0x71103,"1.5");RequireIdentity(!editor.State().Unsaved,"invalid material parameter changed the draft");
    MaterialEvent(editor,0x71103,"0.8");auto external=initial;external.Parameters.Roughness=.4f;fixture.Write("Assets/Test.material",EncodeMaterial(external));MaterialEvent(editor,0x71001);
    auto conflicted=scene_content::ObservedFile::Read(access,"Assets/Test.material");RequireIdentity(conflicted && conflicted.Value().Bytes==EncodeMaterial(external) && editor.State().Unsaved,"material save conflict replaced external bytes or discarded its draft");conflicted.Value().Close();
    MaterialEvent(editor,0x71002);RequireIdentity(!editor.State().Unsaved && !editor.State().Pending,"material reload did not release its old candidate");
    MaterialEvent(editor,0x71103,"0.7");MaterialEvent(editor,0x71001);expected=external;expected.Parameters.Roughness=.7f;
    auto retry=scene_content::ObservedFile::Read(access,"Assets/Test.material");RequireIdentity(retry && retry.Value().Bytes==EncodeMaterial(expected) && !editor.State().Unsaved,"material save could not recover after conflict and reload");retry.Value().Close();
    MaterialEvent(editor,0x71008,"00000000000000010000000000000003#Shader");MaterialEvent(editor,0x71001);
    auto unsupported=scene_content::ObservedFile::Read(access,"Assets/Test.material");RequireIdentity(unsupported && unsupported.Value().Bytes==EncodeMaterial(expected) && !editor.State().Unsaved,"an invalid dependency path changed the original material draft or source");unsupported.Value().Close();
    MaterialEvent(editor,0x71002);editor.Select("Assets/Other.scene");RequireIdentity(!editor.State().Unsaved,"leaving a clean material created an unsaved draft");
    editor.Select("Assets/Test.material");MaterialEvent(editor,0x71013,"Assets/Copied.material");MaterialEvent(editor,0x71014);
    auto copied=scene_content::ObservedFile::Read(access,"Assets/Copied.material");auto metadata=scene_content::ObservedFile::Read(access,"Assets/Copied.material.tyemeta");
    RequireIdentity(copied && copied.Value().Bytes==EncodeMaterial(expected) && metadata && project::DecodeProjectAssetMetadata(metadata.Value().Bytes) && !editor.State().Unsaved,
        "material Save As lost its validated values, identity metadata or paired file publication");
    const auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes).Value();project::abi::ProjectAssetLocation location;
    RequireIdentity(assets.Resolve(assets.Context,session,&id,1,&location,1,&fixture.Error) && std::string_view(location.ProjectPath)=="Assets/Copied.material","saved material could not resolve through its persistent asset identity");
    copied.Value().Close();metadata.Value().Close();
    MaterialEvent(editor,0x71103,"0.6");MaterialEvent(editor,0x71014);
    auto occupied=scene_content::ObservedFile::Read(access,"Assets/Copied.material");RequireIdentity(occupied && occupied.Value().Bytes==EncodeMaterial(expected) && editor.State().Unsaved,"material Save As overwrote an occupied asset or lost its draft");occupied.Value().Close();
    render::ShaderData shader;fixture.Write("Assets/Test.shader",EncodeShader(shader));workspace_renderer::ShaderAuthor shaderEditor;
    RequireIdentity(bool(shaderEditor.Bind(access)),"bind original Shader author");shaderEditor.Select("Assets/Test.shader");
    editor::EditorFrameBuilder shaderFrame(1);shaderEditor.Build(shaderFrame.Frame());RequireIdentity(shaderFrame.Status()==editor::Ok,"Shader author frame violated the original copied widget contract");
    ShaderEvent(shaderEditor,0x72005,"Unsupported");RequireIdentity(!shaderEditor.State().Unsaved,"unknown Shader program changed the draft");
    ShaderEvent(shaderEditor,0x72005,"Unlit");RequireIdentity(shaderEditor.State().Unsaved,"Shader program did not mark its draft");
    ShaderEvent(shaderEditor,0x72003);RequireIdentity(!shaderEditor.State().Unsaved,"Shader undo lost its baseline");ShaderEvent(shaderEditor,0x72004);
    shaderEditor.SetWritePermission(false);ShaderEvent(shaderEditor,0x72001);RequireIdentity(shaderEditor.State().Unsaved && scene_content::ObservedFile::Read(access,"Assets/Test.shader").Value().Bytes==EncodeShader(shader),"playback permission allowed a direct Shader save");shaderEditor.SetWritePermission(true);ShaderEvent(shaderEditor,0x72001);
    shader.Program=render::BuiltinShader::Unlit;auto savedShader=scene_content::ObservedFile::Read(access,"Assets/Test.shader");
    RequireIdentity(savedShader && savedShader.Value().Bytes==EncodeShader(shader) && !shaderEditor.State().Unsaved,"Shader save bypassed its original portable codec/file transaction");savedShader.Value().Close();
    ShaderEvent(shaderEditor,0x72005,"StandardPbr");fixture.Write("Assets/Test.shader",EncodeShader(render::ShaderData{}));ShaderEvent(shaderEditor,0x72001);
    RequireIdentity(shaderEditor.State().Unsaved,"Shader source conflict discarded the draft");ShaderEvent(shaderEditor,0x72002);RequireIdentity(!shaderEditor.State().Unsaved && !shaderEditor.State().Pending,"Shader reload did not release original conflict responsibility");
    ShaderEvent(shaderEditor,0x72008,"Assets/Copied.shader");ShaderEvent(shaderEditor,0x72007);
    auto copiedShader=scene_content::ObservedFile::Read(access,"Assets/Copied.shader"),shaderMetadata=scene_content::ObservedFile::Read(access,"Assets/Copied.shader.tyemeta");
    RequireIdentity(copiedShader && copiedShader.Value().Bytes==EncodeShader(render::ShaderData{}) && shaderMetadata && project::DecodeProjectAssetMetadata(shaderMetadata.Value().Bytes) &&
        shaderEditor.RequestedSelection()=="Assets/Copied.shader","Shader Save As lost portable values, paired new identity or original copied selection intent");
    copiedShader.Value().Close();shaderMetadata.Value().Close();ShaderEvent(shaderEditor,0x72005,"Unlit");ShaderEvent(shaderEditor,0x72007);
    auto preservedShader=scene_content::ObservedFile::Read(access,"Assets/Copied.shader");RequireIdentity(preservedShader && preservedShader.Value().Bytes==EncodeShader(render::ShaderData{}) && shaderEditor.State().Unsaved,"Shader Save As overwrote an occupied asset or lost its draft");preservedShader.Value().Close();
    workspace_renderer::RenderAssetAuthor combined;RequireIdentity(bool(combined.Bind(access)),"bind shared Static render asset composition");combined.Select("Assets/Test.material");
    ShaderEvent(combined,0x71103,"0.5");combined.Select("Assets/Test.shader");RequireIdentity(combined.State().Unsaved,"switching from Material to Shader discarded the original material draft");
    ShaderEvent(combined,0x72005,"Unlit");ShaderEvent(combined,0x72001);RequireIdentity(combined.State().Unsaved,"saving Shader cleared another material's dirty responsibility");
    combined.Select("Assets/Test.material");ShaderEvent(combined,0x71002);RequireIdentity(!combined.State().Unsaved,"render asset composition did not clear the exact discarded material draft");
    workspace_renderer::RenderAssetAuthor missing;RequireIdentity(bool(missing.Bind(access)),"bind missing Shader creation fixture");missing.Select("");
    ShaderEvent(missing,0x71013,"Assets/Rejected.material");ShaderEvent(missing,0x71015);
    RequireIdentity(!std::filesystem::exists(fixture.Root/"Assets/Rejected.material") && !std::filesystem::exists(fixture.Root/"Assets/Rejected.material.tyemeta"),"material creation published a source with a missing Shader dependency");
    fixture.Write("Assets/Shaders/Standard.shader",EncodeShader(render::ShaderData{}));
    fixture.Write("Assets/Shaders/Standard.shader.tyemeta",project::EncodeProjectAssetMetadata({1,2}).Value());
    combined.Select("");editor::EditorFrameBuilder creationFrame(1);combined.BuildCreation(creationFrame.Frame());RequireIdentity(creationFrame.Status()==editor::Ok,"new render asset controls violated the copied frame contract");
    ShaderEvent(combined,0x71013,"Assets/NewMaterial.material");ShaderEvent(combined,0x71015);
    auto newMaterial=scene_content::ObservedFile::Read(access,"Assets/NewMaterial.material"),newMeta=scene_content::ObservedFile::Read(access,"Assets/NewMaterial.material.tyemeta");
    render::MaterialData newDefault;newDefault.Shader={1,2,"Shader"};
    RequireIdentity(newMaterial && newMaterial.Value().Bytes==EncodeMaterial(newDefault) && newMeta && project::DecodeProjectAssetMetadata(newMeta.Value().Bytes) && combined.RequestedSelection()=="Assets/NewMaterial.material",
        "new material asset did not use its validated defaults, paired identity and exact navigation request");newMaterial.Value().Close();newMeta.Value().Close();combined.CompleteSelection();
    combined.Select("");ShaderEvent(combined,0x72008,"Assets/NewShader.shader");ShaderEvent(combined,0x72009);
    auto newShader=scene_content::ObservedFile::Read(access,"Assets/NewShader.shader"),newShaderMeta=scene_content::ObservedFile::Read(access,"Assets/NewShader.shader.tyemeta");
    RequireIdentity(newShader && newShader.Value().Bytes==EncodeShader(render::ShaderData{}) && newShaderMeta && project::DecodeProjectAssetMetadata(newShaderMeta.Value().Bytes) && combined.RequestedSelection()=="Assets/NewShader.shader",
        "new Shader asset did not use its validated defaults, paired identity and exact navigation request");newShader.Value().Close();newShaderMeta.Value().Close();
    combined.CompleteSelection();combined.Select("");
    render::ShaderData alternate;alternate.Program=render::BuiltinShader::Unlit;
    fixture.Write("Assets/MovedShader.shader",EncodeShader(alternate));fixture.Write("Assets/MovedShader.shader.tyemeta",project::EncodeProjectAssetMetadata({0x99,0xaa}).Value());
    ShaderEvent(combined,0x71013,"Assets/ExplicitShader.material");ShaderEvent(combined,0x71016,"launch_profiles/default.json");ShaderEvent(combined,0x71015);
    RequireIdentity(!std::filesystem::exists(fixture.Root/"Assets/ExplicitShader.material") && !std::filesystem::exists(fixture.Root/"Assets/ExplicitShader.material.tyemeta"),"new material accepted a Shader outside its committed asset root");
    ShaderEvent(combined,0x71016,"Assets/MovedShader.shader");ShaderEvent(combined,0x71015);
    auto explicitMaterial=scene_content::ObservedFile::Read(access,"Assets/ExplicitShader.material");render::MaterialData explicitExpected;explicitExpected.Shader={0x99,0xaa,"Shader"};explicitExpected.ShaderInterface=alternate.InterfaceHash;
    RequireIdentity(explicitMaterial && explicitMaterial.Value().Bytes==EncodeMaterial(explicitExpected) && combined.RequestedSelection()=="Assets/ExplicitShader.material",
        "new material did not preserve the explicitly selected Shader identity and validated interface");explicitMaterial.Value().Close();
    combined.CompleteSelection();combined.Select("");fixture.Write("Assets/Texture.png","test-owned importer bytes");
    ShaderEvent(combined,0x71013,"Assets/Textured.material");ShaderEvent(combined,0x71300,"Assets/Texture.png");ShaderEvent(combined,0x71015);
    RequireIdentity(!std::filesystem::exists(fixture.Root/"Assets/Textured.material") && !std::filesystem::exists(fixture.Root/"Assets/Textured.material.tyemeta"),"new material accepted an image without a persistent asset identity");
    fixture.Write("Assets/Texture.png.tyemeta",project::EncodeProjectAssetMetadata({0xbb,0xcc}).Value());ShaderEvent(combined,0x71301,"Assets/Texture.png");ShaderEvent(combined,0x71015);
    auto texturedMaterial=scene_content::ObservedFile::Read(access,"Assets/Textured.material");auto texturedExpected=explicitExpected;texturedExpected.Textures[0]={0xbb,0xcc,"Image"};texturedExpected.Textures[1]={0xbb,0xcc,"LinearImage"};
    RequireIdentity(texturedMaterial && texturedMaterial.Value().Bytes==EncodeMaterial(texturedExpected),"new material lost its image identity or explicit color/linear subasset outputs");texturedMaterial.Value().Close();
    {
        using namespace scene_content;
        const std::array<FieldContract,2> fields{{{1,ValueKind::Float32,0,0,true,"Gain"},{2,ValueKind::Uint32,0,0,false,"Owner version"}}};
        const ContentTypeContract type{MakeTypeId("fixture.shared_settings"),1,887711,RecordKind::Component,fields,{},"Shared settings",
            +[](const ContentRecord& record){const auto gain=std::find_if(record.Fields.begin(),record.Fields.end(),[](const auto& field){return field.Id==1;});return gain!=record.Fields.end() && std::get<float>(gain->Value)>=0 && std::get<float>(gain->Value)<=1?Result<void>::Success():Result<void>::Failure("fixture.data_limit","Shared gain must stay between zero and one.");},
            +[](){return Result<ContentRecord>::Success({MakeTypeId("fixture.shared_settings"),1,887711,RecordKind::Component,true,{{1,.25f},{2,std::uint32_t{7}}}});},true};
        DataAssetAuthor data("Assets/Shared.tyedata");RequireIdentity(bool(data.Bind(access)),"bind original data author file owner");data.BindCatalog(std::span(&type,1));
        editor::EditorFrameBuilder creation(1);data.BuildCreation(creation.Frame());RequireIdentity(creation.Status()==editor::Ok,"data creation violated the copied editor frame");
        ShaderEvent(data,0x75010);RequireIdentity(data.RequestedSelection()=="Assets/Shared.tyedata" && std::filesystem::exists(fixture.Root/"Assets/Shared.tyedata.tyemeta"),"data creation did not publish a portable source and unique identity pair");
        data.CompleteSelection();data.Select("Assets/Shared.tyedata");editor::EditorFrameBuilder valueFrame(1);data.Build(valueFrame.Frame());RequireIdentity(valueFrame.Status()==editor::Ok,"data value editor violated its copied frame contract");
        const auto original=ObservedFile::Read(access,"Assets/Shared.tyedata").Value().Bytes;auto decoded=scene_document::DecodeDataAsset(original);RequireIdentity(decoded && decoded.Value().Value.Type==type.Type,"data asset did not retain its original owner type identity");
        ShaderEvent(data,0x75100,"0.75");RequireIdentity(data.State().Unsaved && ObservedFile::Read(access,"Assets/Shared.tyedata").Value().Bytes==original,"data edit wrote its draft before explicit Save");
        ShaderEvent(data,0x75003);RequireIdentity(!data.State().Unsaved,"data undo did not restore its original value");ShaderEvent(data,0x75004);
        data.SetWritePermission(false);ShaderEvent(data,0x75001);RequireIdentity(data.State().Unsaved && ObservedFile::Read(access,"Assets/Shared.tyedata").Value().Bytes==original,"playback permission allowed a data value save");data.SetWritePermission(true);
        ShaderEvent(data,0x75101,"99");ShaderEvent(data,0x75001);const auto saved=ObservedFile::Read(access,"Assets/Shared.tyedata").Value().Bytes;
        decoded=scene_document::DecodeDataAsset(saved);RequireIdentity(decoded && std::get<float>(decoded.Value().Value.Fields[0].Value)==.75f && std::get<std::uint32_t>(decoded.Value().Value.Fields[1].Value)==7 && !data.State().Unsaved,"data save lost its typed value, changed a readonly owner field or retained unsaved state");
        ShaderEvent(data,0x75100,"2");RequireIdentity(!data.State().Unsaved,"invalid data value replaced its accepted draft");ShaderEvent(data,0x75100,"0.5");fixture.Write("Assets/Shared.tyedata",original);ShaderEvent(data,0x75001);
        RequireIdentity(data.State().Unsaved && ObservedFile::Read(access,"Assets/Shared.tyedata").Value().Bytes==original,"data save conflict discarded its draft or overwrote external bytes");
        ShaderEvent(data,0x75002);RequireIdentity(!data.State().Unsaved && !data.State().Pending,"data reload retained its original conflict owner");
        ShaderEvent(data,0x75005,"Assets/SharedCopy.tyedata");ShaderEvent(data,0x75008);RequireIdentity(data.RequestedSelection()=="Assets/SharedCopy.tyedata" && std::filesystem::exists(fixture.Root/"Assets/SharedCopy.tyedata.tyemeta"),"data Save As did not publish an independent stable identity");
        auto shared=decoded.Value();shared.Value.Fields[0].Value=EntityReference{{1,1}};RequireIdentity(!scene_document::EncodeDataAsset(shared),"shared data asset retained a World-local entity reference");
        shared=decoded.Value();shared.Value.Schema^=1;RequireIdentity(!scene_document::ValidateDataAssetType(shared,std::span(&type,1)),"data asset accepted another owner schema");
        auto runtimeType=type;runtimeType.DataAssetValue=false;RequireIdentity(!scene_document::ValidateDataAssetType(decoded.Value(),std::span(&runtimeType,1)),"data asset accepted an owner type without an explicit portable value contract");
    }
    {
        scene_content::ImportAssetAuthor importer;RequireIdentity(bool(importer.Bind(access)),"bind original import metadata author");importer.Select("Assets/Texture.png");
        const auto original=scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes;const auto id=project::DecodeProjectAssetMetadata(original).Value();
        editor::EditorFrameBuilder frame(1);importer.Build(frame.Frame());RequireIdentity(frame.Status()==editor::Ok,"import editor exceeded its original copied frame contract");
        ShaderEvent(importer,0x77006);RequireIdentity(importer.State().Unsaved && scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes==original,"import option wrote before explicit Save");
        ShaderEvent(importer,0x77004);RequireIdentity(!importer.State().Unsaved,"import undo lost original settings");ShaderEvent(importer,0x77005);
        importer.SetWritePermission(false);ShaderEvent(importer,0x77001);RequireIdentity(importer.State().Unsaved && scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes==original,"playback allowed import settings publication");importer.SetWritePermission(true);ShaderEvent(importer,0x77001);
        const auto saved=scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes;
        RequireIdentity(project::DecodeProjectAssetMetadata(saved).Value()==id && !importer.State().Unsaved,"import settings changed stable asset identity or retained an accepted draft");
        TyeResourceImportRequestV1 request{};request.StructSize=sizeof(request);request.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;request.SourceMetadata={saved.data(),saved.size()};request.SourceMetadataPresent=1;
        auto settings=resource_author::ImportSettings(request,"tye.image",{"flipY"});RequireIdentity(settings && resource_author::ImportBoolean(settings.Value(),"flipY",false).Value(),"saved metadata was not consumable by the actual importer option parser");
        const auto stamp=std::filesystem::last_write_time(fixture.Root/"Assets/Texture.png.tyemeta");ShaderEvent(importer,0x77001);RequireIdentity(std::filesystem::last_write_time(fixture.Root/"Assets/Texture.png.tyemeta")==stamp,"import no-op Save rewrote accepted metadata");
        ShaderEvent(importer,0x77006);fixture.Write("Assets/Texture.png.tyemeta",original);ShaderEvent(importer,0x77001);RequireIdentity(importer.State().Unsaved && scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes==original,"import conflict overwrote external settings or discarded its draft");ShaderEvent(importer,0x77002);
        auto broken=original;const auto end=broken.rfind('}');broken.insert(end,",\"importSettings\":{\"schemaVersion\":1,\"importer\":\"tye.image\",\"values\":{\"flipY\":1}}");fixture.Write("Assets/Texture.png.tyemeta",broken);ShaderEvent(importer,0x77002);ShaderEvent(importer,0x77003);ShaderEvent(importer,0x77001);
        auto repaired=scene_content::ObservedFile::Read(access,"Assets/Texture.png.tyemeta").Value().Bytes;request.SourceMetadata={repaired.data(),repaired.size()};settings=resource_author::ImportSettings(request,"tye.image",{"flipY"});RequireIdentity(settings && !resource_author::ImportBoolean(settings.Value(),"flipY",true).Value() && project::DecodeProjectAssetMetadata(repaired).Value()==id,"invalid import settings could not reset/retry while retaining identity");
        fixture.Write("Assets/Unregistered.png","owned source bytes");importer.Select("Assets/Unregistered.png");project::abi::ProjectAssetLocation registered;abi::ModuleError error{};
        RequireIdentity(assets.EnsureIdentity(assets.Context,session,{"Assets/Unregistered.png",sizeof("Assets/Unregistered.png")-1},&registered,&error),"register actual imported source for its author");importer.AssetIdentityRegistered("Assets/Unregistered.png");ShaderEvent(importer,0x77006);ShaderEvent(importer,0x77001);RequireIdentity(!importer.State().Unsaved && project::DecodeProjectAssetMetadata(scene_content::ObservedFile::Read(access,"Assets/Unregistered.png.tyemeta").Value().Bytes).Value()==registered.Asset,"identity registration did not unblock original import author settings");
    }
    std::cout<<"Material/import author: original codec/file owner, invalid value, undo/redo, conflict, retained draft, reload and retry=ok\n";
}

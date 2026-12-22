#include <Render/Metal/control/MetalRenderer.hpp>
#include <Render/base/AssetResources.hpp>
#include <Render/control/SceneRenderer.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <Render/include/Support/tye/render/MeshTangents.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

extern "C" std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1*,TyeResourceError*) noexcept;
extern "C" std::uint32_t TYE_GetResourceImporterV1(TyeResourceImporterV1*,TyeResourceError*) noexcept;
using namespace tye;
using namespace tye::render;
namespace {
void Check(bool ok,const char* text) {if(!ok)throw std::runtime_error(text);}
void Ok(Status s,const char* text){Check(s==Status::Ok,text);}
template<class T> std::vector<std::byte> Encode(const T& value) {
    resource_author::EncodedWriter writer;AssetCodec<T> codec;ResourceModuleError error{};
    Check(codec.Serialize(&value,writer,&error)!=0,"asset encode");return writer.Bytes;
}
void AssetTests() {
    for (const auto* invalid:{"lit","lit:0","lit(1)","lit():0","lit(00):0","lit(0):8","lit(-1):0","lit(1):"}) {
        const auto text=std::string(R"({"schemaVersion":2,"program":"StandardPbr","passTags":[")")+invalid+R"("]})";
        Check(!DecodeShaderSource(text),"reject omitted or noncanonical instance and material labels");
    }
    auto tagged=DecodeShaderSource(R"({"schemaVersion":2,"program":"StandardPbr","passTags":["lit(3):1","lit(0):0"]})");
    Check(tagged && tagged.Value().PassTags.Entries[0]==ShaderPassTag{MakeTypeId("lit(3)"),1,0},
          "keep the stable Pass instance distinct from its material index");
    ShaderDeclaration declaration;
    for (const auto program : {BuiltinShader::Unlit, BuiltinShader::StandardPbr}) {
        Check(TryDescribeShader({program,StandardShaderInterface},declaration),"shipped Shader declaration");
        Check(declaration.Program==program && declaration.Interface==StandardShaderInterface &&
            declaration.Textures.size()==6 && declaration.Parameters.size()==12,"actual surface interface");
        const MaterialParameters defaults{};
        for(const auto& field:declaration.Parameters) {
            for(unsigned c=0;c<asset_codec::Width(field.Kind);++c) {
                const auto* bytes=reinterpret_cast<const std::byte*>(&defaults)+field.Offset+c*4;
                float value=0;
                if(field.Kind==ParameterKind::Channel){std::uint32_t channel=0;std::memcpy(&channel,bytes,4);value=float(channel);}
                else std::memcpy(&value,bytes,4);
                Check(value==field.Default[c],"declared defaults match material state");
                if(field.HasRange)Check(value>=field.Minimum && value<=field.Maximum,"declared range includes default");
            }
            if(field.Condition==ParameterCondition::AlphaClip)
                Check(!ParameterVisible(field,AlphaMode::Opaque) && ParameterVisible(field,AlphaMode::Clip),"clip-only parameter");
        }
        for(std::size_t i=0;i<declaration.Textures.size();++i) {
            const auto& texture=declaration.Textures[i];
            Check(texture.Id && static_cast<unsigned>(texture.Slot)<TextureSlotCount,"declared texture identity and binding slot");
            for(std::size_t j=0;j<i;++j)Check(declaration.Textures[j].Id!=texture.Id,"texture identities unique");
        }
    }
    Check(!TryDescribeShader({static_cast<BuiltinShader>(99),StandardShaderInterface},declaration) &&
        declaration.Textures.empty() && declaration.Parameters.empty(),"unknown Shader cannot inherit universal inputs");
    Check(!TryDescribeShader({BuiltinShader::StandardPbr,StandardShaderInterface+1},declaration) &&
        declaration.Interface==0,"incompatible interface has no stale declaration");
    TyeResourceCatalogV1 catalog{};catalog.StructSize=sizeof(catalog);TyeResourceError error{};
    Check(TYE_GetResourceCatalogV1(&catalog,&error)&&catalog.EntryCount==2,"asset catalog publication");
    const auto& shader=catalog.Entries[0];const auto& material=catalog.Entries[1];
    ShaderData program{};
    program.PassTags.Count = 2;
    program.PassTags.Entries[0] = {MakeTypeId("Main"),0,0};
    program.PassTags.Entries[1] = {MakeTypeId("Outline"),2,0};
    const auto shaderBytes=Encode(program);void* decoded=nullptr;
    Check(shader.Decode(shader.Context,{shaderBytes.data(),shaderBytes.size()},2,&decoded,&error)!=0,"Shader decode");
    Check(static_cast<ShaderData*>(decoded)->Program==BuiltinShader::StandardPbr &&
          static_cast<ShaderData*>(decoded)->PassTags==program.PassTags,"Shader tag roundtrip");
    shader.Destroy(shader.Context,decoded);
    auto legacy = shaderBytes;
    legacy[4] = std::byte{1};
    legacy.resize(20);
    decoded = nullptr;
    Check(shader.Decode(shader.Context,{legacy.data(),legacy.size()},1,&decoded,&error)!=0 &&
          static_cast<ShaderData*>(decoded)->PassTags.Count==0,"Read existing Shader as untagged");
    shader.Destroy(shader.Context,decoded);
    MaterialData data{};data.Shader={1,2,"Shader"};data.Textures[0]={3,4,"Image"};
    data.Parameters.BaseColorFactor[0]=.125f;data.Parameters.EmissiveFactor[2]=.25f;
    data.Parameters.UvOffset[0]=.2f;data.Parameters.MetallicChannel=2;data.Alpha=AlphaMode::Clip;
    data.PassValues.Count=2;
    data.PassValues.Rows[0]={{3,4},{MakeTypeId("Main(0)"),0},{MakeTypeId("float:wet")},{.2f}};
    data.PassValues.Rows[1]=data.PassValues.Rows[0];
    Check(!ValidMaterialData(data),"duplicate material route must not be order-dependent");
    data.PassValues.Rows[1].Pipeline={};
    const auto bytes=Encode(data);
    Check(material.Decode(material.Context,{bytes.data(),bytes.size()},3,&decoded,&error)!=0,"Material decode");
    const auto& copy=*static_cast<MaterialData*>(decoded);
    Check(copy.PassValues==data.PassValues && copy.Parameters==data.Parameters && copy.Alpha==data.Alpha &&
        copy.Textures[0]==data.Textures[0] && copy.Shader==data.Shader,"portable material identity/subasset roundtrip");
    AssetResources resources;
    TyeResourceViewExportV1 view{};view.StructSize=sizeof(view);
    Check(resources.MaterialView.Export(nullptr,decoded,&view,&error)&&view.ArrayCount==1,"guarded material view");
    material.Destroy(material.Context,decoded);decoded=nullptr;
    Check(static_cast<const MaterialData*>(view.Arrays[0].Data)->Parameters==data.Parameters,"view guard survives owner object release");
    resources.MaterialView.ReleaseGuard(nullptr,view.Guard);
    {
        auto routed=data;
        auto& rows=routed.PassValues.Rows;
        rows[0].SetGroup(1);
        rows[1].SetGroup(2);
        rows[1].Target.Slot=1;
        rows[1].Pipeline={5,6};
        GpuPass pass{};pass.MeshTag=rows[0].Target.Tag;pass.MeshMaterialCount=2;
        pass.Untagged=MissingMeshTag::UseSlotZero;
        pass.PipelineAsset={5,6};
        Check(ResolveMeshMaterialSlot(pass,{},&routed.PassValues)==1,"pipeline B selects second shared slot");
        rows[0].Pipeline=rows[1].Pipeline;
        Check(!ValidMaterialData(routed),"same stage cannot claim one pipeline twice, even on different slots");
        rows[1].Pipeline={};
        Check(ValidMaterialData(routed)&&ResolveMeshMaterialSlot(pass,{},&routed.PassValues)==0,"moving B disables the old row");
        pass.PipelineAsset={3,4};
        Check(ResolveMeshMaterialSlot(pass,{},nullptr,&routed.PassValues)==-1,"excluded instance route suppresses default");
        PassOverrides removed{};
        removed.Count=1;
        removed.Rows[0].Target={pass.MeshTag,0,RemovedPassGroup};
        Check(ValidOverrides(removed) && ResolveMeshMaterialSlot(pass,{},&removed)==-1,"removed stage skips default");
        removed.Rows[0].Pipeline=pass.PipelineAsset;
        Check(!ValidOverrides(removed),"removed stage cannot also select a pipeline");
        const auto saved=Encode(routed);
        Check(material.Decode(material.Context,{saved.data(),saved.size()},3,&decoded,&error) &&
              static_cast<MaterialData*>(decoded)->PassValues==routed.PassValues,"disabled route retains parameters on disk");
        material.Destroy(material.Context,decoded);decoded=nullptr;
    }
    for(auto size:{std::size_t(0),bytes.size()-1}) {
        Check(!material.Decode(material.Context,{bytes.data(),size},2,&decoded,&error)&&!decoded,"truncated material rejects without publishing");
    }
    auto trailing=bytes;trailing.push_back(std::byte{0});
    Check(!material.Decode(material.Context,{trailing.data(),trailing.size()},2,&decoded,&error)&&!decoded,"trailing material bytes reject");
    Check(!material.Decode(material.Context,{bytes.data(),bytes.size()},1,&decoded,&error)&&!decoded,"old path-based material schema rejects");
    data.Parameters.Roughness=2;resource_author::EncodedWriter refused;
    Check(!MaterialCodec{}.Serialize(&data,refused,&error)&&refused.Bytes.empty(),"invalid parameters never serialize");
    data.Parameters.Roughness=.6f;
    ImageHandle images[TextureSlotCount]{};images[0]={5};MaterialBinding binding{};
    Check(BuildMaterialBinding(program,data,images,binding),"loaded Shader binds Material parameters");
    const auto old=binding;program.InterfaceHash++;
    Check(!BuildMaterialBinding(program,data,images,binding)&&SameBinding(old,binding),"incompatible Shader preserves accepted binding");
    program.InterfaceHash=StandardShaderInterface;images[0]={};
    Check(!BuildMaterialBinding(program,data,images,binding)&&SameBinding(old,binding),"missing texture preserves accepted binding");
    Check(!BuildMaterialSourceBinding(program,data,{},binding)&&SameBinding(old,binding),"source recipe requires its referenced CPU image before preparation");
    std::array<ImageView,TextureSlotCount> sourceImages{};const std::array<std::uint8_t,4> texel{255,80,40,255};
    sourceImages[0].Identity=3;sourceImages[0].Version=1;sourceImages[0].Width=sourceImages[0].Height=1;sourceImages[0].RowBytes=4;sourceImages[0].Pixels=texel.data();
    Check(BuildMaterialSourceBinding(program,data,sourceImages,binding)&&!binding.BaseColorImage.Value&&binding.Parameters==data.Parameters,"source recipe supplies parameters and CPU views for original-owner GPU preparation");
    const auto acceptedSource=binding;sourceImages[0].Format=ImageFormat::Rgba8Linear;
    Check(!BuildMaterialSourceBinding(program,data,sourceImages,binding)&&SameBinding(acceptedSource,binding),"source texture color-space mismatch preserves accepted binding");
    sourceImages[0].Format=ImageFormat::Rgba8Srgb;sourceImages[0].RowBytes=3;
    Check(!BuildMaterialSourceBinding(program,data,sourceImages,binding)&&SameBinding(acceptedSource,binding),"source texture row extent mismatch preserves accepted binding");
    data.Shader={0,0,"Shader"};
    Check(!ValidMaterialData(data),"escaping reference rejected");
    TyeResourceImporterV1 importer{};importer.StructSize=sizeof(importer);
    Check(TYE_GetResourceImporterV1(&importer,&error),"asset importer publication");
    unsigned calls=0;TyeResourceImportSinkV1 sink{};sink.StructSize=sizeof(sink);sink.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;sink.Context=&calls;
    sink.AddEncoded=[](void* p,const TyeResourceEncodedOutputV1* output,TyeResourceError*)->std::uint32_t {
        ++*static_cast<unsigned*>(p);return output->Encoding.StableType==MakeTypeId(MaterialData::TyeStableTypeName);
    };
    TyeResourceImportRequestV1 request{};request.StructSize=sizeof(request);request.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;
    request.RelativePath={"Materials/Blue.material",23};request.SourceContents={bytes.data(),bytes.size()};
    Check(importer.Import(nullptr,&request,&sink,&error)&&calls==1,"portable file importer publishes material");
    request.IsCancellationRequested=[](void*)->std::uint32_t{return 1;};
    Check(!importer.Import(nullptr,&request,&sink,&error)&&calls==1,"cancelled import does not publish");
    request.IsCancellationRequested=nullptr;request.SourceContents.Size--;
    Check(!importer.Import(nullptr,&request,&sink,&error)&&calls==1,"failed parse does not publish");
    importer.Release(importer.Context);catalog.Release(catalog.Context);
}
void TangentTests() {
    std::array<Vertex,3> v{};
    v[1].PositionX=1;v[2].PositionY=1;
    v[1].TexCoordU=1;v[2].TexCoordV=1;
    for(auto& row:v)row.NormalZ=1;
    const std::array<std::uint32_t,3> indices{0,1,2};
    Check(GenerateTangents(v,indices),"generate authored tangent basis");
    for(const auto& row:v)Check(row.TangentX==1&&row.TangentY==0&&row.TangentSign==1,"positive UV handedness");
    v[1].TexCoordU=-1;
    Check(GenerateTangents(v,indices),"generate mirrored UV tangent");
    for(const auto& row:v)Check(row.TangentX==-1&&row.TangentSign==-1,"mirrored UV handedness");
    const auto saved=v;
    const std::array<std::uint32_t,3> invalid{0,1,9};
    Check(!GenerateTangents(v,invalid)&&std::memcmp(v.data(),saved.data(),sizeof(v))==0,"invalid tangent candidate preserves producer data");
    v[1].TexCoordU=0;v[2].TexCoordV=0;
    Check(GenerateTangents(v,indices),"degenerate UV preparation");
    for(const auto& row:v)Check(row.TangentX==0&&row.TangentY==0&&row.TangentZ==0,"degenerate UV chooses derivative fallback");
}
void GpuTests() {
    metal::Renderer renderer;
    std::array<Vertex,4> vertices{{
        {-.4f,-.8f,.5f,1,1,1,1,0,0,0,0,1,1,0,0,1},
        { .4f,-.8f,.5f,1,1,1,1,1,0,0,0,1,1,0,0,1},
        { .4f, .8f,.5f,1,1,1,1,1,1,0,0,1,1,0,0,1},
        {-.4f, .8f,.5f,1,1,1,1,0,1,0,0,1,1,0,0,1}}};
    std::array<std::uint32_t,6> indices{0,1,2,0,2,3};DrawRange range{0,6,0};
    ResidentMeshView mesh{};mesh.Identity=1;mesh.Version=1;mesh.Vertices=vertices.data();mesh.VertexCount=4;
    mesh.Indices=indices.data();mesh.IndexCount=6;mesh.DrawRanges=&range;mesh.DrawRangeCount=1;
    MeshHandle handle{};Ok(renderer.UploadMesh(mesh,handle),"quad upload");
    MaterialBinding a{},b{};a.Parameters.BaseColorFactor[1]=a.Parameters.BaseColorFactor[2]=0;
    b.Parameters.BaseColorFactor[0]=b.Parameters.BaseColorFactor[2]=0;
    DrawItem draws[2]{};
    for(auto& d:draws){d.Mesh=handle;d.MaterialCount=1;d.InstanceGroup=1;}
    draws[0].Materials=&a;draws[1].Materials=&b;draws[0].ClipFromLocal[12]=-.5f;draws[1].ClipFromLocal[12]=.5f;
    Frame frame{};frame.Target.Identity=1;frame.Target.Width=frame.Target.Height=64;frame.Draws=draws;frame.DrawCount=2;
    const auto capture=[&](unsigned expectedDraws=1) {
        ++frame.Target.Version;Ticket t{};Ok(renderer.Submit(frame,t),"material submit");Ok(renderer.Wait(t),"material completion");
        Completion c{};Ok(renderer.Poll(t,c),"material poll");Check(c.EncodedDrawCalls==expectedDraws,"material compatibility draw count");
        std::vector<std::uint8_t> pixels(64*64*4);ImageReadback output{sizeof(output),64,64,256,pixels.data(),pixels.size()};
        Ok(renderer.ReadPixels(t,output),"material pixels");Ok(renderer.Release(t),"material frame retirement");return pixels;
    };
    auto pixels=capture();const auto left=(32*64+16)*4,right=(32*64+48)*4;
    Check(pixels[left]>250&&pixels[left+1]<3&&pixels[right]<3&&pixels[right+1]>250,"different colors in one instanced draw");
    // Two disjoint submeshes. Move the second through the right clip edge,
    // then retain it for a second instance in the same batch.
    std::array<Vertex,8> paired{};
    for (unsigned i=0;i<4;++i) {
        paired[i]=paired[i+4]=vertices[i];
        paired[i+4].PositionX+=2.f;
    }
    const std::uint32_t pairIndices[]{0,1,2,0,2,3,4,5,6,4,6,7};
    const DrawRange pairRanges[]{{0,6,0},{6,6,1}};
    auto parts=mesh;
    parts.Identity=15;
    parts.Vertices=paired.data(); parts.VertexCount=8;
    parts.Indices=pairIndices; parts.IndexCount=12;
    parts.DrawRanges=pairRanges; parts.DrawRangeCount=2;
    MeshHandle pairHandle{};
    Ok(renderer.UploadMesh(parts,pairHandle),"disjoint range upload");
    const MaterialBinding pairMaterials[]{a,b};
    DrawItem pairDraws[2]{};
    for (auto& d:pairDraws) {
        d.Mesh=pairHandle; d.Materials=pairMaterials; d.MaterialCount=2; d.InstanceGroup=1;
    }
    frame.Draws=pairDraws; frame.DrawCount=1;
    pairDraws[0].ClipFromLocal[12]=-.5f;
    const auto onlyLeft=capture(1);
    Check(onlyLeft[left]>250 && onlyLeft[right+1]<100,"offscreen range is skipped");
    pairDraws[0].ClipFromLocal[12]=-.7f;
    Check(capture(2)[(32*64+62)*4+1]>250,"keep a partially visible range");
    pairDraws[0].ClipFromLocal[12]=-.5f;
    pairDraws[1].ClipFromLocal[12]=-1.5f;
    frame.DrawCount=2;
    Check(capture(2)==pixels,"opposite ranges visible in different instances of one batch");
    // Distinct materials must not collapse, even on the same mesh.
    frame.DrawCount=1;
    pairDraws[0].ClipFromLocal[0]=.5f;
    const auto different=capture(2);
    Check(different[left]>250 && different[right+1]>250,"different visible range materials stay separate");
    Ok(renderer.ReleaseMesh(pairHandle),"release disjoint ranges");
    frame.Draws=draws; frame.DrawCount=2;
    GpuGraphInfo before{};Ok(renderer.ReadGpuGraph(before),"graph before material update");
    b.Parameters.Roughness=.1f;b.Parameters.Metallic=1;b.Parameters.EmissiveFactor[2]=.2f;
    pixels=capture();Check(pixels[right+2]>115,"per-instance emissive factor");
    GpuGraphInfo after{};Ok(renderer.ReadGpuGraph(after),"graph after material update");
    Check(after.CompileCount==before.CompileCount,"numeric material edit must not recompile GPU graph");
    MaterialOverride override{};override.Fields=1;override.Parameters.BaseColorFactor[0]=0;
    override.Parameters.BaseColorFactor[1]=0;override.Parameters.BaseColorFactor[2]=1;
    draws[0].Overrides=&override;draws[0].OverrideCount=1;
    pixels=capture();Check(pixels[left]<3&&pixels[left+2]>250&&a.Parameters.BaseColorFactor[0]==1,"object override isolated from shared material");
    override.MaterialIndex=4;++frame.Target.Version;Ticket rejected{};
    Check(renderer.Submit(frame,rejected)==Status::Invalid&&!rejected.Sequence,"invalid override slot rejected");
    override.MaterialIndex=0;draws[0].Overrides=nullptr;draws[0].OverrideCount=0;
    frame.DrawCount=1;draws[0].ClipFromLocal[12]=0;a={};a.Shader=BuiltinShader::StandardPbr;
    a.Parameters.Roughness=1;Light sun{};sun.Direction[0]=.8f;sun.Direction[1]=0;sun.Direction[2]=-.6f;sun.Intensity=.2f;
    LightingView lighting{};lighting.Sky.AmbientIntensity=0;lighting.Lights=&sun;lighting.Count=1;frame.Lighting=&lighting;
    frame.CameraPosition[2]=2;const auto center=(32*64+32)*4;
    const auto lit=capture()[center];
    const auto image=[&](std::uint64_t id,ImageFormat format,const std::array<std::uint8_t,4>& rgba) {
        ImageView view{};view.Identity=id;view.Version=1;view.Width=view.Height=1;view.RowBytes=4;view.Pixels=rgba.data();view.Format=format;
        ImageHandle result{};Ok(renderer.UploadImage(view,result),"material texture upload");return result;
    };
    const auto flat=image(2,ImageFormat::Rgba8Linear,{128,128,255,255});
    const auto tilted=image(3,ImageFormat::Rgba8Linear,{26,128,204,255});
    a.NormalImage=flat;const auto flatPixels=capture();Check(std::abs(int(flatPixels[center])-int(lit))<=3,"flat normal preserves lighting");
    a.NormalImage=tilted;const auto mapped=capture();Check(mapped[center]>lit+20,"normal map uses authored tangent and +Y convention");
    a.Parameters.NormalScale=0;Check(std::abs(int(capture()[center])-int(lit))<=3,"normal scale zero disables perturbation");
    a.Parameters.NormalScale=1;
    draws[0].WorldFromLocal[0]=2;draws[0].WorldFromLocal[5]=.5f;
    Check(capture()[center]>lit+20,"nonuniform world scale preserves normal-map basis");
    draws[0].WorldFromLocal[0]=draws[0].WorldFromLocal[5]=1;
    std::array<SkinInfluence,4> skin{};for(auto& influence:skin)influence.Weight[0]=1;
    mesh.Identity=2;mesh.Influences=skin.data();mesh.JointCount=1;
    MeshHandle skinned{};Ok(renderer.UploadMesh(mesh,skinned),"normal-mapped skin upload");
    std::array<float,16> bone{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    draws[0].Mesh=skinned;draws[0].BonePalette=bone.data();draws[0].BoneCount=1;
    Check(capture()==mapped,"identity skin preserves tangent/normal mapping");
    bone[0]=-.5f;bone[5]=.5f;
    Check(capture()[center]<lit,"mirrored skin transforms tangent direction");
    draws[0].Mesh=handle;draws[0].BonePalette=nullptr;draws[0].BoneCount=0;
    Ok(renderer.ReleaseMesh(skinned),"normal-mapped skin retirement");
    a.NormalImage={};a.Parameters.NormalScale=1;
    const auto channels=image(4,ImageFormat::Rgba8Linear,{255,0,128,255});
    a.OcclusionImage=channels;a.Parameters.OcclusionChannel=1;
    lighting.Count=0;lighting.Lights=nullptr;lighting.Sky.AmbientIntensity=1;
    Check(capture()[center]<3,"AO channel uses linear data and affects ambient");
    a.Parameters.OcclusionChannel=0;Check(capture()[center]>70,"AO channel selection is explicit");
    a.MetallicImage=channels;a.Parameters.Metallic=1;a.Parameters.MetallicChannel=0;
    Check(capture()[center]<3,"metallic texture suppresses diffuse ambient");
    a.Parameters.MetallicChannel=1;Check(capture()[center]>70,"alternate metallic channel preserves dielectric ambient");
    a.RoughnessImage=channels;a.Parameters.RoughnessChannel=2;lighting.Lights=&sun;lighting.Count=1;
    const auto rough=capture();a.Parameters.RoughnessChannel=1;Check(capture()!=rough,"roughness map changes actual PBR result");
    // Unused channels deliberately differ so these are distinct uploads.
    const auto metal=image(8,ImageFormat::Rgba8Linear,{15,0,45,255});
    const auto roughness=image(9,ImageFormat::Rgba8Linear,{20,30,128,255});
    const auto ao=image(10,ImageFormat::Rgba8Linear,{255,90,40,255});
    a.Parameters.RoughnessChannel=2;
    const auto checkOrm=[&](ImageHandle m,ImageHandle r,ImageHandle o) {
        a.MetallicImage=m;a.RoughnessImage=r;a.OcclusionImage=o;
        Check(capture()==rough,"separate and shared ORM textures preserve selected channels");
    };
    checkOrm(metal,roughness,ao);
    checkOrm(channels,channels,ao);
    checkOrm(metal,channels,channels);
    checkOrm(channels,roughness,channels);
    a={};a.Parameters.EmissiveFactor[0]=.5f;
    const auto emission=image(5,ImageFormat::Rgba8Srgb,{128,0,0,255});a.EmissiveImage=emission;
    a.Parameters.BaseColorFactor[0]=a.Parameters.BaseColorFactor[1]=a.Parameters.BaseColorFactor[2]=0;
    pixels=capture();Check(pixels[center]>88&&pixels[center]<98,"emissive sRGB texture decoded then linear factor applied");
    const auto transparent=image(6,ImageFormat::Rgba8Srgb,{255,255,255,0});a={};a.BaseColorImage=transparent;
    Check(capture()[center]>250,"Opaque does not silently alpha-clip");
    a.Alpha=AlphaMode::Clip;a.Parameters.AlphaCutoff=.5f;Check(capture()[center]<3,"explicit alpha clip discards");
    a.Parameters.AlphaCutoff=0;Check(capture()[center]>250,"alpha threshold is per-instance data");
    a={};a.DoubleSided=0;draws[0].ClipFromLocal[0]=-1;draws[0].WorldFromLocal[0]=-1;
    Check(capture()[center]<3,"single-sided reverse winding culled");
    a.DoubleSided=1;Check(capture()[center]>250,"double-sided reverse winding visible");
    a.NormalImage=emission;++frame.Target.Version;
    Check(renderer.Submit(frame,rejected)==Status::Invalid&&!rejected.Sequence,"sRGB texture refused in normal slot");
    a.NormalImage={};
    const std::array<std::uint8_t,8> uvPixels{255,0,0,255,0,255,0,255};
    ImageView uvImage{};uvImage.Identity=7;uvImage.Version=1;uvImage.Width=2;uvImage.Height=1;uvImage.RowBytes=8;uvImage.Pixels=uvPixels.data();
    ImageHandle uvHandle{};Ok(renderer.UploadImage(uvImage,uvHandle),"UV pattern upload");
    a={};a.BaseColorImage=uvHandle;a.Parameters.UvScale[0]=0;a.Parameters.UvOffset[0]=.25f;
    Check(capture()[center]>250&&capture()[center+1]<3,"UV scale/offset selects red texel");
    a.Parameters.UvOffset[0]=.75f;
    pixels=capture();Check(pixels[center]<3&&pixels[center+1]>250,"UV offset selects green texel");
    a.BaseColorImage=uvHandle;a.NormalImage=flat;a.MetallicImage=a.RoughnessImage=a.OcclusionImage=channels;a.EmissiveImage=emission;
    ++frame.Target.Version;Ticket inflight{};Ok(renderer.Submit(frame,inflight),"all texture slots in flight");
    for(auto h:{flat,tilted,channels,metal,roughness,ao,emission,transparent,uvHandle})Ok(renderer.ReleaseImage(h,true),"texture owners defer release through completion");
    Ok(renderer.ReleaseMesh(handle,true),"mesh owner defers release through completion");
    Ok(renderer.Wait(inflight),"frame pins all material textures through physical completion");
    Completion completed{};Ok(renderer.Poll(inflight,completed),"inflight material completion");
    Check(completed.State==CompletionState::Complete,"released texture owners do not invalidate GPU work");
    Ok(renderer.Release(inflight),"inflight material pins retire");
    ResourceStats stats{};Ok(renderer.ReadResourceStats(stats),"retirement accounting");
    Check(stats.ResidentImages==0&&stats.ResidentMeshes==0,"all material image and mesh storage retires");
}
} // namespace
int main() {
    try{AssetTests();TangentTests();GpuTests();std::puts("shader/material codecs, tangents, guards, instancing, overrides, PBR maps, UV, alpha and retirement: ok");return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"shader/material: %s\n",e.what());return 1;}
}

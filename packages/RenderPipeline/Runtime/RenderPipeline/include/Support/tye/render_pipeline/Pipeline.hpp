#pragma once

#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <RenderAssets/include/Support/tye/render_assets/AssetInputs.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <vector>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <memory>
namespace tye { class CommandBindContext; class CommandRunContext; }
namespace tye::render_pipeline {

// Code stays in the project module. Only the resulting GPU operations cross the ABI.
struct PassFrame {
    CommandRunContext& Command;
    const render::RenderControlApi& Render;
    void* Control;
    std::uint64_t View;
    std::uint32_t PassId;
};
struct PassLogic {
    virtual ~PassLogic()=default;
    virtual Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    virtual Result<void> Collect(const PassFrame&) { return Result<void>::Success(); }
};
struct PassType {
    std::string_view Name;
    std::string_view Defaults; // schema 1, without id, type or enabled
    std::unique_ptr<PassLogic> (*Create)() = nullptr;
    Result<json::Json::Object> Instantiate() const {
        auto fields=render_assets::DecodeObject(Defaults,Name);
        if (!fields) return fields;
        std::string operation;
        if (Name.empty() || Name.size()>95 || Name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=Name.npos ||
            !json::RequiredString(fields.Value(),"operation",operation) ||
            fields.Value().contains("type") || fields.Value().contains("id") || fields.Value().contains("enabled"))
            return Result<json::Json::Object>::Failure("render.pass_type","Invalid Pass type or defaults.");
        fields.Value().emplace("type",json::Json(std::string(Name)));
        fields.Value().emplace("enabled",json::Json(true));
        return fields;
    }
};
using PassCatalog=std::vector<PassType>;


class PreparedPipeline final {
public:
    struct Field {
        TypeId Id=0;
        std::string Name;
        float Default=0;
    };
    struct MaterialLayout {
        render::ShaderPassTag Target{};
        std::string Tag, Source;
        std::array<Field,4> Fields;
    };
    const auto& MaterialLayouts() const noexcept { return _layouts; }
    // Resolve retrieves the exact referenced source from the caller's asset
    // snapshot. The same resolver supplies resource and material descriptors.
    template<class Resolve>
    static Result<PreparedPipeline> Prepare(std::string_view config, std::uint64_t identity,
        std::uint64_t version, Resolve&& resolve, const PassCatalog& catalog = {}, render::PipelineId asset = {}) {
        using Output = Result<PreparedPipeline>;
        const auto fail = [](const char* message) {
            return Output::Failure("render.pipeline_binding", message);
        };
        auto root = render_assets::DecodeObject(config, "render pipeline");
        if (!root) return Output::Failure(root.GetError());
        const auto& object = root.Value();
        const auto* resources = json::Find(object, "resources");
        const auto* passes = json::Find(object, "passes");
        if (!identity || !version || !json::Only(object, {"schemaVersion","resources","passes"}) ||
            !resources || !resources->AsObject() || resources->AsObject()->empty() ||
            resources->AsObject()->size() > render::MaxGpuResources + render::MaxGpuBuffers ||
            !passes || !passes->AsArray() || passes->AsArray()->empty() ||
            passes->AsArray()->size() > render::MaxGpuPasses) return fail("Invalid render pipeline header.");

        PreparedPipeline pipeline;
        pipeline._identity = identity;
        pipeline._version = version;
        std::map<std::string, Resource, std::less<>> bindings;
        for (const auto& [name, reference] : *resources->AsObject()) {
            if (name.empty() || name.find('@') != name.npos || !reference.AsString() ||
                reference.AsString()->empty()) return fail("Invalid resource declaration.");
            const auto asset = resolve(*reference.AsString());
            if (!asset) return fail("Missing render target asset.");
            auto resource = render_assets::DecodeObject(*asset, *reference.AsString());
            if (!resource) return Output::Failure(resource.GetError());
            const auto& fields = resource.Value();
            std::string type, format;
            if (!json::RequiredString(fields,"type",type))
                return fail("Resource declaration requires a type.");
            const auto id = static_cast<std::uint32_t>(bindings.size() + 1);
            const auto* retained = json::Find(fields,"retained");
            if (retained && !retained->AsBool()) return fail("retained must be a boolean.");
            const bool keepOutput = retained && *retained->AsBool();
            if (type == "GpuBuffer") {
                const auto elements = render_assets::UInt(fields,"elementCount");
                const auto stride = render_assets::UInt(fields,"stride");
                if (!json::Only(fields,{"schemaVersion","type","elementCount","stride","retained","sharing"}) ||
                    !elements || !stride || !*elements || !*stride || *stride % 4 ||
                    std::uint64_t{*elements} * *stride > render::MaxGpuGraphBytes ||
                    pipeline._buffers.size() == render::MaxGpuBuffers)
                    return fail("GpuBuffer requires a positive element count and a four-byte-aligned stride.");
                const auto storage = keepOutput ? render::GpuStorage::Retained : render::GpuStorage::Frame;
                render::BufferBinding sharing;
                if (const auto* value=json::Find(fields,"sharing")) {
                    const auto* spec=value->AsObject();
                    std::string key,scope,access,pressure;
                    if (keepOutput || !spec || !json::Only(*spec,{"key","scope","access","pressure"}) ||
                        !json::RequiredString(*spec,"key",key) || !json::RequiredString(*spec,"scope",scope) ||
                        !json::RequiredString(*spec,"access",access) || !json::OptionalString(*spec,"pressure",pressure))
                        return fail("Invalid explicit GPU buffer sharing contract.");
                    sharing.Key=MakeTypeId(key);
                    if (scope=="world") sharing.Domain=render::BufferDomain::World;
                    else if (scope=="shared") sharing.Domain=render::BufferDomain::Shared;
                    else return fail("Expected world or shared buffer scope.");
                    if (access=="write") sharing.Role=render::BufferRole::Write;
                    else if (access=="clearOnExit") sharing.Role=render::BufferRole::ClearOnExit;
                    else if (access!="read") return fail("Expected read, clearOnExit or write access.");
                    if (pressure=="Wait") sharing.Pressure=render::BufferPressure::Wait;
                    else if (pressure=="Expand") sharing.Pressure=render::BufferPressure::Expand;
                    else if (!pressure.empty() && pressure!="Skip") return fail("Invalid buffer pressure policy.");
                    pipeline._shared=true;
                }
                pipeline._sharing[pipeline._buffers.size()]=sharing;
                pipeline._buffers.push_back({id,*elements,*stride,storage});
                bindings.emplace(name,Resource{id,sharing.Key && sharing.Role!=render::BufferRole::Write?"published":"",storage,true});
                continue;
            }
            const auto width = render_assets::UInt(fields, "width");
            const auto height = render_assets::UInt(fields, "height");
            const auto divisor = render_assets::UInt(fields, "scaleDivisor", 1);
            const auto samples = render_assets::UInt(fields, "samples",1);
            const auto* history = json::Find(fields, "history");
            if (!json::Only(fields,{"schemaVersion","type","format","width","height","scaleDivisor","samples","history","retained"}) ||
                type != "RenderTexture" || pipeline._resources.size() == render::MaxGpuResources ||
                !json::RequiredString(fields,"format",format) || !width || !height || !divisor ||
                bool(*width) != bool(*height) || *divisor == 0 || *divisor > 64 ||
                (*width != 0 && *divisor != 1) || (history && !history->AsBool()))
                return fail("Expected a RenderTexture asset with a compatible size.");
            static const std::map<std::string_view,render::GpuFormat> formats{
                {"target",render::GpuFormat::TargetColor},{"color8",render::GpuFormat::Color8},
                {"depth32",render::GpuFormat::Depth32},
                {"rgba16float",render::GpuFormat::Rgba16Float},{"r32float",render::GpuFormat::R32Float}};
            const auto gpuFormat = formats.find(format);
            if (gpuFormat == formats.end()) return fail("Unsupported render texture format.");
            if (keepOutput && ((history && *history->AsBool()) || gpuFormat->second == render::GpuFormat::TargetColor))
                return fail("Retained textures must be owned offscreen targets without history.");
            if (!samples || (*samples != 1 && (*samples != 2 || keepOutput || (history && *history->AsBool()) ||
                (gpuFormat->second != render::GpuFormat::Rgba16Float && gpuFormat->second != render::GpuFormat::Depth32))))
                return fail("2x MSAA requires a frame-local HDR or depth attachment.");
            const auto storage = *samples == 2 ? render::GpuStorage::FrameMsaa2 : history && *history->AsBool()
                ? render::GpuStorage::History : keepOutput ? render::GpuStorage::Retained : render::GpuStorage::Frame;
            pipeline._resources.push_back({id,gpuFormat->second,*width,*height,*divisor,storage});
            bindings.emplace(name,Resource{id,{},storage});
        }

        std::set<std::string> passNames, routes;
        std::map<std::string, std::uint32_t, std::less<>> programs;
        std::map<std::string_view,const PassType*> types;
        for (const auto& type:catalog)
            if (!types.emplace(type.Name,&type).second || !type.Instantiate()) return fail("Duplicate or invalid Pass type.");
        std::set<std::string> instanceNames;
        for (const auto& item : *passes->AsArray()) {
            const auto* fields = item.AsObject();
            if (!fields) return fail("Expected a Pass object.");
            json::Json::Object instance;
            std::string ref, instanceId;
            if (json::Find(*fields,"instance")) {
                if (!json::Only(*fields,{"instance","id"}) || !json::RequiredString(*fields,"instance",ref) ||
                    !ref.ends_with(".pass.json") || !json::RequiredString(*fields,"id",instanceId))
                    return fail("Expected a Pass id and .pass.json reference.");
                auto source=resolve(ref);
                if (!source) return Output::Failure(Error::Compose("render.pass_missing",{"Missing Pass instance ",ref}));
                auto decoded=render_assets::DecodeObject(*source,ref);
                if (!decoded) return Output::Failure(decoded.GetError());
                instance=std::move(decoded).Value();
                std::string type;
                if (!json::RequiredString(instance,"type",type) || !types.contains(type))
                    return Output::Failure(Error::Compose("render.pass_unknown",{"Unknown Pass type in ",ref}));
                const auto& descriptor=*types.at(type);
                auto defaults=descriptor.Instantiate();
                // Operation and native target belong to the declaration. Bindings are editable.
                for (auto key:{"operation","native"}) {
                    auto* a=json::Find(instance,key);
                    auto* b=json::Find(defaults.Value(),key);
                    std::string left,right;
                    if (a) json::AppendJson(left,*a);
                    if (b) json::AppendJson(right,*b);
                    if (left!=right) return fail("Instance does not match its declared GPU operation or native target.");
                }
                for (auto key:{"inputs","materials","buffers","color","depth","source","shadow"}) {
                    auto* a=json::Find(instance,key);
                    auto* b=json::Find(defaults.Value(),key);
                    if (bool(a)!=bool(b) || (b && b->AsArray() &&
                        (!a->AsArray() || a->AsArray()->size()!=b->AsArray()->size())))
                        return fail("Pass resource slots differ from the declared contract.");
                    if (a && std::string_view(key)=="buffers" && b->AsArray())
                        for (std::size_t i=0;i<b->AsArray()->size();++i)
                            if (bool((*a->AsArray())[i].AsString())!=bool((*b->AsArray())[i].AsString()))
                                return fail("Pass buffer access differs from the declared contract.");
                }
                if (instance.contains("id")) return fail("Instance identity belongs to the pipeline.");
                instance.erase("schemaVersion");
                instance.erase("type");
                instance.emplace("id",json::Json(instanceId));
                fields=&instance;
                if (descriptor.Create) pipeline._instances.emplace(instanceId,descriptor.Create);
            }
            if (!json::RequiredString(*fields,"id",instanceId) || !instanceNames.insert(instanceId).second)
                return fail("Missing or duplicate Pass identity.");
            if (auto* tag=json::Find(*fields,"tag");tag && (!tag->AsString() ||
                !render::ValidPassKey(*tag->AsString()) || !routes.insert(*tag->AsString()).second))
                return fail("Invalid or duplicate fixed Pass tag.");
            if (auto* enabled=json::Find(*fields,"enabled")) {
                if (!enabled->AsBool()) return fail("Pass enabled must be boolean.");
                if (!*enabled->AsBool()) continue;
            }
            std::string name, operation;
            if (!fields || !json::Only(*fields,{"id","operation","color","depth","source",
                    "shadow","materials","materialSlot","inputs","reflectionPlane","drawLayers","blend",
                    "buffers","workItems","trigger","native","parameters","tag","untagged","enabled","clear"}) ||
                !json::RequiredString(*fields,"id",name) || name.find('@') != name.npos ||
                !passNames.insert(name).second || !json::RequiredString(*fields,"operation",operation))
                return fail("Invalid or duplicate Pass declaration.");
            static const std::map<std::string_view,render::GpuOperation> operations{
                {"Clear",render::GpuOperation::Clear},{"Sky",render::GpuOperation::Sky},
                {"Forward",render::GpuOperation::Forward},{"DirectionalShadow",render::GpuOperation::DirectionalShadow},
                {"Copy",render::GpuOperation::Copy},{"Fullscreen",render::GpuOperation::Fullscreen},
                {"FullscreenGraph",render::GpuOperation::FullscreenGraph},
                {"PlanarReflection",render::GpuOperation::PlanarReflection},
                {"MeshGraph",render::GpuOperation::MeshGraph},
                {"Compute",render::GpuOperation::Compute},
                {"Upload",render::GpuOperation::Upload},
                {"NativeRender",render::GpuOperation::NativeRender},
                {"NativeCompute",render::GpuOperation::NativeCompute},
                {"Output",render::GpuOperation::Output}};
            const auto gpuOperation = operations.find(operation);
            if (gpuOperation == operations.end()) return fail("Unsupported Pass operation.");
            render::GpuPass pass{};
            pass.Id = static_cast<std::uint32_t>(pipeline._passes.size()+1);
            pass.Operation = gpuOperation->second;
            if (const auto* field = json::Find(*fields,"tag")) {
                const auto* tag = field->AsString();
                if (pass.Operation != render::GpuOperation::MeshGraph || !tag || !render::ValidPassKey(*tag)) return fail("Invalid mesh pass tag.");
                pass.MeshTag = MakeTypeId(*tag);
                pass.PipelineAsset=asset;
            }
            if (const auto* field = json::Find(*fields,"untagged")) {
                const auto* rule = field->AsString();
                if (!pass.MeshTag || !rule) return fail("Untagged policy requires a mesh pass tag.");
                if (*rule == "slotZero") pass.Untagged = render::MissingMeshTag::UseSlotZero;
                else if (*rule != "skip") return fail("Invalid untagged mesh policy.");
            }
            if (const auto* trigger = json::Find(*fields,"trigger")) {
                const auto* value = trigger->AsString();
                if (!value) return fail("Pass trigger must be a string.");
                if (*value == "onChange") pass.Trigger = render::GpuPassTrigger::OnChange;
                else if (*value == "onInputs") pass.Trigger = render::GpuPassTrigger::OnInputs;
                else if (*value == "manual") pass.Trigger = render::GpuPassTrigger::Manual;
                else if (*value != "everyFrame") return fail("Unsupported Pass trigger.");
            }
            pipeline._passIds.emplace(name,pass.Id);
            if (pipeline._instances.contains(name)) pipeline._collectOrder.push_back(name);
            const bool compute = pass.Operation == render::GpuOperation::Compute;
            const bool nativeCompute = pass.Operation == render::GpuOperation::NativeCompute;
            const bool native = nativeCompute || pass.Operation == render::GpuOperation::NativeRender;
            const bool upload = pass.Operation == render::GpuOperation::Upload;
            const bool graphInputs = upload || native || compute || pass.Operation == render::GpuOperation::MeshGraph ||
                pass.Operation == render::GpuOperation::FullscreenGraph;
            const auto* nativeField = json::Find(*fields,"native");
            const auto* parameters = json::Find(*fields,"parameters");
            if (native) {
                const auto* binding = nativeField ? nativeField->AsObject() : nullptr;
                std::string capability, entry, platform, backend;
                if (!binding || !json::Only(*binding,{"capability","entry","platform","backend"}) ||
                    !json::RequiredString(*binding,"capability",capability) ||
                    !json::RequiredString(*binding,"entry",entry))
                    return fail("A native pass requires a capability and entry name.");
                if (!json::RequiredString(*binding,"platform",platform) ||
                    !json::RequiredString(*binding,"backend",backend) || platform.empty() || backend.empty())
                    return Output::Failure(Error::Compose("render.native_target_missing",
                        {"Pass ",name," requires native.platform and native.backend."}));
                // The current SDK has one native execution target. Validate before
                // acquiring any project capability or replacing a view's plan.
#if defined(__APPLE__) && TARGET_OS_OSX
                if (platform != "macOS" || backend != "Metal")
                    return Output::Failure(Error::Compose("render.native_target_unsupported",
                        {"Pass ",name," requires ",platform,"/",backend,". Available target is macOS/Metal."}));
#else
                return Output::Failure(Error::Compose("render.native_target_unsupported",
                    {"Pass ",name," requires ",platform,"/",backend,". No native backend for this target."}));
#endif
                pass.NativeCapability = MakeTypeId(capability);
                pass.NativeEntry = MakeTypeId(entry);
                if (parameters) {
                    const auto* values = parameters->AsArray();
                    if (!values || values->size() != 4) return fail("A native pass accepts four numeric parameters.");
                    for (std::size_t i = 0; i < values->size(); ++i) {
                        const auto* number = (*values)[i].AsNumber();
                        if (!number || !std::isfinite(*number) || std::abs(*number) > std::numeric_limits<float>::max())
                            return fail("Invalid native Pass parameter.");
                        pass.Parameters[i] = static_cast<float>(*number);
                    }
                }
            } else if (!nativeField && parameters && pass.Operation==render::GpuOperation::DirectionalShadow) {
                const auto* values=parameters->AsArray();
                if(!values || values->size()!=1 || !values->front().AsNumber() ||
                   !(*values->front().AsNumber()>=0 && *values->front().AsNumber()<=8))
                    return fail("DirectionalShadow expects a PCSS radius scale in [0,8].");
                pass.Parameters[0]=static_cast<float>(*values->front().AsNumber());
            } else if (!nativeField && parameters && pass.Operation==render::GpuOperation::Forward) {
                const auto* values=parameters->AsArray();
                if(!values || values->size()!=4)return fail("Forward expects channel, wetness, wet roughness scale and cutout filtering.");
                for(unsigned i=0;i<4;++i) {
                    const auto* n=(*values)[i].AsNumber();
                    if(!n || !(*n>=0 && *n<=(i?1.:9.)) || (!i && std::floor(*n)!=*n))
                        return fail("Invalid Forward parameter.");
                    pass.Parameters[i]=static_cast<float>(*n);
                }
            } else if (nativeField || parameters) {
                return fail("Unexpected native binding or pass parameters.");
            }
            const auto workItems = render_assets::UInt(*fields,"workItems");
            if (!workItems || (compute ? !*workItems : json::Find(*fields,"workItems") != nullptr))
                return fail("Only Compute requires a positive workItems count.");
            pass.WorkItems = *workItems;
            const auto layers = render_assets::UInt(*fields, "drawLayers");
            if (!layers) return fail("Invalid draw layer mask.");
            pass.DrawLayers = *layers;
            if (const auto* blend = json::Find(*fields, "blend")) {
                const auto* value = blend->AsString();
                if (pass.Operation != render::GpuOperation::MeshGraph || !value)
                    return fail("MeshGraph blend mode must be a string.");
                if (*value == "premultipliedAlpha")
                    pass.MeshBlend = render::GpuMeshBlend::PremultipliedAlpha;
                else if (*value == "additive")
                    pass.MeshBlend = render::GpuMeshBlend::Additive;
                else if (*value != "opaque")
                    return fail("Invalid MeshGraph blend mode.");
            }
            if (const auto* reflectionPlane = json::Find(*fields,"reflectionPlane")) {
                const auto* values = reflectionPlane->AsArray();
                if (pass.Operation != render::GpuOperation::PlanarReflection ||
                    !values || values->size() != std::size(pass.ReflectionPlane))
                    return fail("PlanarReflection requires four world-plane coefficients.");
                for (std::size_t i = 0; i < values->size(); ++i) {
                    const auto* number = (*values)[i].AsNumber();
                    if (!number || !std::isfinite(*number) || std::abs(*number) > std::numeric_limits<float>::max())
                        return fail("Invalid reflection plane coefficient.");
                    pass.ReflectionPlane[i] = static_cast<float>(*number);
                }
            } else if (pass.Operation == render::GpuOperation::PlanarReflection) {
                return fail("Missing PlanarReflection world plane.");
            }
            const auto bindResource = [&](const json::Json* value, std::uint32_t& output,
                bool writes, render::AttachmentLoad* load = nullptr, bool buffer = false) {
                if (!value) return true;
                if (!value->AsString()) return false;
                const std::string_view token = *value->AsString();
                const auto split = token.find('@');
                const auto found = bindings.find(token.substr(0,split));
                if (found == bindings.end() || found->second.Buffer != buffer) return false;
                auto& resource = found->second;
                if (split != token.npos) {
                    const auto producer = token.substr(split+1);
                    if (producer.empty() || producer != resource.Writer) return false;
                } else {
                    if (!writes) return false;
                    if (load) *load = render::AttachmentLoad::Clear;
                }
                if (writes && load) {
                    if (auto* clear=json::Find(*fields,"clear")) {
                        if (!clear->AsObject() || !json::Only(*clear->AsObject(),{"color","depth"})) return false;
                        const auto* strategy=json::Find(*clear->AsObject(),load==&pass.ColorLoad?"color":"depth");
                        if (strategy) {
                            auto* mode=strategy->AsString();
                            if (!mode) return false;
                            if (*mode=="Clear") *load=render::AttachmentLoad::Clear;
                            else if (*mode=="ClearOnFirstWrite")
                                *load=resource.Writer.empty()?render::AttachmentLoad::Clear:render::AttachmentLoad::Load;
                            else if (*mode=="Load" && !resource.Writer.empty()) *load=render::AttachmentLoad::Load;
                            else return false;
                        }
                    }
                }
                output = resource.Id;
                if (writes) resource.Writer = name;
                return true;
            };
            const auto attach = [&](std::string_view key, std::uint32_t& output,
                bool writes, render::AttachmentLoad* load = nullptr) {
                return bindResource(json::Find(*fields,key), output, writes, load);
            };
            if (const auto* inputs = json::Find(*fields,"inputs")) {
                const auto* array = inputs->AsArray();
                if (!graphInputs || !array ||
                    array->size() > render::MaxGpuTextureInputs)
                    return fail("Invalid programmable Pass texture inputs.");
                for (const auto& input : *array) {
                    const auto slot = pass.TextureInputCount;
                    if (const auto* history = input.AsObject()) {
                        const auto* previous = json::Find(*history, "previous");
                        if (!previous || !previous->AsString() || history->size() != 1)
                            return fail("Expected a previous-frame texture reference.");
                        const auto found = bindings.find(*previous->AsString());
                        if (found == bindings.end() || found->second.Storage != render::GpuStorage::History)
                            return fail("Previous-frame input requires a history texture.");
                        pass.TextureInputs[slot] = found->second.Id;
                        pass.PreviousTextureInputsMask |= 1u << slot;
                    } else if (!bindResource(&input, pass.TextureInputs[slot], false)) {
                        return fail("A Pass texture input has no available producer.");
                    }
                    ++pass.TextureInputCount;
                }
            }
            if (const auto* buffers = json::Find(*fields,"buffers")) {
                const auto* array = buffers->AsArray();
                if (!graphInputs || !array || array->size() > render::MaxGpuBufferBindings)
                    return fail("Invalid programmable Pass buffer bindings.");
                for (const auto& entry : *array) {
                    const auto slot = pass.BufferCount;
                    if (const auto* output = entry.AsObject()) {
                        const auto* token = json::Find(*output,"write");
                        if ((!compute && !nativeCompute && !upload) || output->size() != 1 || !token || !token->AsString() ||
                            token->AsString()->find('@') != std::string::npos ||
                            !bindResource(token,pass.Buffers[slot],true,nullptr,true))
                            return fail("Compute buffer output requires an unversioned GpuBuffer name.");
                        pass.BufferWriteMask |= 1u << slot;
                    } else if (!bindResource(&entry,pass.Buffers[slot],false,nullptr,true)) {
                        return fail("A buffer input has no available producer.");
                    }
                    ++pass.BufferCount;
                }
            }
            if (upload && (pass.BufferCount != 1 || pass.BufferWriteMask != 1 || pass.TextureInputCount ||
                           pass.Trigger != render::GpuPassTrigger::Manual || pass.Color || pass.Depth))
                return fail("Upload requires a manual trigger and one retained output buffer.");
            if ((compute || nativeCompute) && !pass.BufferWriteMask) return fail("Compute requires a GpuBuffer output.");
            if (!attach("source",pass.Source,false) || !attach("shadow",pass.SampleDepth,false) ||
                !attach("color",pass.Color,pass.Operation != render::GpuOperation::Output,&pass.ColorLoad) ||
                !attach("depth",pass.Depth,pass.MeshBlend == render::GpuMeshBlend::Opaque,&pass.DepthLoad))
                return fail("A Pass resource is missing or its referenced version is unavailable at this position.");
            const auto* materials = json::Find(*fields,"materials");
            if (pass.Operation == render::GpuOperation::Fullscreen || (graphInputs && !native && !upload)) {
                const auto selected = render_assets::UInt(*fields,"materialSlot");
                const auto* array = materials ? materials->AsArray() : nullptr;
                if (!selected || !array || *selected >= array->size() ||
                    (pass.MeshTag && (array->size() > render::MaxMeshMaterialSlots ||
                                     json::Find(*fields,"materialSlot")))) return fail("Invalid Material slot.");
                if (pass.MeshTag) pass.MeshMaterialCount = static_cast<std::uint32_t>(array->size());
                for (std::size_t index = 0; index < array->size(); ++index) {
                    if (const auto* inherited = (*array)[index].AsObject()) {
                        const auto* model = json::Find(*inherited,"modelMaterial");
                        if (!pass.MeshTag || inherited->size() != 1 || !model ||
                            !model->AsBool() || !*model->AsBool()) return fail("Invalid model Material slot.");
                        continue;
                    }
                    const auto* reference = (*array)[index].AsString();
                    if (!reference || reference->empty()) return fail("Invalid Material reference.");
                    const auto bytes = resolve(*reference);
                    if (!bytes) return fail("Missing Pass Material asset.");
                    auto material = render_assets::DecodeObject(*bytes,*reference);
                    if (!material) return Output::Failure(material.GetError());
                    const auto& values = material.Value();
                    std::string shader;
                    const auto* params = json::Find(values,"parameters");
                    const auto* useModel = json::Find(values,"useModelInputs");
                    const auto* constants = params ? params->AsArray() : nullptr;
                    if (!json::Only(values,{"schemaVersion","shader","parameters","useModelInputs","layout"}) ||
                        (useModel && (!pass.MeshTag || !useModel->AsBool())) ||
                        !json::RequiredString(values,"shader",shader) ||
                        (params && (!constants || constants->size() != 4)))
                        return fail("Invalid programmable pass Material.");
                    std::array<float,4> parameters{};
                    if (constants) for (std::size_t i = 0; i < constants->size(); ++i) {
                        const auto* number = (*constants)[i].AsNumber();
                        if (!number || std::abs(*number) > std::numeric_limits<float>::max())
                            return fail("Invalid Material parameter.");
                        parameters[i] = static_cast<float>(*number);
                    }
                    if (!pass.MeshTag && index != *selected) continue;
                    auto program = programs.find(shader);
                    if (program == programs.end()) {
                        const auto source = resolve(shader);
                        if (!source || source->empty()) return fail("Missing pass Material program.");
                        if (pipeline._programs.size() == render::MaxGpuPrograms)
                            return fail("Too many distinct GPU programs.");
                        const auto id = static_cast<std::uint32_t>(pipeline._programs.size()+1);
                        if (shader.ends_with(".metalbin.json")) {
                            auto binary = DecodeMetalLibrary(*source,shader);
                            if (!binary) return Output::Failure(binary.GetError());
                            pipeline._programs.push_back({std::move(binary).Value(),
                                render::GpuProgramFormat::MetalFullscreenLibrary});
                        } else {
                            if (source->size() > render::MaxFullscreenShaderBytes)
                                return fail("Pass Material program exceeds the source size limit.");
                            const auto format = shader.ends_with(".deform.metal") ?
                                render::GpuProgramFormat::MetalMeshDeformationV1 : render::GpuProgramFormat::MetalSource;
                            pipeline._programs.push_back({std::string(*source),format});
                        }
                        program = programs.emplace(std::move(shader),id).first;
                    }
                    const auto format = pipeline._programs[program->second-1].Format;
                    if (format == render::GpuProgramFormat::MetalFullscreenLibrary &&
                        pass.Operation != render::GpuOperation::Fullscreen)
                        return fail("The offline library contract requires a Fullscreen pass.");
                    if (format == render::GpuProgramFormat::MetalMeshDeformationV1 &&
                        pass.Operation != render::GpuOperation::MeshGraph)
                        return fail("The vertex deformation contract requires a MeshGraph pass.");
                    if (pass.MeshTag) {
                        auto& slot = pass.MeshMaterials[index];
                        MaterialLayout layout;
                        layout.Tag=*json::Find(*fields,"tag")->AsString();
                        layout.Target={pass.MeshTag,static_cast<std::uint32_t>(index)};
                        layout.Source=*reference;
                        const auto* list=json::Find(values,"layout");
                        if (list && (!list->AsArray() || list->AsArray()->empty() || list->AsArray()->size()>4))
                            return fail("Mesh layout expects one to four float fields.");
                        const auto count=list?list->AsArray()->size():4u;
                        for(unsigned i=0;i<count;++i) {
                            std::string key=shader+"."+std::to_string(i),label="XYZW";
                            label=label.substr(i,1);
                            if (list) {
                                const auto* field=(*list->AsArray())[i].AsObject();
                                if (!field || !json::Only(*field,{"id","name"}) ||
                                    !json::RequiredString(*field,"id",key) || key.empty() || key.size()>96 ||
                                    !json::RequiredString(*field,"name",label) || label.empty() || label.size()>96)
                                    return fail("Mesh layout requires field id and display name.");
                            }
                            auto id=MakeTypeId(std::string("float:")+key);
                            if (!id || std::find(slot.Fields,slot.Fields+i,id)!=slot.Fields+i)
                                return fail("Duplicate mesh parameter id.");
                            slot.Fields[i]=id;
                            layout.Fields[i]={id,label,parameters[i]};
                        }
                        pipeline._layouts.push_back(std::move(layout));
                        slot.Shader = program->second;
                        slot.UseModelInputs = useModel && *useModel->AsBool();
                        std::copy(parameters.begin(),parameters.end(),slot.Parameters);
                    } else {
                        pass.Shader = program->second;
                        std::copy(parameters.begin(),parameters.end(),pass.Parameters);
                    }
                }
            } else if (materials || json::Find(*fields,"materialSlot")) {
                return fail("Material arrays require a programmable pass.");
            }
            if (auto* clear=json::Find(*fields,"clear")) {
                if (!clear->AsObject() || !json::Only(*clear->AsObject(),{"color","depth"}) ||
                    (clear->AsObject()->contains("color") && (!pass.Color || pass.Operation==render::GpuOperation::Output ||
                        pass.Operation==render::GpuOperation::Copy)) ||
                    (clear->AsObject()->contains("depth") && (!pass.Depth || pass.MeshBlend!=render::GpuMeshBlend::Opaque)))
                    return fail("Only writable attachments can declare a clear policy.");
            }
            pipeline._passes.push_back(pass);
        }
        if (pipeline._passes.empty() || pipeline._passes.back().Operation!=render::GpuOperation::Output)
            return fail("A pipeline must end with an enabled Output pass.");
        return Output::Success(std::move(pipeline));
    }

    using Locals=std::map<std::string,std::unique_ptr<PassLogic>,std::less<>>;
    Result<void> BindInstances(CommandBindContext& context,Locals& output) const {
        Locals locals;
        for (const auto& [name,create]:_instances) if (create) {
            auto logic=create();
            if (!logic) return Result<void>::Failure("render.pass_factory","Pass factory returned null.");
            auto result=logic->Bind(context);
            if (!result) return result;
            locals.emplace(name,std::move(logic));
        }
        output.swap(locals);
        return Result<void>::Success();
    }
    Result<void> Collect(Locals& locals,CommandRunContext& context,const render::RenderControlApi& api,
                         void* control,std::uint64_t view) const {
        try {
            for (const auto& name:_collectOrder) {
                auto it=locals.find(name);
                if (it==locals.end()) return Result<void>::Failure("render.pass_local","Missing bound Pass state.");
                auto status=it->second->Collect({context,api,control,view,PassId(name)});
                if (!status) return status;
            }
        } catch (...) {return Result<void>::Failure("render.collect_failed","Project Pass collection threw an exception.");}
        return Result<void>::Success();
    }
    bool CompatiblePreview(const PreparedPipeline& active) {
        if (_instances!=active._instances) return false;
        for (auto& pass:_passes) if (pass.NativeCapability) {
            auto old=std::find_if(active._passes.begin(),active._passes.end(),[&](const auto& p){
                return p.NativeCapability==pass.NativeCapability && p.NativeEntry==pass.NativeEntry &&
                    p.Operation==pass.Operation;
            });
            if (old==active._passes.end()) return false;
            pass.NativeOwner=old->NativeOwner;
        }
        return true;
    }

    template<class Consume>
    auto WithGraph(Consume&& consume) const {
        std::array<render::FullscreenShader,render::MaxGpuPrograms> shaders{};
        for (std::uint32_t i = 0; i < _programs.size(); ++i) {
            const auto& program = _programs[i];
            shaders[i] = {i+1,static_cast<std::uint32_t>(program.Bytes.size()),program.Bytes.data(),program.Format};
        }
        const render::GpuGraphView graph{sizeof(render::GpuGraphView),_boundIdentity ? _boundIdentity : _identity,_version,
            _resources.data(),static_cast<std::uint32_t>(_resources.size()),
            _passes.data(),static_cast<std::uint32_t>(_passes.size()),
            shaders.data(),static_cast<std::uint32_t>(_programs.size()),
            _buffers.data(),static_cast<std::uint32_t>(_buffers.size())};
        if (_shared) {
            render::ScopedGpuGraph scoped{graph};
            scoped.Graph.StructSize=sizeof(scoped);
            std::copy(_sharing.begin(),_sharing.end(),scoped.Bindings);
            return consume(std::as_const(scoped.Graph));
        }
        return consume(graph);
    }

    render::Status Publish(const render::RenderControlApi& api, void* control,
        std::uint64_t view) const noexcept {
        if (!api.PublishViewGpuGraph || !control || !view) return render::Status::Invalid;
        return WithGraph([&](const auto& graph) { return api.PublishViewGpuGraph(control,view,&graph); });
    }

    std::uint32_t PassId(std::string_view name) const noexcept {
        const auto found = _passIds.find(name);
        return found == _passIds.end() ? 0 : found->second;
    }

    // Called from the owning project command's Bind window. The recorded
    // provider dependencies make source replacement rebind from the actual
    // module closure. Render independently pins those exact owners at adoption.
    template<class BindContext>
    Result<void> BindNativeProviders(BindContext& context) {
        auto passes = _passes;
        std::map<TypeId,ModuleGenerationOwner> owners;
        for (auto& pass : passes) {
            if (!pass.NativeCapability) continue;
            auto owner = owners.find(pass.NativeCapability);
            if (owner == owners.end()) {
                auto acquired = context.RequireCapabilityData({pass.NativeCapability,
                    render::NativeGpuPassApi::Version,sizeof(render::NativeGpuPassApi),render::NativeGpuPassApi::Contract});
                if (!acquired) return Result<void>::Failure(acquired.GetError());
                owner = owners.emplace(pass.NativeCapability,acquired.Value().Owner).first;
            }
            pass.NativeOwner = owner->second;
        }
        auto boundIdentity = _identity;
        for (const auto& [capability,owner] : owners) {
            for (auto value : {capability,std::uint64_t{owner.Module.Index},
                               std::uint64_t{owner.Module.Generation},owner.CodeGeneration}) {
                boundIdentity ^= value;
                boundIdentity *= 1099511628211ull;
            }
        }
        _passes.swap(passes);
        _boundIdentity = owners.empty() ? 0 : boundIdentity ? boundIdentity : 1;
        return Result<void>::Success();
    }

private:
    std::vector<std::string> _collectOrder;
    std::map<std::string,decltype(PassType::Create),std::less<>> _instances;
    std::map<std::string,std::uint32_t,std::less<>> _passIds;
    static Result<std::string> DecodeMetalLibrary(std::string_view input, std::string_view name) {
        using Output = Result<std::string>;
        const auto limits = CheckJsonInputLimits(input,name,
            {.Bytes=65536,.Depth=2,.Nodes=8,.StringBytes=render::MaxFullscreenLibraryBytes*2u,.ContainerEntries=3});
        if (!limits) return Output::Failure(limits.GetError());
        json::Json data(nullptr);
        std::string error;
        if (!json::Parser(input).Parse(data,error) || !data.AsObject() || !json::Schema(*data.AsObject(),1))
            return Output::Failure("render.shader_artifact","Expected a version 1 Metal library descriptor.");
        const auto& object = *data.AsObject();
        std::string contract;
        const auto* entry = json::Find(object,"metalLibrary");
        const auto* bytes = entry ? entry->AsString() : nullptr;
        if (!json::Only(object,{"schemaVersion","contract","metalLibrary"}) ||
            !json::RequiredString(object,"contract",contract) || contract != "tye.render.fullscreen.v1" ||
            !bytes || bytes->size() < 8 || bytes->size() % 2 ||
            bytes->size() > render::MaxFullscreenLibraryBytes*2u)
            return Output::Failure("render.shader_artifact","Invalid fullscreen Metal library descriptor.");
        const auto digit = [](char c) {
            if (c >= '0' && c <= '9') return c-'0';
            if (c >= 'a' && c <= 'f') return c-'a'+10;
            return -1;
        };
        std::string payload(bytes->size()/2,'\0');
        for (std::size_t i = 0; i < payload.size(); ++i) {
            const auto high = digit((*bytes)[i*2]), low = digit((*bytes)[i*2+1]);
            if (high < 0 || low < 0)
                return Output::Failure("render.shader_artifact","The library payload must be lowercase hexadecimal.");
            payload[i] = static_cast<char>((high<<4) | low);
        }
        if (!payload.starts_with("MTLB"))
            return Output::Failure("render.shader_artifact","The payload must be a Metal library.");
        return Output::Success(std::move(payload));
    }

    struct Resource final {
        std::uint32_t Id;
        std::string Writer;
        render::GpuStorage Storage;
        bool Buffer = false;
    };
    std::uint64_t _identity = 0, _version = 0, _boundIdentity = 0;
    std::vector<render::GpuResource> _resources;
    bool _shared=false;
    std::array<render::BufferBinding,render::MaxGpuBuffers> _sharing{};
    std::vector<render::GpuBufferResource> _buffers;
    std::vector<render::GpuPass> _passes;
    std::vector<MaterialLayout> _layouts;
    struct Program final {
        std::string Bytes;
        render::GpuProgramFormat Format;
    };
    std::vector<Program> _programs;
};

} // namespace tye::render_pipeline

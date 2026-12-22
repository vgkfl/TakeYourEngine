#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentOverrides.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <ProjectManager/include/Support/tye/project/WorldDocument.hpp>

namespace tye::scene_content {
struct WorldContentInstance final {
    AuthoredId Id{};
    AssetReference Asset;
    std::vector<ComponentOverride> Overrides;
    friend bool operator==(const WorldContentInstance&,const WorldContentInstance&)=default;
};
struct WorldContentDocument final {
    ContentDocument Loose;
    std::vector<WorldContentInstance> Instances;
};
template<class ResolveKind>
Result<ContentDocument> MakeWorldScene(const WorldContentDocument& world, ResolveKind&& resolveKind) {
    if (world.Loose.Kind != Scene || !world.Loose.References.empty())
        return Result<ContentDocument>::Failure("content.world_loose_invalid",
            "World-owned content requires a Scene document and a separate instance table.");
    auto scene = world.Loose;
    scene.References.reserve(world.Instances.size());
    for (const auto& instance : world.Instances) {
        auto kind = resolveKind(instance);
        if (!kind) return Result<ContentDocument>::Failure(kind.GetError());
        scene.References.push_back({instance.Id, instance.Asset, instance.Overrides, kind.Value()});
    }
    auto valid = ValidateContent(scene);
    if (!valid) return Result<ContentDocument>::Failure(valid.GetError());
    CanonicalizeContent(scene);
    return Result<ContentDocument>::Success(std::move(scene));
}
inline Result<WorldContentDocument> DecodeWorldContent(const project::WorldDocument& world){
    using namespace scene_document::content_json;
    const auto fail=[](std::string_view message){return Result<WorldContentDocument>::Failure("content.world_invalid",message);};
    WorldContentDocument content;
    Json::Object loose{{"schemaVersion",Number(1)},{"kind",Json(std::string("scene"))},{"entities",*Get(world.Object,"entities")},{"exemptions",Json(Json::Array{})}};
    std::string text;json::AppendJson(text,Json(std::move(loose)));
    auto parsed=DecodeContentText(text);if(!parsed)return Result<WorldContentDocument>::Failure(parsed.GetError());
    content.Loose=std::move(parsed).Value();
    const auto* instances=Array(world.Object,"instances");if(!instances)return fail("World instance declarations are missing.");
    for(const auto& input:*instances){const auto* row=input.AsObject();WorldContentInstance instance;
        if(!row || !ReadId(Get(*row,"id"),instance.Id))return fail("Invalid World instance identity.");
        FieldValue reference;
        if(!Get(*row,"asset") || !ReadValue("asset",*Get(*row,"asset"),reference))return fail("Invalid World instance source.");
        instance.Asset=std::get<AssetReference>(std::move(reference));
        const auto* overrides=Array(*row,"overrides");if(!overrides)return fail("World instance overrides are missing.");
        std::set<std::tuple<std::uint64_t,std::uint64_t,TypeId>> seen;
        for(const auto& value:*overrides){const auto* override=value.AsObject();ComponentOverride local;
            if(!override || !json::Only(*override,{"entity","record"}) || !ReadId(Get(*override,"entity"),local.Entity) ||
                !Get(*override,"record") || !ReadRecord(*Get(*override,"record"),local.Record) || !seen.emplace(local.Entity.High,local.Entity.Low,local.Record.Type).second)
                return fail("Invalid or duplicate World component override.");
            instance.Overrides.push_back(std::move(local));
        }
        content.Instances.push_back(std::move(instance));
    }
    return Result<WorldContentDocument>::Success(std::move(content));
}
inline Result<std::string> EncodeWorldContent(project::WorldDocument definition,const WorldContentDocument& content){
    using namespace scene_document::content_json;
    if(content.Loose.Kind!=Scene || content.Loose.Primary.IsValid() || !content.Loose.Exemptions.empty() || !content.Loose.References.empty())
        return Result<std::string>::Failure("content.world_loose_invalid","World-owned entities require a separate instance table and cannot declare source exemptions or a primary member.");
    auto loose=EncodeContentText(content.Loose);if(!loose)return Result<std::string>::Failure(loose.GetError());
    Json document(nullptr);std::string error;
    if(!json::Parser(loose.Value()).Parse(document,error))return Result<std::string>::Failure("content.world_invalid",error);
    definition.Object.insert_or_assign("entities",*Get(*document.AsObject(),"entities"));
    Json::Array instances;auto ordered=content.Instances;
    std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return IdKey(a.Id)<IdKey(b.Id);});
    for(auto& instance:ordered){Json::Array overrides;
        std::sort(instance.Overrides.begin(),instance.Overrides.end(),[](const auto& a,const auto& b){return std::tie(a.Entity.High,a.Entity.Low,a.Record.Type)<std::tie(b.Entity.High,b.Entity.Low,b.Record.Type);});
        for(auto& local:instance.Overrides){std::sort(local.Record.Fields.begin(),local.Record.Fields.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});overrides.emplace_back(Json::Object{{"entity",Json(IdText(local.Entity))},{"record",WriteRecord(local.Record)}});}
        instances.emplace_back(Json::Object{{"id",Json(IdText(instance.Id))},{"asset",WriteValue(FieldValue(instance.Asset))},{"overrides",Json(std::move(overrides))}});
    }
    definition.Object.insert_or_assign("instances",Json(std::move(instances)));
    std::string output;Pretty(output,Json(std::move(definition.Object)));output+='\n';
    auto valid=project::ParseWorldDocument(output);if(!valid)return Result<std::string>::Failure(valid.GetError());
    auto parsed=DecodeWorldContent(valid.Value());if(!parsed)return Result<std::string>::Failure(parsed.GetError());
    return Result<std::string>::Success(std::move(output));
}
} // namespace tye::scene_content

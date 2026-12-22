#pragma once
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <array>
#include <set>

namespace tye::project {
// The World file owns execution selection. Entity/override payloads stay
// opaque here and must be validated by the selected content adapters before
// activation. ProjectManager never interprets domain component fields.
struct WorldDocument final {
    json::Json::Object Object;
};
inline Result<WorldDocument> ParseWorldDocument(std::string_view text) {
    using json::Json;
    const auto fail = [](std::string_view message) {
        return Result<WorldDocument>::Failure("project.world_content_invalid",message);
    };
    Json root(nullptr); std::string error;
    if (!json::Parser(text).Parse(root,error)) return fail(error);
    const auto* object=root.AsObject();
    if (!object || !json::Schema(*object,2) || !json::Only(*object,
        {"schemaVersion","name","validation","install","optionalCommands","commandPortDependencies","entities","instances"}))
        return fail("World files require schema 2 and contain execution selection, loose entities and content instances.");
    std::string name,validation;
    if (!json::RequiredString(*object,"name",name) || name.size()>256 || name.find('\0')!=name.npos ||
        !json::RequiredString(*object,"validation",validation) ||
        (validation!="debug" && validation!="release" && validation!="safe")) return fail("Invalid World name or validation mode.");
    const auto array=[&](std::string_view key)->const Json::Array* {
        const auto* value=json::Find(*object,key);return value?value->AsArray():nullptr;
    };
    const auto uniqueText=[&](std::string_view key,std::size_t limit) {
        const auto* rows=array(key);if(!rows || rows->size()>limit)return false;
        std::set<std::string_view> seen;
        for(const auto& row:*rows) {
            const auto* value=row.AsString();
            if(!value || value->empty() || value->size()>256 || value->find('\0')!=value->npos || !seen.insert(*value).second)return false;
        }
        return true;
    };
    if(!uniqueText("install",256) || !uniqueText("optionalCommands",4096))return fail("World installations and Commands require unique bounded stable names.");
    const auto* dependencies=array("commandPortDependencies");
    if(!dependencies || dependencies->size()>16384)return fail("Invalid World Command dependency extent.");
    std::set<std::array<std::string,5>> edges;
    for(const auto& row:*dependencies) {
        const auto* edge=row.AsObject();std::array<std::string,5> key;
        if(!edge || !json::Only(*edge,{"firstModule","firstPort","secondModule","secondPort","activationModule"}))return fail("Invalid World Command dependency.");
        unsigned i=0;
        for(const auto field:{"firstModule","firstPort","secondModule","secondPort","activationModule"}) {
            if(!json::RequiredString(*edge,field,key[i]) || key[i].size()>256 || key[i].find('\0')!=key[i].npos)return fail("Invalid World Command identity.");
            ++i;
        }
        if(!edges.insert(std::move(key)).second)return fail("Duplicate World Command dependency.");
    }
    const auto* entities=array("entities");const auto* instances=array("instances");
    if(!entities || entities->size()>4096 || !instances || instances->size()>4096)return fail("Invalid World content extent.");
    for(const auto& entity:*entities)if(!entity.AsObject())return fail("A World loose entity must be an author record.");
    const auto identity=[](const Json* value) {
        const auto* textValue=value?value->AsString():nullptr;
        if(!textValue || textValue->size()!=32)return false;
        bool nonzero=false;
        for(const auto c:*textValue) {if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;nonzero|=c!='0';}
        return nonzero;
    };
    std::set<std::string_view> ids;
    for(const auto& row:*instances) {
        const auto* instance=row.AsObject();
        if(!instance || !json::Only(*instance,{"id","asset","overrides"}) || !identity(json::Find(*instance,"id")))return fail("Invalid content instance identity.");
        if(!ids.insert(*json::Find(*instance,"id")->AsString()).second)return fail("Duplicate content instance identity.");
        const auto* reference=json::Find(*instance,"asset");const auto* asset=reference?reference->AsObject():nullptr;
        std::string subresource;
        if(!asset || !json::Only(*asset,{"asset","subresource"}) || !identity(json::Find(*asset,"asset")) ||
            !json::OptionalString(*asset,"subresource",subresource) || subresource.size()>511 || subresource.find('\0')!=subresource.npos)
            return fail("Invalid content asset reference.");
        const auto* overrides=json::Find(*instance,"overrides");
        if(!overrides || !overrides->AsArray() || overrides->AsArray()->size()>16384)return fail("Invalid instance override extent.");
    }
    return Result<WorldDocument>::Success({*object});
}
inline Result<WorldDocument> ReadWorldDocument(const std::filesystem::path& path) {
    auto input=ReadJsonInput(path);
    if(!input)return Result<WorldDocument>::Failure(input.GetError());
    return ParseWorldDocument(input.Value());
}
} // namespace tye::project

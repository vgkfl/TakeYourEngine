#include <ProjectManager/include/Support/tye/project/WorldDocument.hpp>
#include <stdexcept>

namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
}
int main() {
    using namespace tye;
    using namespace tye::project;
    const std::string source=R"({"schemaVersion":2,"name":"Systems only","validation":"debug","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
    auto world=ParseWorldDocument(source);
    Check(bool(world),"World with no ECS or Scene was rejected");
    auto definition=world.Value().Object;
    definition.at("install")=json::Json(json::Json::Array{json::Json(std::string("tye.ecs")),json::Json(std::string("tye.ecs"))});
    std::string text;json::AppendJson(text,json::Json(definition));
    Check(!ParseWorldDocument(text),"duplicate World installation accepted");
    Check(!ParseWorldDocument(R"({"schemaVersion":1,"controls":[]})"),"legacy World silently accepted");
    definition=world.Value().Object;
    json::Json::Object instance{{"id",json::Json(std::string("00000000000000010000000000000001"))},
        {"asset",json::Json(json::Json::Object{{"asset",json::Json(std::string("00000000000000020000000000000002"))},{"subresource",json::Json(std::string())}})},
        {"overrides",json::Json(json::Json::Array{})}};
    definition.at("instances")=json::Json(json::Json::Array{json::Json(instance)});
    text.clear();json::AppendJson(text,json::Json(definition));
    Check(bool(ParseWorldDocument(text)),"World content instance rejected");
    definition.at("instances")=json::Json(json::Json::Array{json::Json(instance),json::Json(instance)});
    text.clear();json::AppendJson(text,json::Json(definition));
    Check(!ParseWorldDocument(text),"duplicate content instance ID accepted");
    definition=world.Value().Object;
    definition.emplace("controls",json::Json(json::Json::Array{}));
    text.clear();json::AppendJson(text,json::Json(definition));
    Check(!ParseWorldDocument(text),"unknown legacy state was discarded");
}

// Use the existing real-provider fixture, including its lifetime/cleanup path.
#define main ProjectIdentityFixtureEntryPoint
#include "ProjectManagerIdentityTests.cpp"
#undef main

int main() {
    IdentityFixture f;
    Json parsed(nullptr); std::string error;
    RequireIdentity(Parser(f.Profile).Parse(parsed,error),"parse fixture profile");
    auto& profile=*parsed.AsObject();
    profile.at("schemaVersion")=Json(Json::Number{5,"5"});
    profile.emplace("enabledPlugins",Json(Json::Array{}));
    profile.at("worlds")=Json(Json::Array{Json(Json::Object{
        {"key",Json(std::string("main"))},{"content",Json(std::string("Worlds/main.world"))},
        {"startActive",Json(false)}})});
    f.Profile.clear();AppendJson(f.Profile,parsed);
    f.Write("launch_profiles/default.json",f.Profile);
    const std::string world=R"({"schemaVersion":2,"name":"From World file","validation":"debug","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
    f.Write("Worlds/main.world",world);
    struct Capture {std::string Name;unsigned Worlds=0;};Capture captured;
    f.Sink.Context=&captured;
    f.Sink.AddWorld=[](void* p,project_abi::StringView,project_abi::StringView name,project_abi::ProjectValidationMode,tye::abi::ModuleError*) noexcept {
        auto& c=*static_cast<Capture*>(p);c.Name.assign(name.Data,name.Size);++c.Worlds;return std::uint32_t{1};
    };
    auto session=f.Open();
    RequireIdentity(captured.Worlds==1 && captured.Name=="From World file","assembly did not use the World author source");
    project_abi::ProjectWorldFile opened;
    RequireIdentity(ResolveWorldFile(&f.Owner,session,View("Worlds/main.world"),&opened,&f.Error)==1 &&
        std::string_view(opened.Name)=="From World file","World open used a duplicated Profile name");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"close World route session");
    auto* route=profile.at("worlds").AsArray()->front().AsObject();
    route->emplace("install",Json(Json::Array{}));
    f.Profile.clear();AppendJson(f.Profile,parsed);f.Write("launch_profiles/default.json",f.Profile);
    project_abi::ProjectSessionHandle rejected;
    RequireIdentity(OpenProject(&f.Owner,&f.Request,&rejected,&f.Sink,&f.Error)==0 && !rejected.IsValid() &&
        std::string_view(f.Error.Code)=="project.world_route_invalid","duplicated World execution authority accepted");
    route->erase("install");f.Profile.clear();AppendJson(f.Profile,parsed);f.Write("launch_profiles/default.json",f.Profile);
    f.Write("Worlds/main.world",R"({"schemaVersion":1,"controls":[]})");
    RequireIdentity(OpenProject(&f.Owner,&f.Request,&rejected,&f.Sink,&f.Error)==0 && !rejected.IsValid(),"legacy World was guessed or migrated");
    f.Write("Worlds/main.world",world);
    session=f.Open();RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"retry after correcting World failed");
}

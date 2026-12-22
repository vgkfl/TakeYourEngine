#include "../Source/HubModule.cpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <set>
#include <chrono>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;
extern "C" const tye::package::abi::PackageManagerApi* TYE_TestHubPackages();

namespace {

void Require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(EXIT_FAILURE);
}

struct Fixture final {
    Fixture() {
        char name[] = "/tmp/tye-hub-state-XXXXXX";
        const char* created = ::mkdtemp(name);
        Require(created != nullptr, "could not create Hub test directory");
        Root = created;
        std::filesystem::create_directories(Root / "hub" / layout::Modules);
        const auto starter = EngineRoot(fs::path(__FILE__).parent_path().parent_path()) /
            "templates/EmptyProject";
        fs::create_directories(Root / "engine/templates");
        fs::copy(starter, Root / "engine/templates/EmptyProject", fs::copy_options::recursive);
        for (const char* name : tye::hub::DefaultPackages) {
            fs::create_directories(Root/"hub/.tye/Build/PackageBundles");
            fs::copy(fs::path(TYE_TEST_PACKAGE_BUNDLES)/name,
                Root/"hub/.tye/Build/PackageBundles"/name,fs::copy_options::recursive);
        }
        std::filesystem::create_directories(Root / "hub" / ".tye" /
                                            "ModuleShadow");
        std::ofstream(Root / "hub" / ".tye/project.json") <<
            R"({"id":"tye.hub.project","name":"TYE Hub","defaultLaunchProfile":"profile.json"})";
        std::filesystem::create_directories(Root / "fixture01");
        std::filesystem::create_directories(Root / "fixture01" / "Modules");
        std::filesystem::create_directories(Root / "hub" / ".build/bin");
        std::filesystem::create_directories(Root / "fixture01" / ".tye/Settings");
        std::ofstream(Root / "fixture01" / ".tye/project.json") <<
            R"({"id":"project.test","name":"fixture01","defaultLaunchProfile":"profile.json"})";
        std::ofstream(Root / "fixture01/.tye/runtime.json") <<
            R"({"schemaVersion":5,"projectManager":{"manifest":"Modules/tye_default_project_manager.dylib.manifest.json","launchProfile":"profile.json","restartOnChange":false}})";
        std::ofstream(Root / "fixture01" / "profile.json") <<
            R"({"schemaVersion":3,"id":"project.test.editor","worlds":[{"key":"main","name":"Source World","startActive":true}],"modules":[]})";
        std::filesystem::create_directories(Root / "fixture01" / "Source");
        std::filesystem::create_directories(Root / "fixture01" / "Assets");
        std::filesystem::create_directories(Root / "fixture01" / "Assets" / "build");
        std::filesystem::create_directories(Root / "fixture01" / "Assets" / "history");
        std::filesystem::create_directories(Root / "fixture01" / ".tye");
        std::filesystem::create_directories(Root / "fixture01" / ".build");
        std::ofstream(Root / "fixture01" / "Source" / "Gameplay.cpp") << "source";
        std::ofstream(Root / "fixture01" / "Source" / ".Scripts.create.lock") << "local lock inode";
        std::ofstream(Root / "fixture01" / "Assets" / "mesh.bin") << "asset";
        std::ofstream(Root / "fixture01" / "Assets" / "build" /
                      "mesh.bin") << "nested asset";
        std::ofstream(Root / "fixture01" / "Assets" / "history" /
                      "pose.bin") << "nested asset";
        fs::create_directories(Root / "fixture01/.tye/Cache");
        fs::create_directories(Root / "fixture01/.tye/Schemas");
        fs::create_directories(Root / "fixture01/.project-build");
        fs::create_directories(Root / "fixture01/Source/Engine/Data");
        std::ofstream(Root / "fixture01/.tye/Cache/cache.bin") << "cache";
        std::ofstream(Root / "fixture01/.tye/Schemas/Components.json") << "stable-schema";
        std::ofstream(Root / "fixture01/.project-build/object.o") << "build";
        std::ofstream(Root / "fixture01/Source/Engine/Data/old.hpp") << "generated";
        std::ofstream(Root / "fixture01" / ".build" / "object.o") << "build";
        for (const char* name : {"tye_default_project_manager.dylib",
                                 "tye_window_sdl3.dylib",
                                 "tye_editor.dylib", "tye_project_workspace.dylib", "tye_project_workspace_editor.dylib",
                                 "tye_project_default_world.dylib", "tye_ecs.dylib", "tye_transform.dylib", "tye_render.dylib", "tye_ui.dylib"}) {
            std::ofstream(Root / "hub" / layout::Modules / name) << "binary";
            std::ofstream(Root / "hub" / layout::Modules /
                          (std::string(name) + ".manifest.json")) << "{}";
        }
        const auto source = Root / "engine" / "modules/ordinary";
        for (const auto& module : {"Base", "Child", "Unavailable",
                                   "ProjectManager"})
            std::filesystem::create_directories(source / module);
        std::ofstream(source / "Base" / "module.json") <<
            R"({"id":"test.base","name":"Base","binary":"test_base.dylib","dependencies":[]})";
        std::ofstream(source / "Child" / "module.json") <<
            R"({"id":"test.child","name":"Child","binary":"test_child.dylib","dependencies":[{"id":"test.base"}]})";
        std::ofstream(source / "Unavailable" / "module.json") <<
            R"({"id":"test.unavailable","name":"Unavailable","binary":"test_missing.dylib","dependencies":[]})";
        std::ofstream(source / "ProjectManager" / "module.json") <<
            R"({"id":"tye.project.default","name":"ProjectManager","binary":"tye_default_project_manager.dylib","dependencies":[]})";
        for (const char* name : {"test_base.dylib", "test_child.dylib"}) {
            std::ofstream(Root / "hub" / ".build/bin" / name) << "binary";
        }
        std::ofstream(Root / "hub" / ".build/bin" /
                      "test_base.dylib.manifest.json") <<
            R"({"id":"test.base","name":"Base","binary":"test_base.dylib","dependencies":[]})";
        std::ofstream(Root / "hub" / ".build/bin" /
                      "test_child.dylib.manifest.json") <<
            R"({"id":"test.child","name":"Child","binary":"test_child.dylib","dependencies":[{"id":"test.base"}]})";
        std::ofstream(Root / "fixture01" / "Modules" /
            "tye_default_project_manager.dylib.manifest.json") <<
            R"({"binary":"tye_default_project_manager.dylib"})";
        std::ofstream(Root / "fixture01" / "Modules" /
            "tye_default_project_manager.dylib") << "binary";
    }

    ~Fixture() {
        std::error_code error;
        std::filesystem::remove_all(Root, error);
    }

    std::filesystem::path Root;
};

struct HubUi final {
    std::shared_ptr<HubState> State;
    HubCommand Command;
    editor::EditorWindowRegistry Windows;
    struct Widget {std::uint64_t Window, Id; editor::WidgetKind Kind; std::string Content, Value;};
    std::vector<Widget> Widgets;
    editor::EditorAuthorControlApi Api{};
    explicit HubUi(const fs::path& root):State(std::make_shared<HubState>(root,TYE_TestHubPackages())),Command(State) {
        Require(Windows.Register<HubCommand::ProjectsWindow>(Command)==editor::Ok &&
            Windows.Register<HubCommand::DetailsWindow>(Command)==editor::Ok,"register Hub UI fixture");
        Api.SubmitFrame=[](void* raw,const editor::FrameInput* frame)noexcept {
            auto& self=*static_cast<HubUi*>(raw);
            self.Widgets.clear();
            for(unsigned i=0;i<frame->WidgetCount;++i){const auto& w=frame->Widgets[i];
                self.Widgets.push_back({w.WindowId,w.Id,w.Kind,{w.Content.Bytes,w.Content.Size},
                    {w.Value.Bytes?w.Value.Bytes:"",w.Value.Size}});}
            return std::uint32_t(editor::Ok);
        };
    }
    void Publish() {Require(Windows.Publish(Api,this,[]{return editor::Ok;})==editor::Ok,"Hub frame was rejected");}
    void Click(std::uint64_t window,std::string_view key) {
        const auto id=editor::EditorUi::Id(key);
        Require(std::any_of(Widgets.begin(),Widgets.end(),[&](const auto& w){return w.Window==window && w.Id==id;}),
            "Hub test click was not declared");
        editor::ButtonEvent event{};event.WindowId=window;event.WidgetId=id;
        event.Kind=editor::ButtonEvent::Action::Activate;Windows.Dispatch(std::span(&event,1));
    }
    std::string Value(std::string_view key) const {
        for(const auto& w:Widgets)if(w.Id==editor::EditorUi::Id(key))return w.Value;
        return {};
    }
};

void TestProjectTargets() {
    Fixture fixture;
    const auto original=fixture.Root/"fixture01",copy=fixture.Root/"ProjectCopy";
    fs::copy(original,copy,fs::copy_options::recursive);
    std::ofstream(copy/".tye/project.json")<<R"({"id":"project.test","name":"ProjectCopy","defaultLaunchProfile":"profile.json"})";
    std::ofstream(copy/"Source/Which.cpp")<<"copy-only";
    HubUi ui(fixture.Root/"hub");ui.Publish();
    constexpr auto projects=HubCommand::ProjectsWindow::TyeEditorWindow.Id;
    constexpr auto details=HubCommand::DetailsWindow::TyeEditorWindow.Id;
    const auto canonicalCopy=fs::canonical(copy).string();
    const auto canonicalOriginal=fs::canonical(original).string();
    ui.Click(projects,"project/"+canonicalCopy);ui.Publish();
    Require(ui.State->Read().Projects[ui.State->Read().Selected].Root==canonicalCopy,"duplicate ID selected another root");
    launch::ProjectLaunchIntent intent{};
    Require(!ui.State->Take(&intent), "single click launched a project");
    ui.State->SetSearch("fixture01");ui.Publish();
    ui.Click(projects,"project/"+canonicalOriginal);
    ui.Click(projects,"project/"+canonicalOriginal);
    Require(ui.State->Take(&intent),"filtered project did not open");
    Require(std::string_view(intent.RuntimeConfiguration,intent.PathSize)==canonicalOriginal+"/.tye/runtime.json",
        "filtered duplicate ID opened another root");
    launch::ProjectLaunchOutcome outcome{};outcome.RequestId=intent.RequestId;
    Require(ui.State->Publish(&outcome),"finish duplicate fixture launch");
    ui.Click(details,"details.template");ui.Publish();
    hub::ProjectMetadata metadata;
    Require(hub::ReadProjectMetadata(original/layout::Manifest,metadata)&&metadata.IsTemplate &&
        hub::ReadProjectMetadata(copy/layout::Manifest,metadata)&&!metadata.IsTemplate,"template toggle affected another duplicate ID");
    ui.State->SetSearch("");ui.Publish();ui.Click(projects,"project/"+canonicalCopy);ui.Publish();
    ui.Click(details,"details.template");ui.Publish();
    ui.State->BeginCreate();ui.Publish();ui.Click(projects,"template/"+canonicalCopy);
    std::ofstream(original/".tye/project.json")<<R"({"id":"project.test","name":"AAA renamed","defaultLaunchProfile":"profile.json"})";
    ui.State->Refresh();ui.Publish();
    const auto selected=ui.State->Read();
    Require(selected.TemplateChosen && selected.Projects[selected.SelectedTemplate].Root==canonicalCopy,
        "refresh retargeted a selected template row");
    ui.State->SetDraftName("Duplicate Clone");Require(ui.State->Create(),"duplicate ID template clone failed");
    Require(fs::is_regular_file(fixture.Root/"Duplicate Clone/Source/Which.cpp"),"clone used another template with the same ID");
    ui.State->BeginCreate();ui.Publish();ui.Click(projects,"template/"+canonicalCopy);ui.Publish();
    std::ofstream(copy/".tye/project.json")<<R"({"id":"replacement.id","name":"Replacement","defaultLaunchProfile":"profile.json"})";
    ui.Click(details,"create.unmark");
    Require(hub::ReadProjectMetadata(copy/layout::Manifest,metadata)&&metadata.IsTemplate,
        "stale template callback changed a replacement project");
    ui.State->Refresh();ui.Publish();ui.Click(projects,"template/"+canonicalCopy);ui.Publish();
    ui.Click(details,"create.unmark");ui.State->CancelCreate();ui.Publish();
    ui.Click(projects,"project/"+canonicalCopy);ui.Click(projects,"project/"+canonicalCopy);
    fs::remove(copy/".tye/project.json");
    Require(!ui.State->Take(&intent)&&!ui.State->Read().Busy,"removed target was launched");
    // Removal while an intent is pending must clear Busy before another attempt.
    const auto clone = fs::canonical(fixture.Root/"Duplicate Clone").string();
    ui.State->SetSearch("Duplicate Clone");ui.Publish();
    ui.Click(projects,"project/"+clone);ui.Click(projects,"project/"+clone);
    Require(ui.State->Read().Busy, "expected a queued launch for the clone");
    fs::rename(clone,fixture.Root/"MovedProject");
    Require(!ui.State->Take(&intent)&&!ui.State->Read().Busy,"pending target removal left Busy or launched stale data");
}

void TestCreatedPathAlias() {
    Fixture fixture;
    const auto alias = fixture.Root / "workspace-alias";
    fs::create_directory_symlink(fixture.Root, alias);
    HubUi ui(fixture.Root / "hub");
    ui.State->SetSearch("fixture01");
    ui.State->BeginCreate(); ui.State->UseCustomModules(true);
    ui.State->SetDraftName("Zed Created");
    ui.State->SetDraftPath((alias / "Zed Created").string());
    if(!ui.State->Create())throw std::runtime_error("creation through a valid workspace alias failed: "+ui.State->Read().Status);
    const auto snapshot = ui.State->Read();
    const auto expected = fs::canonical(fixture.Root / "Zed Created").string();
    Require(snapshot.Search.empty() && snapshot.Projects.at(snapshot.Selected).Root == expected,
        "created project retained the old selection or search filter");
    ui.State->ClickProject(snapshot.Projects.at(snapshot.Selected).Target());
    ui.State->ClickProject(snapshot.Projects.at(snapshot.Selected).Target());
    launch::ProjectLaunchIntent intent{};
    Require(ui.State->Take(&intent) && std::string_view(intent.RuntimeConfiguration,intent.PathSize) ==
        expected + "/.tye/runtime.json", "opening after alias creation targeted another project");
}

void TestProjectPagination() {
    Fixture fixture;
    for (unsigned i=0;i<600;++i) {
        const auto root = fixture.Root / ("Large" + std::to_string(i));
        fs::create_directories(root / ".tye/Settings");
        std::ofstream(root / ".tye/project.json") << "{\"id\":\"large." << i <<
            "\",\"name\":\"Large" << i << "\",\"defaultLaunchProfile\":\"profile.json\"}";
        std::ofstream(root / ".tye/runtime.json") << "{}";
        if (i % 2 == 0)
            std::ofstream(root / ".tye/Settings/Hub.json") << R"({"isTemplate":true})";
    }
    HubUi ui(fixture.Root / "hub");
    Require(ui.State->Read().Projects.size()==601,"discovery silently truncated valid projects");
    constexpr auto projects = HubCommand::ProjectsWindow::TyeEditorWindow.Id;
    for (bool templates : {false,true}) {
        if (templates) ui.State->BeginCreate();
        std::set<std::string> seen;
        const auto total = templates ? 300u : 301u;
        for (std::size_t page=0;page*HubState::PageSize<total;++page) {
            ui.Publish();
            Require(ui.Widgets.size()<128,"one Hub page exceeded its bounded display size");
            for (const auto& widget : ui.Widgets)
                if (widget.Window==projects && widget.Kind==editor::Preview) seen.insert(widget.Content);
            if ((page+1)*HubState::PageSize<total)
                ui.Click(projects,templates?"templates.next":"projects.next");
        }
        Require(seen.size()==total,"pagination hid or duplicated a project/template");
        ui.Click(projects,templates?"templates.previous":"projects.previous");
        const auto snapshot=ui.State->Read();
        Require((templates?snapshot.TemplatePage:snapshot.ProjectPage)==3,"previous page did not navigate");
    }
    ui.State->CancelCreate(); ui.State->SetSearch("large.599"); ui.State->Refresh(); ui.Publish();
    const auto selected=ui.State->Read();
    Require(selected.ProjectPage==0 && selected.Projects.at(selected.Selected).Id=="large.599" &&
        std::any_of(ui.Widgets.begin(),ui.Widgets.end(),[](const auto& widget) {
            return widget.Kind==editor::Preview && widget.Content=="Large599";
        }),"search could not display a project beyond the old discovery limit");
    ui.State->SetSearch("large.598"); ui.Publish();
    Require(ui.State->Read().Selected==601, "current-project search included a template");
}

void TestMetadataSizeLimit() {
    Fixture fixture;
    const auto path=fixture.Root/"fixture01/.tye/project.json";
    std::string json=R"({"id":"bounded.project","name":"Bounded","defaultLaunchProfile":"profile.json"})";
    json.resize(1024*1024,' ');
    {std::ofstream file(path,std::ios::binary);file.write(json.data(),json.size());}
    hub::ProjectMetadata metadata;
    Require(hub::ReadProjectMetadata(path,metadata) && metadata.Id=="bounded.project",
        "metadata exactly at the size limit was rejected");
    fs::resize_file(path,1024*1024+1);
    Require(!hub::ReadProjectMetadata(path,metadata),"oversized metadata was accepted");
    fs::resize_file(path,1024*1024);
    Require(hub::ReadProjectMetadata(path,metadata),"valid metadata did not recover after oversize rejection");
}

void TestLongPaths() {
    Fixture fixture;
    auto parent=fs::canonical(fixture.Root);
    const auto makeProject=[&](const fs::path& root,std::string_view name="Long Project") {
        fs::create_directories(root/".tye");
        std::ofstream(root/layout::Manifest)<<"{\"id\":\"long.project\",\"name\":\""<<name<<"\",\"defaultLaunchProfile\":\"profile.json\"}";
        std::ofstream(root/layout::Runtime)<<"{}";
    };
    for(unsigned n=0;n<3;++n){
        // Exact byte boundaries, then a Chinese path well beyond the widget limit.
        const auto wanted=n==0?std::size_t(256):n==1?std::size_t(257):std::size_t(300);
        const auto workspace=parent/("long"+std::to_string(n));
        const auto prefix=workspace/std::string(100,'p');
        const std::string suffix=n==2?"中文":std::string{};
        const auto project=prefix/(std::string(wanted-prefix.string().size()-1-suffix.size(),'q')+suffix);
        fs::create_directories(prefix/"hub");makeProject(project,n==2?std::string(253,'n')+"中文":"Long Project");
        if(n==2){std::ofstream(project/".tye/last-preview.png")<<"preview";}
        HubUi ui(prefix/"hub");ui.Publish();
        Require(ui.Value("details.location").size()<=editor::MaxTextBytes,"long location was not bounded");
        if(n==2)Require(ui.Value("details.preview").empty() && ui.Value("details.last_preview")=="图片路径超过显示上限",
            "overlong image path was truncated into a bogus preview address");
        const auto target=ui.State->Read().Projects[0].Target();
        ui.State->ClickProject(target);
        ui.State->ClickProject(target);
        ui.Publish();
        launch::ProjectLaunchIntent intent{};Require(ui.State->Take(&intent)&&
            std::string_view(intent.RuntimeConfiguration,intent.PathSize)==(project/layout::Runtime).string(),
            "long project launch lost the complete path");
    }
    const std::string unicode=std::string(252,'a')+"中文路径";
    Require(DisplayText(unicode)==std::string(252,'a')+"...","UTF-8 display text split a code point");
    // macOS cannot create an absolute path beyond PATH_MAX. Exercise the
    // launch protocol boundary directly, and its retry state on real files.
    Require(FitsLaunchPath(std::string(launch::MaxProjectLaunchPathBytes-1,'a')) &&
        !FitsLaunchPath(std::string(launch::MaxProjectLaunchPathBytes,'a')) && !FitsLaunchPath(""),
        "launch path byte boundary changed");
    HubUi ui(fixture.Root/"hub");ui.Publish();
    const auto target=ui.State->Read().Projects[0].Target();
    fs::remove(fixture.Root/"fixture01/.tye/runtime.json");
    ui.State->ClickProject(target);
    ui.State->ClickProject(target);
    ui.Publish();
    launch::ProjectLaunchIntent intent{};
    Require(!ui.State->Take(&intent)&&!ui.State->Read().Busy,"rejected launch remained Busy");
    std::ofstream(fixture.Root/"fixture01/.tye/runtime.json")<<"{}";
    ui.State->ClickProject(target);
    ui.State->ClickProject(target);
    Require(ui.State->Take(&intent),"valid retry did not work after launch rejection");
}

void TestCyclicModules() {
    for (const bool bothSelected : {false, true}) {
        Fixture fixture;
        const auto base=fixture.Root/"hub/.build/bin/test_base.dylib.manifest.json";
        std::ofstream(base)<<R"({"id":"test.base","name":"Base","binary":"test_base.dylib","dependencies":[{"id":"test.child"}]})";
        HubState state(fixture.Root/"hub",TYE_TestHubPackages());state.BeginCreate();state.UseCustomModules(true);
        auto snapshot=state.Read();
        for (std::size_t i=0;i<snapshot.Modules.size();++i)
            if (snapshot.Modules[i].Metadata.Id=="test.child" ||
                (bothSelected && snapshot.Modules[i].Metadata.Id=="test.base")) state.ToggleModule(i);
        state.SetDraftName("Cycle Project");
        Require(!state.Create() && !fs::exists(fixture.Root/"Cycle Project") &&
            state.Read().Status.find("cyclic")!=std::string::npos,
            "cyclic custom module set published a broken project");
        for (const auto& entry : fs::directory_iterator(fixture.Root))
            Require(!entry.path().filename().string().starts_with(".tye-creating-"),
                "dependency validation created a temporary project");
        // Repair to a diamond: both parents share Base. This must not be
        // mistaken for a cycle and must recompute automatic membership.
        std::ofstream(base)<<R"({"id":"test.base","name":"Base","binary":"test_base.dylib","dependencies":[]})";
        fs::create_directories(fixture.Root/"engine/modules/ordinary/Other");
        std::ofstream(fixture.Root/"engine/modules/ordinary/Other/module.json")<<
            R"({"id":"test.other","name":"Other","binary":"test_other.dylib","dependencies":[{"id":"test.base"}]})";
        std::ofstream(fixture.Root/"hub/.build/bin/test_other.dylib")<<"other";
        std::ofstream(fixture.Root/"hub/.build/bin/test_other.dylib.manifest.json")<<
            R"({"id":"test.other","name":"Other","binary":"test_other.dylib","dependencies":[{"id":"test.base"}]})";
        state.Refresh();snapshot=state.Read();
        for (std::size_t i=0;i<snapshot.Modules.size();++i)
            if (snapshot.Modules[i].Metadata.Id=="test.other") state.ToggleModule(i);
        Require(state.Create() && fs::is_regular_file(fixture.Root/"Cycle Project"/layout::Modules/"test_base.dylib") &&
            fs::is_regular_file(fixture.Root/"Cycle Project"/layout::Modules/"test_other.dylib"),
            "shared dependency or a corrected cycle could not create a project");
        state.BeginCreate();state.UseCustomModules(true);snapshot=state.Read();
        Require(std::none_of(snapshot.Modules.begin(),snapshot.Modules.end(),[](const auto& option){
            return option.Selected || option.Automatic;
        }),"prior automatic dependencies leaked into another creation");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--import-project") {
        HubState state(fs::path(argv[2]), TYE_TestHubPackages());
        state.SetImportPath(argv[3]);
        Require(state.ImportExisting(), state.Read().Status.c_str());
        HubState reopened(fs::path(argv[2]), TYE_TestHubPackages());
        const auto snapshot = reopened.Read();
        const auto canonical = fs::canonical(argv[3]).string();
        Require(std::any_of(snapshot.Projects.begin(), snapshot.Projects.end(),
                           [&](const auto& project) { return project.Root == canonical; }),
                "An imported project must remain visible after Hub restarts");
        return 0;
    }
    if(argc==4 && std::string_view(argv[1])=="--create-empty") {
        HubState state(fs::path(argv[2]),TYE_TestHubPackages());
        state.BeginCreate();state.UseCustomModules(true);state.SetDraftName(argv[3]);
        Require(state.Create(),state.Read().Status.c_str());return 0;
    }
    // Test-only entry point used by the cross-project Host regression. It calls
    // the same copy/rewrite operations as HubState::Create, with real packages.
    if (argc == 5 && std::string_view(argv[1]) == "--clone-template") {
        const fs::path source(argv[2]), target(argv[3]);
        Require(fs::create_directory(target), "clone target must be new");
        std::string failure;
        Require(CopyTemplateTree(source, target, failure) &&
            hub::RewriteTemplateProject(source, target, argv[4], target.filename().string(), failure),
            failure.c_str());
        return 0;
    }
    Require(argc == 1, "unknown Hub state test arguments");
    TestProjectTargets();
    TestCreatedPathAlias();
    TestProjectPagination();
    TestMetadataSizeLimit();
    TestLongPaths();
    TestCyclicModules();
    Fixture fixture;
    {
        const auto bundled = fixture.Root / "engine/templates/CustomTemplate";
        fs::copy(fixture.Root / "fixture01", bundled, fs::copy_options::recursive);
        std::ofstream(bundled / ".tye/Settings/Hub.json") << R"({"isTemplate":true})";
        HubState nested(fixture.Root / "hub", TYE_TestHubPackages());
        const auto projects = nested.Read().Projects;
        Require(projects.size() == 2 && std::any_of(projects.begin(), projects.end(),
            [&](const auto& row) { return row.IsTemplate && row.Root == fs::canonical(bundled).string(); }),
            "Hub did not discover the bundled template alongside the sibling project");
        fs::remove_all(bundled);
    }
    const auto shadow = fixture.Root / "hub" / ".tye" /
        "ModuleShadow" / "tye_hub_project.g1.dylib";
    std::ofstream(shadow) << "module";
    Require(HubProjectRootFromImage(shadow) ==
                std::filesystem::canonical(fixture.Root / "hub"),
            "Hub did not resolve its project root from a shadow module");
    HubState state(fixture.Root / "hub",TYE_TestHubPackages());
    auto snapshot = state.Read();
    Require(snapshot.Projects.size() == 1 &&
                snapshot.Projects[0].Name == "fixture01" &&
                snapshot.Projects[0].Available,
            "Hub did not discover its sibling project");
    {
        const auto preview = fixture.Root / "fixture01" / ".tye" / "last-preview.png";
        const std::string content = "project-owned-preview";
        std::ofstream(preview, std::ios::binary) << content;
        const auto modified = std::filesystem::last_write_time(preview);
        state.Refresh();
        Require(state.Read().Projects[0].Preview == std::filesystem::canonical(preview).string(),
                "Hub did not read the project's fixed preview path");
        state.Refresh();
        std::ifstream stream(preview, std::ios::binary);
        const std::string saved{std::istreambuf_iterator<char>(stream), {}};
        Require(saved == content && std::filesystem::last_write_time(preview) == modified,
                "Hub changed a project's preview while refreshing its list");
    }
    Require(snapshot.Modules.size() == 3 && snapshot.Modules[0].Available &&
                snapshot.Modules[1].Available &&
                !snapshot.Modules[2].Available,
            "Hub did not distinguish staged and source-only modules");
    state.SetSearch("FIXTURE01");
    Require(state.Read().Search == "FIXTURE01" && state.Read().Selected == 0,
            "project search did not match the name case-insensitively");
    state.SetSearch("PROJECT.TEST");
    Require(state.Read().Selected == 0,
            "project search did not match the project ID");
    state.SetSearch(fixture.Root.string());
    Require(state.Read().Selected == 0,
            "project search did not match the project path");
    state.SetSearch("not-a-project");
    Require(state.Read().Selected == state.Read().Projects.size(),
            "project search left a hidden project selected");
    state.Refresh();
    Require(state.Read().Selected == state.Read().Projects.size(),
            "refresh selected a project excluded by the search");
    state.SetSearch("");
    Require(state.Read().Selected == 0,
            "clearing project search did not restore a visible selection");
    {
        HubCommand command(std::make_shared<HubState>(fixture.Root / "hub"));
        editor::EditorWindowRegistry windows;
        Require(windows.Register<HubCommand::ProjectsWindow>(command) == editor::Ok &&
                windows.Register<HubCommand::DetailsWindow>(command) == editor::Ok,
                "Hub windows did not register");
        struct FrameCapture {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> Widgets;
            std::uint32_t WindowCount = 0;
        } capture;
        editor::EditorAuthorControlApi author{};
        author.SubmitFrame = [](void* instance,
                                const editor::FrameInput* frame) noexcept {
            auto& output = *static_cast<FrameCapture*>(instance);
            output.WindowCount = frame->WindowCount;
            output.Widgets.clear();
            for (std::uint32_t index = 0; index < frame->WidgetCount; ++index)
                output.Widgets.emplace_back(frame->Widgets[index].WindowId,
                                             frame->Widgets[index].Id);
            return static_cast<std::uint32_t>(editor::Ok);
        };
        const auto publish = [&] {
            Require(windows.Publish(author, &capture, [] { return editor::Ok; }) ==
                        editor::Ok,
                    "Hub author frame did not publish");
        };
        const auto send = [&](std::uint64_t windowId, std::string_view key,
                              editor::ButtonEvent::Action kind,
                              std::string_view value = {}) {
            const auto id = editor::EditorUi::Id(key);
            Require(std::find(capture.Widgets.begin(), capture.Widgets.end(),
                              std::pair{windowId, id}) != capture.Widgets.end(),
                    "Hub action was not declared in the current frame");
            editor::ButtonEvent event{};
            event.WindowId = windowId;
            event.WidgetId = id;
            event.Kind = kind;
            event.TextSize = static_cast<std::uint32_t>(value.size());
            std::memcpy(event.Text, value.data(), value.size());
            windows.Dispatch(std::span(&event, 1));
            publish();
        };
        constexpr auto projects = HubCommand::ProjectsWindow::TyeEditorWindow.Id;
        constexpr auto details = HubCommand::DetailsWindow::TyeEditorWindow.Id;
        publish();
        Require(capture.WindowCount == 2, "Hub navigation still uses a separate dock window");
        send(projects, "projects.search", editor::ButtonEvent::Action::EditText,
             "FIXTURE01");
        Require(command.State->Read().Search == "FIXTURE01",
                "native Projects search field did not update Hub state");
        send(projects, "hub.create", editor::ButtonEvent::Action::Activate);
        Require(command.State->Read().Screen == CreateScreen::Templates,
                "native Projects window did not open template selection");
        send(projects, "templates.custom", editor::ButtonEvent::Action::Activate);
        Require(command.State->Read().Screen == CreateScreen::Custom,
                "native Projects window did not open custom configuration");
        const std::string name = "UI Event Project";
        send(details, "create.name", editor::ButtonEvent::Action::EditText, name);
        const auto target = (fixture.Root / "UI-Event-Project").string();
        send(details, "create.path", editor::ButtonEvent::Action::EditText, target);
        Require(command.State->Read().DraftName == name &&
                    command.State->Read().DraftPath == target,
                "native creation preview did not accept name and path edits");
        send(projects, "custom.back", editor::ButtonEvent::Action::Activate);
        Require(command.State->Read().Screen == CreateScreen::Templates,
                "native custom screen did not return to templates");
        send(projects, "hub.projects", editor::ButtonEvent::Action::Activate);
        Require(command.State->Read().Screen == CreateScreen::Projects,
                "native template screen did not return to projects");
    }

    const auto clickTime = std::chrono::steady_clock::now();
    const auto target = state.Read().Projects[0].Target();
    state.ClickProject(target, clickTime);
    launch::ProjectLaunchIntent singleClick{};
    Require(!state.Take(&singleClick), "single click queued a launch");
    state.ClickProject(target, clickTime + std::chrono::milliseconds(400));
    Require(!state.Take(&singleClick), "two separate clicks queued a launch");
    state.ClickProject(target, clickTime + std::chrono::milliseconds(500));
    launch::ProjectLaunchIntent shortBuffer{};
    shortBuffer.StructSize = 0;
    Require(!state.Take(&shortBuffer), "a short intent buffer was accepted");
    launch::ProjectLaunchIntent intent{};
    Require(state.Take(&intent) && intent.RequestId != 0 &&
                std::string(intent.RuntimeConfiguration, intent.PathSize) ==
                    (std::filesystem::canonical(fixture.Root) /
                     "fixture01/.tye/runtime.json").string(),
            "Hub lost the selected project runtime configuration");
    state.ClickProject(target, clickTime + std::chrono::milliseconds(650));
    state.ClickProject(target, clickTime + std::chrono::milliseconds(750));
    launch::ProjectLaunchIntent duplicate{};
    Require(!state.Take(&duplicate), "Hub accepted a second in-flight request");

    launch::ProjectLaunchOutcome outcome{};
    outcome.RequestId = intent.RequestId + 1;
    Require(!state.Publish(&outcome), "Hub accepted a stale outcome");
    outcome.RequestId = intent.RequestId;
    outcome.Launched = true;
    constexpr std::string_view message = "Project process started";
    outcome.MessageSize = static_cast<std::uint32_t>(message.size());
    std::memcpy(outcome.Message, message.data(), message.size());
    Require(state.Publish(&outcome) && state.Read().Status == message,
            "Hub did not publish the matching launch result");

    std::filesystem::remove(fixture.Root / "fixture01/.tye/runtime.json");
    state.Refresh();
    snapshot = state.Read();
    Require(snapshot.Projects.size() == 1 && !snapshot.Projects[0].Available,
            "Hub kept a missing runtime configuration available");
    state.ClickProject(target);
    state.ClickProject(target);
    Require(!state.Take(&duplicate), "Hub launched an unavailable project");
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("../escape");
    Require(!state.Create(), "Hub accepted a path traversal project name");
    state.SetDraftName("New Project");
    Require(state.Create(), "Hub did not create a blank project");
    snapshot = state.Read();
    Require(snapshot.Projects.size() == 2 &&
                std::filesystem::is_regular_file(
                    fixture.Root / "New Project" / layout::Profile) &&
                std::filesystem::is_regular_file(
                    fixture.Root / "New Project/.tye/runtime.json"),
            "Hub did not publish a complete project and runtime pair");
    Require(fs::is_directory(fixture.Root / "New Project/Source/Assets/Packages") &&
            fs::is_regular_file(fixture.Root / "New Project/Source/Engine/Build/CMakeLists.txt") &&
            !fs::exists(fixture.Root / "New Project/project.json") &&
            !fs::exists(fixture.Root / "New Project-runtime.json"),
            "blank project did not use the standard layout and single project entry");
    const auto* createdRoot = "New Project";
    const auto world = fixture.Root / createdRoot / layout::DefaultWorld;
    Require(fs::is_regular_file(world), "blank project has no default World content");
    Require(world.extension() == ".world" &&
        fs::is_regular_file(fixture.Root / createdRoot / "Source/Assets/Editor/WorldEditor.cpp") &&
        fs::is_regular_file(fixture.Root / createdRoot / "Source/Assets/Editor/WorldWindows.hpp") &&
        fs::is_regular_file(fixture.Root / createdRoot / layout::Modules / "tye_project_workspace_editor.dylib"),
        "blank project lacks its independently compiled project World editor");
    {
        std::ifstream stream(world);
        const std::string content((std::istreambuf_iterator<char>(stream)), {});
        std::ifstream profile(fixture.Root / createdRoot / layout::Profile);
        const std::string configuration((std::istreambuf_iterator<char>(profile)), {});
        std::ifstream catalog(fixture.Root / createdRoot / layout::PackageCatalog);
        const std::string packages((std::istreambuf_iterator<char>(catalog)), {});
        Require(packages.find("tye.package.editor_windows") != std::string::npos &&
            configuration.find("tye.package.editor_windows") != std::string::npos,
            "new project must install and select the default editor window package");
        Require(content.find("\"instances\"") != std::string::npos &&
            content.find("Default World") != std::string::npos &&
            configuration.find("Default.world") != std::string::npos &&
            content.find("tye.project.default_world") != std::string::npos &&
            content.find("tye.project.render.prepare") != std::string::npos &&
            configuration.find("tye.render.command.prepare") == std::string::npos &&
            configuration.find("tye.render.catalog") != std::string::npos &&
            configuration.find("tye.render.assets") != std::string::npos &&
            fs::is_regular_file(fixture.Root / createdRoot / "Source/Assets/Shaders/Standard.shader") &&
            fs::is_regular_file(fixture.Root / createdRoot / "Source/Assets/Materials/DefaultCube.material") &&
            fs::is_regular_file(fixture.Root / createdRoot / "Source/Assets/DefaultWorld/DefaultWorld.cpp") &&
            fs::is_regular_file(fixture.Root / createdRoot / layout::Modules / "tye_render.dylib") &&
            fs::is_regular_file(fixture.Root / createdRoot / layout::Modules / "tye_ui.dylib") &&
            fs::is_regular_file(fixture.Root / createdRoot / layout::Modules / "tye_ecs.dylib"),
            "default World content was not bound to the new project profile");
    }
    hub::ProjectMetadata created;
    Require(hub::ReadProjectMetadata(
                fixture.Root / "New Project" / ".tye/project.json", created) &&
                created.Id == "tye.project.new-project" &&
                created.Name == "New Project",
            "Hub lost the new project identity");
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("New Project");
    Require(!state.Create(), "Hub overwrote an existing project");
    state.SetDraftName("New-Project");
    Require(!state.Create(), "Hub accepted a duplicate generated project ID");
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("Occupied Link");
    const auto occupiedLink = fixture.Root / "Occupied Link";
    std::filesystem::create_symlink("missing-project", occupiedLink);
    Require(!state.Create() && std::filesystem::is_symlink(occupiedLink),
            "Hub replaced an occupied symbolic-link project path");
    std::filesystem::remove(occupiedLink);
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("Occupied Runtime");
    fs::create_directory(fixture.Root / "Occupied Runtime");
    const auto occupiedRuntime = fixture.Root / "Occupied Runtime/.tye";
    std::filesystem::create_symlink("missing-runtime", occupiedRuntime);
    Require(!state.Create() && std::filesystem::is_symlink(occupiedRuntime) &&
                fs::is_directory(fixture.Root / "Occupied Runtime"),
            "Hub replaced an occupied symbolic-link runtime path");
    std::filesystem::remove(occupiedRuntime);
    state.SetDraftName("中文项目");
    Require(state.Create(), "Hub did not create a Unicode-named project");
    Require(hub::ReadProjectMetadata(
                fixture.Root / "中文项目" / ".tye/project.json", created) &&
                created.Id.starts_with("tye.project.u-") &&
                created.Name == "中文项目",
            "Hub did not assign a stable ASCII ID to a Unicode name");
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("With Modules");
    state.ToggleModule(1);
    state.ToggleModule(2);
    snapshot = state.Read();
    Require(snapshot.Modules[0].Automatic && snapshot.Modules[1].Selected &&
                !snapshot.Modules[2].Selected,
            "custom selection did not expose its automatic dependency");
    Require(state.Create(), "Hub did not create a project with modules");
    Require(std::filesystem::is_regular_file(
                fixture.Root / "With Modules" / layout::Modules /
                "test_base.dylib") &&
                std::filesystem::is_regular_file(
                    fixture.Root / "With Modules" / layout::Modules /
                    "test_child.dylib") &&
                !std::filesystem::exists(
                    fixture.Root / "With Modules" / layout::Modules /
                    "test_missing.dylib"),
            "Hub lost a dependency or packaged an unavailable module");
    state.BeginCreate();
    state.UseCustomModules(true);
    state.SetDraftName("Blank After Custom");
    Require(state.Create(), "Hub did not create the blank template");
    Require(!std::filesystem::exists(
                fixture.Root / "Blank After Custom" / layout::Modules /
                "test_child.dylib"),
            "blank template inherited custom module selections");
    {
        const auto workspaceBinary = fixture.Root / "hub" / layout::Modules /
            "tye_project_workspace.dylib";
        fs::rename(workspaceBinary, workspaceBinary.string() + ".held");
        state.BeginCreate();
        state.UseCustomModules(true);
        state.SetDraftName("Incomplete Blank");
        Require(!state.Create() && !fs::exists(fixture.Root / "Incomplete Blank"),
                "blank project with a missing workspace module was published");
        for (const auto& item : fs::directory_iterator(fixture.Root))
            Require(item.path().filename().string().find(".tye-creating-") != 0,
                    "failed blank creation leaked its temporary directory");
        fs::rename(workspaceBinary.string() + ".held", workspaceBinary);
    }
    {
        const auto defaultWorld = fixture.Root / "engine/templates/EmptyProject" / layout::DefaultWorld;
        fs::rename(defaultWorld, defaultWorld.string() + ".held");
        state.BeginCreate();
        state.UseCustomModules(true);
        state.SetDraftName("Missing Default World");
        Require(!state.Create() && !fs::exists(fixture.Root / "Missing Default World"),
            "Hub published a blank project without its default World");
        for (const auto& item : fs::directory_iterator(fixture.Root))
            Require(!item.path().filename().string().starts_with(".tye-creating-"),
                "missing default World rollback leaked a temporary project");
        fs::rename(defaultWorld.string() + ".held", defaultWorld);
    }
    std::ofstream(fixture.Root / "hub" / ".build/bin" /
                  "test_child.dylib.manifest.json") <<
        R"({"id":"wrong.module","name":"Child","binary":"test_child.dylib","dependencies":[]})";
    state.Refresh();
    Require(!state.Read().Modules[1].Available,
            "Hub offered a staged module with a mismatched manifest");
    std::ofstream(fixture.Root / "hub" / ".build/bin" /
                  "test_child.dylib.manifest.json") <<
        R"({"id":"test.child","name":"Child","binary":"test_child.dylib","dependencies":[{"id":"test.base"}]})";
    state.Refresh();
    std::ofstream(fixture.Root / "fixture01/.tye/runtime.json") <<
        R"({"schemaVersion":5,"projectManager":{"manifest":"Modules/tye_default_project_manager.dylib.manifest.json","launchProfile":"profile.json","restartOnChange":false}})";
    state.Refresh();
    const auto sourceIndex = [](const HubState& hubState) {
        const auto current = hubState.Read();
        const auto found = std::find_if(current.Projects.begin(),
            current.Projects.end(), [](const auto& entry) {
                return entry.Id == "project.test";
            });
        Require(found != current.Projects.end(), "source project disappeared");
        return static_cast<std::size_t>(found - current.Projects.begin());
    };
    state.CancelCreate();
    state.SetTemplate(state.Read().Projects[sourceIndex(state)].Target(), true);
    snapshot = state.Read();
    Require(snapshot.Projects[sourceIndex(state)].IsTemplate,
            "Hub did not mark the source project as a template");
    Require(std::filesystem::is_regular_file(
                fixture.Root / "fixture01" / ".tye/Settings" / "Hub.json"),
            "Hub did not persist the template designation in Editor settings");
    {
        std::ifstream sourceProject(fixture.Root / "fixture01" / ".tye/project.json");
        const std::string contents((std::istreambuf_iterator<char>(sourceProject)), {});
        Require(contents.find("isTemplate") == std::string::npos,
                "template setting changed the ProjectManager schema");
    }
    HubState reloaded(fixture.Root / "hub");
    Require(reloaded.Read().Projects[sourceIndex(reloaded)].IsTemplate,
            "template designation did not survive restart");
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Cloned World");
    reloaded.SetDraftPath((fixture.Root / "Cloned-Directory").string());
    std::ofstream(fixture.Root / "fixture01/Assets/scripts.tyescript") << "persistent script archive";
    std::ofstream(fixture.Root / "fixture01/Assets/scripts.tyescript.lock") << "stable lock inode";
    std::ofstream(fixture.Root / "fixture01/Assets/.tye-script-interrupted") << "unpublished temporary";
    const bool cloned = reloaded.Create();
    if (!cloned) std::cerr << reloaded.Read().Status << '\n';
    Require(cloned, "Hub could not clone a marked template");
    Require(std::filesystem::is_regular_file(
                fixture.Root / "Cloned-Directory" / "Source" / "Gameplay.cpp") &&
            std::filesystem::is_regular_file(
                fixture.Root / "Cloned-Directory" / "Assets" / "mesh.bin") &&
            std::filesystem::is_regular_file(
                fixture.Root / "Cloned-Directory" / "Assets" / "build" /
                "mesh.bin") &&
            std::filesystem::is_regular_file(
                fixture.Root / "Cloned-Directory" / "Assets" / "history" /
                "pose.bin") &&
            std::filesystem::is_regular_file(
                fixture.Root / "Cloned-Directory" / ".tye/Schemas/Components.json") &&
            fs::is_directory(fixture.Root / "Cloned-Directory" / layout::Modules) &&
            !fs::exists(fixture.Root / "Cloned-Directory/.tye/Cache/cache.bin") &&
            !fs::exists(fixture.Root / "Cloned-Directory/.project-build") &&
            !fs::exists(fixture.Root / "Cloned-Directory/Source/Engine/Data/old.hpp") &&
            !fs::exists(fixture.Root / "Cloned-Directory/Source/.Scripts.create.lock") &&
            fs::is_regular_file(fixture.Root / "Cloned-Directory/Assets/scripts.tyescript") &&
            !fs::exists(fixture.Root / "Cloned-Directory/Assets/scripts.tyescript.lock") &&
            !fs::exists(fixture.Root / "Cloned-Directory/Assets/.tye-script-interrupted") &&
            fs::is_empty(fixture.Root / "Cloned-Directory" / ".tye/User") &&
            !std::filesystem::exists(
                fixture.Root / "Cloned-Directory" / ".build"),
            "template cloning did not retain inputs and exclude generated files");
    hub::ProjectMetadata clone;
    Require(hub::ReadProjectMetadata(
                fixture.Root / "Cloned-Directory" / ".tye/project.json", clone) &&
            clone.Id == "tye.project.cloned-world" && !clone.IsTemplate &&
            clone.Name == "Cloned World", "template clone kept the source identity");
    Require(hub::ReadProjectMetadata(
                fixture.Root / "fixture01" / ".tye/project.json", created) &&
            created.Id == "project.test" && created.IsTemplate,
            "template creation changed its source");
    {
        const auto nestedSource = fixture.Root / "fixture01/Modules/nested/library.dylib";
        fs::create_directories(nestedSource.parent_path());
        std::ofstream(nestedSource) << "nested-binary";
        const auto managerManifest = fixture.Root / "fixture01/Modules" /
            "tye_default_project_manager.dylib.manifest.json";
        std::ofstream(managerManifest) << R"({"binary":"nested/library.dylib"})";
        reloaded.BeginCreate();
        reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
        reloaded.SetDraftName("Nested Package");
        Require(reloaded.Create() && fs::is_regular_file(
                    fixture.Root / "Nested Package" / layout::Modules /
                    "nested/library.dylib"),
                "template did not preserve a package's relative binary path");
        std::ifstream original(nestedSource);
        std::string content;
        original >> content;
        Require(content == "nested-binary", "template staging changed its source binary");
        std::ofstream(managerManifest) << R"({"binary":"tye_default_project_manager.dylib"})";
    }
    {
        std::ifstream runtime(fixture.Root / "Cloned-Directory/.tye/runtime.json");
        const std::string content((std::istreambuf_iterator<char>(runtime)), {});
        Require(content.find("tye_default_project_manager.dylib.manifest.json") != std::string::npos &&
                content.find("projectRoot") == std::string::npos &&
                content.find("fixture01") == std::string::npos,
                "template runtime still addresses the source project");
    }
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Bad Path");
    reloaded.SetDraftPath((fixture.Root / "nested" / "Bad Path").string());
    Require(!reloaded.Create(), "Hub accepted a project outside its sibling root");
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Broken Clone");
    std::filesystem::create_symlink("Gameplay.cpp",
        fixture.Root / "fixture01" / "Source" / "shortcut.cpp");
    Require(!reloaded.Create() &&
            !std::filesystem::exists(fixture.Root / "Broken Clone") &&
            !std::filesystem::exists(fixture.Root / "Broken Clone/.tye/runtime.json"),
            "failed template copy published a partial project");
    std::filesystem::remove(
        fixture.Root / "fixture01" / "Source" / "shortcut.cpp");
    std::filesystem::remove(fixture.Root / "fixture01" / "Modules" /
        "tye_default_project_manager.dylib.manifest.json");
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Missing Manifest");
    Require(!reloaded.Create() &&
            !std::filesystem::exists(fixture.Root / "Missing Manifest"),
            "template with a missing required manifest was published");
    std::ofstream(fixture.Root / "fixture01" / "Modules" /
        "tye_default_project_manager.dylib.manifest.json") <<
        R"({"binary":"tye_default_project_manager.dylib"})";
    std::filesystem::remove(fixture.Root / "fixture01" / "Modules" /
        "tye_default_project_manager.dylib");
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Missing Binary");
    Require(!reloaded.Create() &&
            !std::filesystem::exists(fixture.Root / "Missing Binary"),
            "template without ProjectManager binary was published");
    std::ofstream(fixture.Root / "fixture01" / "Modules" /
        "tye_default_project_manager.dylib") << "binary";
    reloaded.SetTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target(), false);
    HubState unmarked(fixture.Root / "hub");
    Require(!unmarked.Read().Projects[sourceIndex(unmarked)].IsTemplate,
            "cancelling template designation did not persist");
    std::ofstream(fixture.Root / "fixture01" / ".tye/Settings" / "Hub.json") <<
        "invalid JSON";
    reloaded.CancelCreate();
    reloaded.SetTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target(), true);
    {
        std::ifstream settings(fixture.Root / "fixture01" / ".tye/Settings" /
                               "Hub.json");
        const std::string contents((std::istreambuf_iterator<char>(settings)), {});
        Require(contents == "invalid JSON" &&
                    reloaded.Read().Status.find("Template setting failed") !=
                        std::string::npos,
                "Hub overwrote malformed project settings");
    }
    reloaded.BeginCreate();
    reloaded.SelectTemplate(reloaded.Read().Projects[sourceIndex(reloaded)].Target());
    reloaded.SetDraftName("Unmarked Clone");
    Require(!reloaded.Create(), "Hub cloned a project after template flag removal");
    std::filesystem::remove(fixture.Root / "hub" / ".build/bin" /
        "test_base.dylib");
    reloaded.Refresh();
    reloaded.BeginCreate();
    reloaded.UseCustomModules(true);
    reloaded.SetDraftName("Missing Dependency");
    reloaded.ToggleModule(1);
    Require(!reloaded.Create() &&
            !std::filesystem::exists(fixture.Root / "Missing Dependency"),
            "custom project was created without a required dependency");
    state.Retire();
    Require(!state.Take(&duplicate), "retired Hub accepted a launch request");
    const char* realTemplate = std::getenv("TYE_HUB_TEMPLATE_SOURCE");
    if (realTemplate) {
        const auto source = std::filesystem::canonical(realTemplate);
        const auto target = fixture.Root / "Real Template Copy";
        const auto runtime = fixture.Root / "Real Template Copy/.tye/runtime.json";
        std::filesystem::create_directory(target);
        std::string failure;
        Require(CopyTemplateTree(source, target, failure) &&
                hub::RewriteTemplateProject(source, target, "tye.project.real-template-copy",
                    "Real Template Copy", failure),
                failure.empty() ? "real project template copy failed" : failure.c_str());
        Require(std::filesystem::is_regular_file(target / layout::Profile) &&
                std::filesystem::is_directory(target / "Assets") &&
                std::filesystem::is_directory(target / "Source") &&
                !std::filesystem::exists(target / ".tye/Cache/ModuleShadow") &&
                !std::filesystem::exists(target / ".build"),
                "real template did not retain sources/assets or excluded outputs");
        if (const char* realHost = std::getenv("TYE_HUB_SMOKE_HOST")) {
            std::filesystem::create_directories(target / ".tye/User");
            const auto layout = (target / ".tye/User" / "layout.ini").string();
            const char* previousLayout = std::getenv("TYE_EDITOR_LAYOUT_PATH");
            const bool hadLayout = previousLayout != nullptr;
            const std::string savedLayout = hadLayout ? previousLayout : "";
            Require(setenv("TYE_EDITOR_LAYOUT_PATH", layout.c_str(), 1) == 0,
                    "could not configure the cloned project Editor layout");
            const auto runtimeArgument = runtime.string();
            const char* args[] = {realHost, "--runtime-config",
                                  runtimeArgument.c_str(), "--epochs", "120",
                                  nullptr};
            pid_t child = 0;
            const auto spawned = posix_spawn(&child, realHost, nullptr, nullptr,
                const_cast<char* const*>(args), environ);
            if (hadLayout) setenv("TYE_EDITOR_LAYOUT_PATH", savedLayout.c_str(), 1);
            else unsetenv("TYE_EDITOR_LAYOUT_PATH");
            Require(spawned == 0, "could not start the cloned project Host");
            int status = 0;
            bool exited = false;
            for (int i = 0; i < 300; ++i) {
                if (waitpid(child, &status, WNOHANG) == child) {
                    exited = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!exited) {
                kill(child, SIGTERM);
                waitpid(child, &status, 0);
            }
            Require(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                    "cloned project Host did not finish its bounded run");
        }
    }
    const char* host = std::getenv("TYE_HUB_SMOKE_HOST");
    const char* artifacts = std::getenv("TYE_HUB_SMOKE_MODULES");
    if (host || artifacts) {
        Require(host && artifacts, "smoke Host and module directory must be paired");
        for (const char* binary : {"tye_default_project_manager.dylib",
                                   "tye_window_sdl3.dylib",
                                   "tye_editor.dylib", "tye_project_workspace.dylib", "tye_project_workspace_editor.dylib"}) {
            for (const auto& name : {std::string(binary),
                                     std::string(binary) + ".manifest.json"}) {
                std::filesystem::copy_file(
                    std::filesystem::path(artifacts) / name,
                    fixture.Root / "hub" / layout::Modules / name,
                    std::filesystem::copy_options::overwrite_existing);
            }
        }
        HubState smoke(fixture.Root / "hub");
        smoke.BeginCreate();
        smoke.UseCustomModules(true);
        smoke.SetDraftName("Hub Smoke");
        Require(smoke.Create(), "real blank project creation failed");
        const auto smokeRoot = fixture.Root / "Hub Smoke";
        std::filesystem::create_directories(smokeRoot / ".tye/User");
        const auto layout = (smokeRoot / ".tye/User" / "layout.ini").string();
        const char* previousLayout = std::getenv("TYE_EDITOR_LAYOUT_PATH");
        const bool hadLayout = previousLayout != nullptr;
        const std::string savedLayout = hadLayout ? previousLayout : "";
        Require(setenv("TYE_EDITOR_LAYOUT_PATH", layout.c_str(), 1) == 0,
                "could not configure the smoke project Editor layout");
        const auto runtime = (fixture.Root / "Hub Smoke/.tye/runtime.json").string();
        const char* args[] = {host, "--runtime-config", runtime.c_str(),
                              "--epochs", "120", nullptr};
        pid_t child = 0;
        const auto spawned = posix_spawn(&child, host, nullptr, nullptr,
            const_cast<char* const*>(args), environ);
        if (hadLayout) setenv("TYE_EDITOR_LAYOUT_PATH", savedLayout.c_str(), 1);
        else unsetenv("TYE_EDITOR_LAYOUT_PATH");
        Require(spawned == 0, "could not start the blank project Host");
        int status = 0;
        bool exited = false;
        for (int i = 0; i < 200; ++i) {
            if (waitpid(child, &status, WNOHANG) == child) {
                exited = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!exited) {
            kill(child, SIGTERM);
            waitpid(child, &status, 0);
        }
        Require(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                "blank project Host did not finish its bounded run");
        const auto preview = smokeRoot / ".tye" / "last-preview.png";
        Require(std::filesystem::is_regular_file(preview) &&
                std::filesystem::file_size(preview) > 0,
                "blank project did not save its last Editor preview");
    }
    return EXIT_SUCCESS;
}

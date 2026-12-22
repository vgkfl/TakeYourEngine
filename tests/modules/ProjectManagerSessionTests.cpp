#include "../fixtures/JsonLimitTestInputs.hpp"
#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include <ModuleManager/include/coreOnly/tye/module/ModuleLoadRequest.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectSourcePlanApi.hpp>
#include "../../engine/source/Bootstrapper/default/service/ProjectExecutionSnapshot.hpp"

namespace {
using namespace tye;
namespace project_abi = tye::project::abi;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, const std::string& value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write project test data.");
    output << value;
}

std::string Project(std::string_view name, std::string_view cacheRoot = {}) {
    auto project = "{\"schemaVersion\":1,\"id\":\"test.sessions\",\"name\":\"" +
           std::string(name) +
           "\",\"defaultLaunchProfile\":\"launch_profiles/default.json\"";
    if (!cacheRoot.empty())
        project += ",\"cacheRoot\":\"" + std::string(cacheRoot) + "\"";
    return project + "}";
}

std::string Profile(std::string_view pendingMiB = "8",
                    std::string_view sourceMiB = "4") {
    return "{\"schemaVersion\":3,\"id\":\"default\",\"resources\":{"
           "\"assetRoot\":\"Assets\",\"updates\":{\"watch\":false,"
           "\"pollMilliseconds\":1,\"maxPendingMiB\":" +
           std::string(pendingMiB) + ",\"maxPendingMiBPerSource\":" +
           std::string(sourceMiB) +
           ",\"maxConcurrentPrepares\":1,\"dirtyPolicy\":\"reject\"},"
           "\"dataCatalogs\":[],\"importers\":[],\"representations\":[]},"
           "\"modules\":[],\"staticInstall\":[],\"worlds\":[]}";
}

struct SinkCapture final {
    std::vector<std::string> InputDependencies;
    std::size_t Plans = 0;
    std::string Name;
    std::map<std::string, bool> Worlds;
    std::map<std::string, std::vector<std::string>> WorldModules;
    std::map<std::string, std::vector<std::string>> WorldOptionalCommands;
    std::vector<std::string> StaticModules;
    std::vector<std::uint32_t> ModuleWatch;
};

struct SelectionCapture final {
    std::vector<project_abi::ProjectProfileSelectionKind> Kinds;
    std::vector<std::string> Worlds;
    std::vector<std::string> Values;
};

std::uint32_t CaptureSelection(
    void* context, const project_abi::ProjectProfileSelectionView* selection,
    abi::ModuleError*) noexcept {
    try {
        auto& capture = *static_cast<SelectionCapture*>(context);
        if (selection == nullptr ||
            selection->StructSize < sizeof(*selection)) return 0;
        capture.Kinds.push_back(selection->Kind);
        capture.Worlds.emplace_back(selection->WorldKey.Data == nullptr
            ? "" : std::string(selection->WorldKey.Data, selection->WorldKey.Size));
        capture.Values.emplace_back(selection->Value.Data, selection->Value.Size);
        return 1;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SetIdentity(
    void* context,
    project_abi::StringView,
    project_abi::StringView name,
    abi::ModuleError*) noexcept {
    auto& capture = *static_cast<SinkCapture*>(context);
    ++capture.Plans;
    capture.Name.assign(name.Data, name.Size);
    return 1;
}

std::uint32_t AcceptOne(
    void*, project_abi::StringView, abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t CaptureInput(
    void* context, project_abi::StringView path, abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->InputDependencies.emplace_back(path.Data, path.Size);
    return 1;
}

std::uint32_t AcceptTwo(
    void*, project_abi::StringView, project_abi::StringView,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t AcceptUpdate(
    void*, const project_abi::ProjectResourceUpdateView*,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t AcceptRepresentation(
    void*, const project_abi::ProjectResourceRepresentationView*,
    abi::ModuleError*) noexcept { return 1; }

std::uint32_t AcceptCatalog(
    void*, project_abi::StringView, project_abi::StringView,
    project_abi::StringView, abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t AcceptImporter(
    void*, project_abi::StringView, project_abi::StringView,
    project_abi::StringView, project_abi::StringView,
    const project_abi::StringView*, std::uint32_t,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t AcceptModule(
    void* context, project_abi::StringView, std::uint32_t watch,
    abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->ModuleWatch.push_back(watch);
    return 1;
}

std::uint32_t CaptureStaticInstall(
    void* context, project_abi::StringView module,
    abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->StaticModules.emplace_back(
        module.Data, module.Size);
    return 1;
}

std::uint32_t AcceptWorld(
    void* context, project_abi::StringView key, project_abi::StringView,
    project_abi::ProjectValidationMode, abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->Worlds[std::string(key.Data, key.Size)] = false;
    return 1;
}

std::uint32_t SetWorldStartActive(
    void* context, project_abi::StringView key, std::uint8_t active,
    abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->Worlds[std::string(key.Data, key.Size)] = active != 0;
    return 1;
}

std::uint32_t CaptureWorldInstall(
    void* context, project_abi::StringView key,
    project_abi::StringView module, abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->WorldModules[
        std::string(key.Data, key.Size)].emplace_back(module.Data, module.Size);
    return 1;
}

std::uint32_t CaptureWorldOptionalCommand(
    void* context, project_abi::StringView key,
    project_abi::StringView command, abi::ModuleError*) noexcept {
    static_cast<SinkCapture*>(context)->WorldOptionalCommands[
        std::string(key.Data, key.Size)].emplace_back(command.Data, command.Size);
    return 1;
}

std::uint32_t AcceptWorldCommandPortDependency(
    void*, project_abi::StringView, project_abi::StringView,
    project_abi::StringView, project_abi::StringView,
    project_abi::StringView, project_abi::StringView,
    abi::ModuleError*) noexcept { return 1; }

struct BuildCapture final {
    std::string Directory;
    std::string Artifact;
};

struct DirectoryCapture final {
    std::vector<std::string> Names;
    std::vector<std::string> Paths;
    std::vector<project_abi::ProjectEntryKind> Kinds;
    bool Reject = false;
};

std::uint32_t CaptureDirectoryEntry(
    void* context, const project_abi::ProjectDirectoryEntryView* entry,
    abi::ModuleError*) noexcept {
    auto& capture = *static_cast<DirectoryCapture*>(context);
    if (capture.Reject || entry == nullptr ||
        entry->StructSize < sizeof(project_abi::ProjectDirectoryEntryView)) {
        return 0;
    }
    capture.Names.emplace_back(entry->Name.Data, entry->Name.Size);
    capture.Paths.emplace_back(entry->Path.Data, entry->Path.Size);
    capture.Kinds.push_back(entry->Kind);
    return 1;
}

std::uint32_t CaptureBuildDirectory(
    void* context, project_abi::StringView directory,
    abi::ModuleError*) noexcept {
    static_cast<BuildCapture*>(context)->Directory.assign(
        directory.Data, directory.Size);
    return 1;
}

std::uint32_t CaptureBuildArtifact(
    void* context, project_abi::StringView artifact,
    abi::ModuleError*) noexcept {
    static_cast<BuildCapture*>(context)->Artifact.assign(
        artifact.Data, artifact.Size);
    return 1;
}

project_abi::ProjectPlanSink MakeSink(SinkCapture& capture) {
    return project_abi::ProjectPlanSink{
        sizeof(project_abi::ProjectPlanSink),
        0,
        &capture,
        &SetIdentity,
        &AcceptOne,
        &CaptureInput,
        &AcceptTwo,
        &AcceptUpdate,
        &AcceptCatalog,
        &AcceptImporter,
        &AcceptModule,
        &CaptureStaticInstall,
        &AcceptWorld,
        &CaptureWorldInstall,
        &AcceptRepresentation,
        &AcceptWorldCommandPortDependency,
        &SetWorldStartActive,
        &CaptureWorldOptionalCommand,
    };
}

project_abi::ProjectRefreshResult Refresh(
    const project_abi::ProjectManagerApi& api,
    project_abi::ProjectSessionHandle session,
    SinkCapture& capture,
    bool expectedSuccess = true) {
    auto sink = MakeSink(capture);
    project_abi::ProjectRefreshResult result;
    abi::ModuleError error{};
    const auto succeeded = api.PrepareRefresh(
        api.Context, session, &result, &sink, &error) != 0;
    Require(succeeded == expectedSuccess,
            expectedSuccess
                ? "ProjectManager refresh unexpectedly failed."
                : "ProjectManager accepted an invalid refresh.");
    return result;
}

project_abi::ProjectCommitResult Commit(
    const project_abi::ProjectManagerApi& api,
    project_abi::ProjectSessionHandle session,
    project_abi::ProjectPlanCandidateHandle candidate) {
    project_abi::ProjectCommitResult result;
    abi::ModuleError error{};
    Require(
        api.CommitRefresh(
            api.Context, session, candidate, &result, &error) != 0,
        "ProjectManager did not return a structured commit result.");
    return result;
}

void TestWorldExecutionValidation() {
    HostDiagnosticSnapshot snapshot;
    const WorldHandle world{9,2},otherWorld{10,2};
    snapshot.Worlds.Worlds.push_back({.Handle=world,.RootSystemHost=100});
    snapshot.Worlds.Worlds.push_back({.Handle=otherWorld,.RootSystemHost=200});
    snapshot.Modules.Modules.push_back({.Handle={3,1},.DescriptorId="test.owner"});
    SchedulerPlanDiagnostic plan;
    plan.State=DiagnosticGraphState::Active;
    SchedulerPlanUnitDiagnostic unit;
    unit.SourceHost=100;
    const ExecutionNodeId a{{100,1,1},0},b{{100,2,1},0};
    const ModuleGenerationOwner owner{{3,1},1};
    unit.Commands.push_back({.Node=a,.Name="A",.Owner=owner});
    unit.Commands.push_back({.Node=b,.Name="B",.Owner=owner});
    unit.Exports.push_back({100,MakeTypeId("a"),"a",{{a},{a}}});
    unit.Exports.push_back({100,MakeTypeId("b"),"b",{{b},{b}}});
    const ScopedCheckPoint first{100,MakeTypeId("first")},second{100,MakeTypeId("second")};
    unit.CheckPoints.push_back({first,"first",{second},{}});
    unit.CheckPoints.push_back({second,"second",{}, {first}});
    unit.Placements.push_back({{{a},{a}},{first},{}});
    unit.Placements.push_back({{{b},{b}},{},{second}});
    plan.Units.push_back(unit);snapshot.Scheduler.Plans.push_back(plan);
    snapshot.Worlds.Worlds[0].ControlInstances={{101,"MainControl",owner,100},{102,"NoHostControl",owner,0}};
    snapshot.Worlds.Worlds[1].ControlInstances={{103,"OtherWorldControl",owner,200}};
    auto& sourceUnit=snapshot.Scheduler.Plans[0].Units[0];
    sourceUnit.SourceHosts={{100,0,"Main"},{1010,100,"Nested"},{9000,0,"Unowned"}};
    sourceUnit.Commands.push_back({.Node={{1010,3,1},0},.Name="Nested",.Owner=owner});
    sourceUnit.Commands.push_back({.Node={{9000,4,1},0},.Name="SameModuleButUnowned",.Owner=owner});
    service::ProjectExecutionSnapshot copied;copied.Complete=true;
    RuntimeWorldPlan copiedWorld;copiedWorld.Key="main";
    Require(copied.CaptureWorld(snapshot,copiedWorld,world),"World execution copy failed.");
    Require(copied.Complete && copied.Controls.size()==2 && copied.Controls[1].Host==0 &&
        copied.Commands.size()==4 && copied.Commands[0].ControlType==101 &&
        copied.Commands[2].ControlType==101 && copied.Commands[3].ControlType==0 &&
        copied.Commands[0].CodeGeneration==owner.CodeGeneration,"Control ownership must use the actual Host ancestry, including no-Host instances.");
    snapshot.Worlds.Worlds[0].ControlInstances[0].Name="changed";
    Require(std::string_view(copied.Controls[0].Name.Data,copied.Controls[0].Name.Size)=="MainControl", "Control names must be copied.");
    sourceUnit.SourceHosts[1].Parent=1010;
    service::ProjectExecutionSnapshot cyclic;cyclic.Complete=true;
    Require(cyclic.CaptureWorld(snapshot,copiedWorld,world) && cyclic.Commands[2].ControlType==0,
        "Cyclic Host metadata must terminate without fabricating ownership.");
    service::ProjectExecutionSnapshot hostless;hostless.Complete=true;
    Require(hostless.CaptureWorld(snapshot,copiedWorld,otherWorld) && hostless.Controls.size()==1 && hostless.Commands.empty(),
        "A World with no graph still exposes its actual Control instances.");
    service::ProjectExecutionSnapshot inactive;inactive.Complete=true;
    Require(inactive.CaptureWorld(snapshot,copiedWorld,{}) && inactive.Controls.empty() &&
        service::ProjectExecutionSnapshot::Identity({})==0,"Inactive World cannot acquire a fabricated runtime identity.");
    sourceUnit=unit;
    RuntimeWorldPlan candidate;candidate.Key="main";candidate.Install={"test.owner"};
    candidate.CommandPortDependencies.push_back({"test.owner","a","test.owner","b","test.owner"});
    Require(static_cast<bool>(service::ProjectExecutionSnapshot::Validate(snapshot,world,candidate)),
        "Forward order follows current checkpoint intervals.");
    std::swap(candidate.CommandPortDependencies[0].FirstPort,candidate.CommandPortDependencies[0].SecondPort);
    auto rejected=service::ProjectExecutionSnapshot::Validate(snapshot,world,candidate);
    Require(!rejected && rejected.GetError().Code()=="project.execution_cycle",
        "Reverse order cannot bypass checkpoint constraints.");
    candidate.CommandPortDependencies[0].FirstPort="missing";
    rejected=service::ProjectExecutionSnapshot::Validate(snapshot,world,candidate);
    Require(!rejected && rejected.GetError().Code()=="project.execution_port_missing","Missing port rejected.");
    Require(!service::ProjectExecutionSnapshot::Validate(snapshot,otherWorld,candidate),"Cannot resolve ports from another World.");
    candidate.CommandPortDependencies[0].FirstPort="a";
    candidate.CommandPortDependencies[0].SecondPort="b";
    snapshot.Scheduler.Plans[0].Units[0].Edges.push_back({b,a});
    Require(!service::ProjectExecutionSnapshot::Validate(snapshot,world,candidate),"Existing command edge is retained.");
    snapshot.Scheduler.Plans[0].Units[0]=unit;
    snapshot.Scheduler.Plans[0].Units[0].Exports[0].Boundary.Exits.assign(200,a);
    snapshot.Scheduler.Plans[0].Units[0].Exports[1].Boundary.Entries.assign(200,b);
    rejected=service::ProjectExecutionSnapshot::Validate(snapshot,world,candidate);
    Require(!rejected && rejected.GetError().Code()=="project.execution_budget","Cartesian port expansion is bounded.");
    std::cout << "world execution: checkpoints command_edges missing_ports world_isolation edge_budget=ok\n";
}

int Run(const std::filesystem::path& projectManagerLibrary) {
    TestWorldExecutionValidation();
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
                      ("tye-project-session-test-" + serial);
    const auto projectRoot = root / "Project";
    const auto managerBinary = root / projectManagerLibrary.filename();
    std::filesystem::create_directories(projectRoot / "Assets");
    std::filesystem::copy_file(projectManagerLibrary, managerBinary);
    const auto manifest = root / "module.json";
    std::filesystem::copy_file(projectManagerLibrary.string() + ".manifest.json", manifest);
    Write(projectRoot / ".tye/project.json", Project("Session One"));
    Write(projectRoot / "launch_profiles/default.json", Profile());

    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    {
        const auto size = std::filesystem::file_size(manifest);
        std::ofstream padding(manifest, std::ios::app | std::ios::binary);
        padding << std::string(tye::JsonInputLimits{}.Bytes - size, ' ');
    }
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    if (!loaded) {
        throw std::runtime_error("Could not load ProjectManager: " +
            std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
    }
    auto capability = modules.AcquireCapability<project_abi::ProjectManagerApi>();
    Require(static_cast<bool>(capability),
            "Could not acquire ProjectManager capability v5.");
    const auto& api = *capability.Value().Get();
    auto buildCapability = modules.AcquireCapability<project_abi::ProjectBuildApi>();
    Require(static_cast<bool>(buildCapability),
            "Could not acquire ProjectManager build capability.");
    const auto& buildApi = *buildCapability.Value().Get();
    auto settingsCapability = modules.AcquireCapability<project_abi::ProjectSettingsApi>();
    Require(static_cast<bool>(settingsCapability),
            "Could not acquire ProjectManager settings capability.");
    const auto& settingsApi = *settingsCapability.Value().Get();
    auto workspaceCapability = modules.AcquireCapability<project_abi::ProjectWorkspaceApi>();
    Require(static_cast<bool>(workspaceCapability),
            "Could not acquire ProjectManager workspace capability.");
    const auto& workspaceApi = *workspaceCapability.Value().Get();
    auto editCapability = modules.AcquireCapability<project_abi::ProjectProfileEditApi>();
    Require(static_cast<bool>(editCapability),
            "Could not acquire ProjectManager profile edit capability.");
    const auto& editApi = *editCapability.Value().Get();
    auto pluginCapability = modules.AcquireCapability<tye::package::abi::PackageManagerApi>();
    Require(pluginCapability && pluginCapability.Value().Owner() == capability.Value().Owner(),
            "Project and package services must come from the same module generation.");
    Require(pluginCapability.Value().Get()->Context != api.Context,
            "Package operations must use their own service context.");
    const auto& pluginApi = *pluginCapability.Value().Get();
    auto sourceCapability = modules.AcquireCapability<project_abi::ProjectSourcePlanApi>();
    Require(sourceCapability && sourceCapability.Value().Owner() == capability.Value().Owner(),
            "Source planning must belong to the configured ProjectManager generation.");
    const auto rootText = projectRoot.string();
    const project_abi::ProjectOpenRequest request{
        sizeof(project_abi::ProjectOpenRequest),
        {rootText.data(), rootText.size()},
        {},
    };
    std::string sourcePlan;
    project_abi::ProjectSourcePlanSink sourceSink{sizeof(sourceSink),0,&sourcePlan,
        [](void* context,project_abi::StringView text,abi::ModuleError*) noexcept {
            try {static_cast<std::string*>(context)->assign(text.Data,text.Size);return 1u;}
            catch(...){return 0u;}
        }};
    abi::ModuleError sourceError{};
    Require(sourceCapability.Value().Get()->Collect(sourceCapability.Value().Get()->Context,
        &request,&sourceSink,&sourceError) && sourcePlan.find("\"rules\":[]")!=std::string::npos,
        "ProjectManager should expose a domain-neutral source plan without implicit rules.");
    SinkCapture firstCapture;
    SinkCapture secondCapture;
    auto firstSink = MakeSink(firstCapture);
    auto secondSink = MakeSink(secondCapture);
    project_abi::ProjectSessionHandle first;
    project_abi::ProjectSessionHandle second;
    abi::ModuleError error{};
    const auto profilePath = projectRoot / "launch_profiles/default.json";
    std::ifstream savedProfileStream(profilePath);
    const std::string savedProfile((std::istreambuf_iterator<char>(savedProfileStream)), {});
    {
        auto worldProfile = savedProfile;
        const auto marker = worldProfile.find("\"worlds\":[]");
        Require(marker != std::string::npos, "World profile fixture is missing.");
        worldProfile.replace(marker, std::string("\"worlds\":[]").size(),
            "\"worlds\":[{\"key\":\"asleep\",\"name\":\"Asleep\","
            "\"validation\":\"safe\",\"install\":[]},"
            "{\"key\":\"awake\",\"name\":\"Awake\","
            "\"validation\":\"safe\",\"startActive\":true,\"install\":[]}]"
        );
        Write(profilePath, worldProfile);
        SinkCapture worldCapture;
        auto worldSink = MakeSink(worldCapture);
        project_abi::ProjectSessionHandle worldSession;
        abi::ModuleError worldError{};
        Require(api.OpenProject(api.Context, &request, &worldSession,
                    &worldSink, &worldError) != 0 &&
                    worldCapture.Worlds == std::map<std::string, bool>{
                        {"asleep", false}, {"awake", true}} &&
                    api.CloseProject(api.Context, worldSession, &worldError) != 0,
                "World startup defaults or explicit activation were not emitted.");
        auto invalidActivation = worldProfile;
        const auto flag = invalidActivation.find("\"startActive\":true");
        Require(flag != std::string::npos, "World activation fixture is missing.");
        invalidActivation.replace(flag, std::string("\"startActive\":true").size(),
                                  "\"startActive\":\"yes\"");
        Write(profilePath, invalidActivation);
        project_abi::ProjectSessionHandle invalidSession;
        abi::ModuleError invalidError{};
        Require(api.OpenProject(api.Context, &request, &invalidSession,
                    &worldSink, &invalidError) == 0 &&
                    !invalidSession.IsValid() &&
                    std::string(invalidError.Code) == "project.world_start_invalid",
                "ProjectManager accepted a non-boolean World startup flag.");
        auto unmigratedCommand = worldProfile;
        const auto install = unmigratedCommand.find("\"startActive\":true,\"install\":[]");
        Require(install != std::string::npos,
            "World profile installation fixture is missing.");
        unmigratedCommand.replace(install,
            std::string("\"startActive\":true,\"install\":[]").size(),
            "\"startActive\":true,\"install\":[],"
            "\"optionalCommands\":[\"test.project.optional_command\"]");
        Write(profilePath, unmigratedCommand);
        invalidError = {};
        Require(api.OpenProject(api.Context, &request, &invalidSession,
                    &worldSink, &invalidError) == 0 &&
                    std::string(invalidError.Code) == "project.worlds_invalid",
            "An unmigrated schema 3 profile accepted optional Commands.");
        Write(profilePath, savedProfile);
    }
    {
        const std::string contentPath = "Source/Assets/Worlds/Default.world";
        const auto worldPath = projectRoot / contentPath;
        const std::string worldText=R"({"schemaVersion":2,"name":"Default World","validation":"safe","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
        auto contentProfile = savedProfile;
        const auto marker = contentProfile.find("\"worlds\":[]");
        Require(marker != std::string::npos, "World content fixture is missing.");
        const auto definition = "{\"key\":\"main\",\"name\":\"Default World\","
            "\"validation\":\"safe\",\"install\":[],\"startActive\":false,"
            "\"content\":\"" + contentPath + "\"}";
        contentProfile.replace(marker, sizeof("\"worlds\":[]") - 1,
            "\"worlds\":[" + definition + "]");
        Write(worldPath, worldText);
        Write(profilePath, contentProfile);
        SinkCapture capture;
        auto sink = MakeSink(capture);
        project_abi::ProjectSessionHandle session;
        abi::ModuleError contentError{};
        if (!api.OpenProject(api.Context, &request, &session, &sink, &contentError))
            throw std::runtime_error("Default World open failed: " + std::string(contentError.Code) +
                " " + contentError.Message);
        Require(capture.Worlds == std::map<std::string, bool>{{"main", false}},
            "default World content changed inactive startup policy");
        project_abi::ProjectWorldFile resolved;
        Require(workspaceApi.ResolveWorldFile(workspaceApi.Context, session,
                {contentPath.data(), contentPath.size()}, &resolved, &contentError) &&
                std::string(resolved.Key) == "main" && std::string(resolved.Name) == "Default World" &&
                capture.Worlds == std::map<std::string, bool>{{"main", false}},
            ".world file resolution failed or rewrote the inactive startup policy");
        const auto preserved = resolved;
        const auto unboundPath = "Source/Assets/Worlds/Other.world";
        Write(projectRoot / unboundPath, worldText);
        Require(!workspaceApi.ResolveWorldFile(workspaceApi.Context, session,
                {unboundPath, std::strlen(unboundPath)}, &resolved, &contentError) &&
                std::string(contentError.Code) == "project.world_content_unbound" &&
                std::memcmp(&resolved, &preserved, sizeof(resolved)) == 0,
            "an unbound file opened or a failed resolution changed its output");
        Write(profilePath, contentProfile + "\n");
        Require(!workspaceApi.ResolveWorldFile(workspaceApi.Context, session,
                {contentPath.data(), contentPath.size()}, &resolved, &contentError) &&
                std::string(contentError.Code) == "project.world_profile_stale",
            "an uncommitted Profile was used to activate a World");
        Write(profilePath, contentProfile);
        std::filesystem::remove(projectRoot / unboundPath);
        Require(
            std::find(capture.InputDependencies.begin(), capture.InputDependencies.end(),
                std::filesystem::canonical(worldPath).string()) != capture.InputDependencies.end(),
            "default World content was not tracked as a project input");
        for (const auto& invalid : {
                R"({"schemaVersion":1,"controls":{}})",
                R"({"schemaVersion":2,"controls":[]})",
                R"({"schemaVersion":1,"controls":[],"entities":[]})",
                R"({"schemaVersion":1,"controls":[{"owner":"tye.ecs"}]})"}) {
            Write(worldPath, invalid);
            project_abi::ProjectSessionHandle denied;
            contentError = {};
            Require(!api.OpenProject(api.Context, &request, &denied, &sink, &contentError) &&
                !denied.IsValid(), "invalid or unsupported World content was silently discarded");
            Require(!workspaceApi.ResolveWorldFile(workspaceApi.Context, session,
                {contentPath.data(), contentPath.size()}, &resolved, &contentError),
                "a corrupted or unsupported .world file was accepted for live opening");
            Require(!std::string_view(contentError.Code).empty(), "World content refusal had no diagnostic");
        }
        std::filesystem::remove(worldPath);
        SinkCapture missing;
        Refresh(api, session, missing, false);
        Write(worldPath, worldText+"\n");
        SinkCapture restored;
        const auto ready = Refresh(api, session, restored);
        Require(ready.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
            ready.Candidate.IsValid(), "restored World content did not recover the failed refresh");
        Write(worldPath, worldText+"\n\n");
        Require(Commit(api, session, ready.Candidate).Status == project_abi::ProjectCommitStatus::Stale,
            "World content changed after validation but a stale candidate was committed");
        Require(api.CloseProject(api.Context, session, &contentError),
            "World content refusal damaged the existing project session");
        Write(worldPath, worldText);
        auto secondDefinition = definition;
        secondDefinition.replace(secondDefinition.find("\"main\""), 6, "\"second\"");
        auto ambiguousProfile = savedProfile;
        ambiguousProfile.replace(marker, sizeof("\"worlds\":[]") - 1,
            "\"worlds\":[" + definition + "," + secondDefinition + "]");
        Write(profilePath, ambiguousProfile);
        SinkCapture ambiguous;
        auto ambiguousSink = MakeSink(ambiguous);
        Require(api.OpenProject(api.Context, &request, &session, &ambiguousSink, &contentError) &&
            !workspaceApi.ResolveWorldFile(workspaceApi.Context, session,
                {contentPath.data(), contentPath.size()}, &resolved, &contentError) &&
            std::string(contentError.Code) == "project.world_content_ambiguous" &&
            std::memcmp(&resolved, &preserved, sizeof(resolved)) == 0 &&
            api.CloseProject(api.Context, session, &contentError),
            "ambiguous World content activated a guessed key or changed its output");
        auto activeProfile = contentProfile;
        const auto inactive = activeProfile.find("\"startActive\":false");
        activeProfile.replace(inactive, sizeof("\"startActive\":false") - 1, "\"startActive\":true");
        Write(profilePath, activeProfile);
        SinkCapture active;
        auto activeSink = MakeSink(active);
        Require(api.OpenProject(api.Context, &request, &session, &activeSink, &contentError) &&
            active.Worlds == std::map<std::string, bool>{{"main", true}} &&
            api.CloseProject(api.Context, session, &contentError),
            "explicit activation of the empty World content was refused");
        auto escapingProfile = contentProfile;
        const auto pathIndex = escapingProfile.find(contentPath);
        escapingProfile.replace(pathIndex, contentPath.size(), "../outside.world");
        Write(profilePath, escapingProfile);
        session = {};
        contentError = {};
        Require(!api.OpenProject(api.Context, &request, &session, &sink, &contentError) &&
            !session.IsValid() && std::string(contentError.Code) == "project.world_content_path_invalid",
            "World content escaped the approved project root");
        Write(profilePath, savedProfile);
        std::filesystem::remove(worldPath);
        std::filesystem::remove(worldPath.parent_path());
        std::filesystem::remove(worldPath.parent_path().parent_path());
        std::filesystem::remove(projectRoot / "Source");
    }
    for (const auto& limitedPath : {projectRoot / ".tye/project.json", profilePath}) {
        for (const auto kind : {"depth", "bytes", "string_bytes", "container_entries", "nodes"}) {
            Write(limitedPath, JsonLimitInput(kind));
            abi::ModuleError limited{};
            project_abi::ProjectSessionHandle denied;
            Require(api.OpenProject(api.Context, &request, &denied, &firstSink, &limited) == 0 &&
                        !denied.IsValid() && std::string(limited.Code) == "json.input_limit_exceeded" &&
                        std::string(limited.Message).find("limit=") != std::string::npos &&
                        std::string(limited.Message).find("observed=") != std::string::npos &&
                        std::string(limited.Message).find(limitedPath.string()) != std::string::npos &&
                        std::string(limited.Message).find(std::string("kind=") + kind) != std::string::npos,
                    "Project input did not reject shared JSON limit before parsing.");
        }
        Write(projectRoot / ".tye/project.json", Project("Session One"));
        Write(profilePath, savedProfile);
    }
    for (const auto& invalidProfile : {
             Profile("17592186044416", "4"),
             Profile("18446744073709551616", "4"),
             Profile("8", "17592186044416")}) {
        Write(profilePath, invalidProfile);
        project_abi::ProjectSessionHandle denied;
        abi::ModuleError invalid{};
        if (api.OpenProject(api.Context, &request, &denied,
                &firstSink, &invalid) != 0 || denied.IsValid() ||
            std::string(invalid.Code) != "project.resource_updates_invalid") {
            throw std::runtime_error(
                "An out-of-range resource budget was accepted or misdiagnosed: " +
                std::string(invalid.Code) + " " + invalid.Message);
        }
    }
    Write(profilePath, savedProfile);
    const auto readProfile = [&] {
        std::ifstream stream(profilePath, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    const auto prepareEdit = [&](std::string_view proposed,
                                 bool expectedSuccess) {
        SinkCapture capture;
        auto sink = MakeSink(capture);
        project_abi::ProjectProfileEditHandle edit;
        abi::ModuleError editError{};
        const auto prepared = editApi.Prepare(
            editApi.Context, &request, {proposed.data(), proposed.size()},
            &edit, &sink, &editError) != 0;
        Require(prepared == expectedSuccess && edit.IsValid() == expectedSuccess,
                "Profile edit candidate validation returned the wrong result.");
        return edit;
    };
    const auto commitEdit = [&](project_abi::ProjectProfileEditHandle edit) {
        project_abi::ProjectProfileEditStatus status{};
        abi::ModuleError editError{};
        Require(editApi.Commit(editApi.Context, edit, &status, &editError) != 0,
                "Profile edit did not return a structured commit result.");
        return status;
    };
    auto editedProfile = savedProfile;
    const auto profileId = editedProfile.find("\"id\":\"default\"");
    Require(profileId != std::string::npos, "Profile edit fixture is missing an id.");
    editedProfile.replace(profileId, sizeof("\"id\":\"default\"") - 1,
                          "\"id\":\"edited\"");
    static_cast<void>(prepareEdit("{\"schemaVersion\":3}", false));
    Require(readProfile() == savedProfile,
            "An invalid profile edit changed the source file.");
    auto edit = prepareEdit(editedProfile, true);
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "edit_replace", 1) == 0,
            "Could not enable profile edit publication failure injection.");
    Require(commitEdit(edit) == project_abi::ProjectProfileEditStatus::RetryableFailure &&
                readProfile() == savedProfile,
            "A failed profile edit changed the active profile.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear profile edit publication failure injection.");
    Require(commitEdit(edit) == project_abi::ProjectProfileEditStatus::Committed &&
                readProfile() == editedProfile,
            "A valid profile edit did not publish the exact candidate bytes.");
    auto staleEdit = prepareEdit(savedProfile, true);
    Write(profilePath, Profile("9", "4"));
    const auto externalProfile = readProfile();
    Require(commitEdit(staleEdit) == project_abi::ProjectProfileEditStatus::Stale &&
                readProfile() == externalProfile,
            "An external profile change was overwritten by a stale edit.");
    auto cancelledEdit = prepareEdit(savedProfile, true);
    editApi.Cancel(editApi.Context, cancelledEdit);
    Require(commitEdit(cancelledEdit) == project_abi::ProjectProfileEditStatus::Stale &&
                readProfile() == externalProfile,
            "A cancelled profile edit remained publishable.");
    Write(profilePath, savedProfile);
    std::filesystem::create_directories(projectRoot / "Modules");
    std::filesystem::copy_file(manifest,
        projectRoot / "Modules/project_manager.manifest.json");
    auto structuredProfile = Profile("8e0", "4.0");
    const auto modulesMarker = structuredProfile.find("\"modules\":[]");
    const auto worldsMarker = structuredProfile.find("\"worlds\":[]");
    Require(modulesMarker != std::string::npos && worldsMarker != std::string::npos,
            "Structured profile edit fixture is missing arrays.");
    structuredProfile.replace(worldsMarker, sizeof("\"worlds\":[]") - 1,
        "\"worlds\":[{\"key\":\"main\",\"name\":\"Main\","
        "\"validation\":\"safe\",\"install\":[]}]" );
    structuredProfile.replace(modulesMarker, sizeof("\"modules\":[]") - 1,
        "\"modules\":[{\"manifest\":\"Modules/project_manager.manifest.json\","
        "\"watch\":false}]" );
    Write(profilePath, structuredProfile);
    SinkCapture beginCapture;
    auto beginSink = MakeSink(beginCapture);
    project_abi::ProjectProfileEditHandle structuredEdit;
    abi::ModuleError structuredError{};
    Require(editApi.Begin(editApi.Context, &request, &structuredEdit,
                &beginSink, &structuredError) != 0 && structuredEdit.IsValid(),
            "Could not begin a structured profile edit.");
    const auto applyEdit = [&](project_abi::ProjectProfileEditOperationKind kind,
                               std::string_view value, bool enabled,
                               bool expectedSuccess,
                               std::string_view worldKey = "main") {
        const project_abi::ProjectProfileEditOperation operation{
            sizeof(project_abi::ProjectProfileEditOperation), kind,
            static_cast<std::uint8_t>(enabled), 0,
            {worldKey.data(), worldKey.size()}, {value.data(), value.size()}};
        SinkCapture capture;
        auto sink = MakeSink(capture);
        abi::ModuleError operationError{};
        const auto applied = editApi.Apply(editApi.Context, structuredEdit,
            &operation, &sink, &operationError) != 0;
        Require(applied == expectedSuccess,
                "A structured profile edit operation returned the wrong result.");
    };
    applyEdit(project_abi::ProjectProfileEditOperationKind::WorldModule,
              "tye.missing", true, false);
    applyEdit(project_abi::ProjectProfileEditOperationKind::WorldModule,
              "tye.project.default", true, true);
    applyEdit(project_abi::ProjectProfileEditOperationKind::WorldStartActive,
              {}, true, true);
    applyEdit(project_abi::ProjectProfileEditOperationKind::WorldValidation,
              "invalid", false, false);
    applyEdit(project_abi::ProjectProfileEditOperationKind::WorldValidation,
              "debug", false, true);
    applyEdit(project_abi::ProjectProfileEditOperationKind::StaticModule,
              "tye.project.default", true, false);
    applyEdit(project_abi::ProjectProfileEditOperationKind::StaticModule,
              "tye.project.default", true, true, {});
    applyEdit(project_abi::ProjectProfileEditOperationKind::ModuleWatch,
              "tye.project.default", true, true, {});
    {
        project_abi::ProjectProfileEditOperation operation;
        operation.Kind=project_abi::ProjectProfileEditOperationKind::WorldExecutionDependency;
        operation.Enabled=1;operation.WorldKey={"main",4};
        operation.FirstModule={"tye.project.default",19};operation.SecondModule=operation.FirstModule;
        operation.FirstPort={"test.first",10};operation.SecondPort={"test.second",11};
        SinkCapture capture;auto sink=MakeSink(capture);abi::ModuleError error{};
        Require(editApi.Apply(editApi.Context,structuredEdit,&operation,&sink,&error)!=0,"Additive World order edit failed");
        std::swap(operation.FirstPort,operation.SecondPort);
        Require(editApi.Apply(editApi.Context,structuredEdit,&operation,&sink,&error)==0 &&
            std::string(error.Code)=="project.edit_order_cycle","World order cycle did not preserve prior candidate");
        operation.Enabled=0;
        Require(editApi.Apply(editApi.Context,structuredEdit,&operation,&sink,&error)==0,"World order cannot remove required dependencies");
    }
    Require(commitEdit(structuredEdit) == project_abi::ProjectProfileEditStatus::Committed,
            "Structured profile edits did not commit.");
    Require(readProfile().find("\"maxPendingMiB\":8e0") != std::string::npos &&
                readProfile().find("\"maxPendingMiBPerSource\":4.0") != std::string::npos,
            "A structured edit changed the spelling of untouched JSON numbers.");
    Require(readProfile().find("test.first")!=std::string::npos && readProfile().find("test.second")!=std::string::npos,
        "World order was not persisted with the profile");
    SinkCapture structuredCapture;
    auto structuredSink = MakeSink(structuredCapture);
    project_abi::ProjectSessionHandle structuredSession;
    Require(api.OpenProject(api.Context, &request, &structuredSession,
                &structuredSink, &structuredError) != 0 &&
                structuredCapture.Worlds == std::map<std::string, bool>{{"main", true}} &&
                structuredCapture.WorldModules["main"] ==
                    std::vector<std::string>{"tye.project.default"} &&
                structuredCapture.StaticModules ==
                    std::vector<std::string>{"tye.project.default"} &&
                structuredCapture.ModuleWatch ==
                    std::vector<std::uint32_t>{1} &&
                api.CloseProject(api.Context, structuredSession, &structuredError) != 0,
            "Committed structured edits were not visible through ProjectManager.");
    project_abi::ProjectProfileEditHandle manifestEdit;
    SinkCapture manifestCapture;
    auto manifestSink = MakeSink(manifestCapture);
    Require(editApi.Begin(editApi.Context, &request, &manifestEdit,
                &manifestSink, &structuredError) != 0 && manifestEdit.IsValid(),
            "Could not begin a profile edit observing a module manifest.");
    const auto copiedManifest = projectRoot / "Modules/project_manager.manifest.json";
    std::ifstream manifestStream(copiedManifest, std::ios::binary);
    const std::string manifestContent(
        std::istreambuf_iterator<char>(manifestStream), {});
    Write(copiedManifest, manifestContent + " ");
    Require(commitEdit(manifestEdit) == project_abi::ProjectProfileEditStatus::Stale,
            "A changed module manifest did not invalidate the profile edit.");
    Write(copiedManifest, manifestContent);
    project_abi::ProjectProfileEditHandle sameStampEdit;
    SinkCapture sameStampCapture;
    auto sameStampSink = MakeSink(sameStampCapture);
    Require(editApi.Begin(editApi.Context, &request, &sameStampEdit,
                &sameStampSink, &structuredError) != 0,
            "Could not begin a content-observed profile edit.");
    const auto originalStamp = std::filesystem::last_write_time(copiedManifest);
    auto sameSizeManifest = manifestContent;
    const auto namePosition = sameSizeManifest.find("Default ProjectManager");
    Require(namePosition != std::string::npos,
            "The module manifest fixture has no editable name.");
    sameSizeManifest[namePosition] = 'X';
    Write(copiedManifest, sameSizeManifest);
    std::filesystem::last_write_time(copiedManifest, originalStamp);
    Require(commitEdit(sameStampEdit) ==
                project_abi::ProjectProfileEditStatus::Stale,
            "A same-size, same-timestamp manifest edit escaped candidate observation.");
    Write(copiedManifest, manifestContent);

    const auto pluginDirectory = projectRoot / "Source/Assets/Packages";
    const auto pluginManifest = [&](std::string_view id,
                                    std::string_view moduleVersion) {
        return std::string("{\"schemaVersion\":1,\"id\":\"") +
            std::string(id) +
            "\",\"version\":\"1.0.0\",\"requiredModules\":[" +
            "{\"id\":\"tye.project.default\",\"version\":\"" +
            std::string(moduleVersion) +
            "\",\"scope\":\"static\"}," +
            "{\"id\":\"tye.project.default\",\"version\":\"" +
            std::string(moduleVersion) +
            "\",\"scope\":\"world\"}]}";
    };
    Write(pluginDirectory / "first/plugin.json",
          pluginManifest("plugin.first", "2.0.0"));
    Write(pluginDirectory / "second/plugin.json",
          pluginManifest("plugin.second", "2.0.0"));
    Write(projectRoot / ".tye/Packages/installed.json", R"({"schemaVersion":2,
      "plugins":[{"manifest":"first/plugin.json"},
                 {"manifest":"second/plugin.json"}]})");
    auto pluginProfile = structuredProfile;
    const auto schemaMarker = pluginProfile.find("\"schemaVersion\":3");
    Require(schemaMarker != std::string::npos,
            "Plugin profile fixture has no schema version.");
    pluginProfile.replace(schemaMarker, sizeof("\"schemaVersion\":3") - 1,
                          "\"schemaVersion\":4");
    pluginProfile.pop_back();
    const auto enabledPlugins = [&](std::string_view selection) {
        return pluginProfile + ",\"enabledPlugins\":[" +
            std::string(selection) + "]}";
    };
    const auto firstSelection =
        "{\"id\":\"plugin.first\",\"worlds\":[\"main\"]}";
    const auto secondSelection =
        "{\"id\":\"plugin.second\",\"worlds\":[\"main\"]}";
    const auto checkPluginPlan = [&](const std::string& profile,
                                     bool expectedModule) {
        Write(profilePath, profile);
        SinkCapture capture;
        auto sink = MakeSink(capture);
        project_abi::ProjectSessionHandle session;
        abi::ModuleError pluginError{};
        Require(api.OpenProject(api.Context, &request, &session,
                    &sink, &pluginError) != 0 && session.IsValid(),
                "ProjectManager rejected a valid plugin environment plan.");
        Require((capture.StaticModules ==
                    (expectedModule
                        ? std::vector<std::string>{"tye.project.default"}
                        : std::vector<std::string>{})) &&
                    (capture.WorldModules["main"] ==
                    (expectedModule
                        ? std::vector<std::string>{"tye.project.default"}
                        : std::vector<std::string>{})) &&
                    api.CloseProject(api.Context, session, &pluginError) != 0,
                "Plugin requirements did not merge into one effective module plan.");
    };
    checkPluginPlan(enabledPlugins(
        std::string(firstSelection) + "," + secondSelection), true);
    Write(profilePath, enabledPlugins(firstSelection));
    project_abi::ProjectProfileEditHandle selectionEdit;
    SinkCapture selectionPlan;
    auto selectionPlanSink = MakeSink(selectionPlan);
    abi::ModuleError selectionError{};
    Require(editApi.Begin(editApi.Context, &request, &selectionEdit,
                &selectionPlanSink, &selectionError) != 0,
            "Could not inspect a plugin-derived module plan.");
    SelectionCapture explicitSelections;
    project_abi::ProjectProfileSelectionSink selectionSink{
        sizeof(project_abi::ProjectProfileSelectionSink), 0,
        &explicitSelections, &CaptureSelection};
    Require(editApi.ReadSelections(editApi.Context, selectionEdit,
                &selectionSink, &selectionError) != 0 &&
                explicitSelections.Kinds == std::vector{
                    project_abi::ProjectProfileSelectionKind::PluginEnabled,
                    project_abi::ProjectProfileSelectionKind::PluginWorld} &&
                explicitSelections.Worlds ==
                    std::vector<std::string>{"", "main"} &&
                explicitSelections.Values ==
                    std::vector<std::string>{"plugin.first", "plugin.first"},
            "A plugin-derived module was reported as an explicit profile selection.");
    editApi.Cancel(editApi.Context, selectionEdit);
    checkPluginPlan(enabledPlugins(secondSelection), true);
    checkPluginPlan(enabledPlugins({}), false);
    Write(profilePath, enabledPlugins({}));
    project_abi::ProjectProfileEditHandle pluginEdit;
    SinkCapture pluginBeginCapture;
    auto pluginBeginSink = MakeSink(pluginBeginCapture);
    abi::ModuleError pluginEditError{};
    Require(editApi.Begin(editApi.Context, &request, &pluginEdit,
                &pluginBeginSink, &pluginEditError) != 0,
            "Could not begin a plugin selection edit.");
    const project_abi::ProjectProfileEditOperation enablePluginWorld{
        sizeof(project_abi::ProjectProfileEditOperation),
        project_abi::ProjectProfileEditOperationKind::PluginWorld,
        1, 0, {"main", 4}, {"plugin.first", 12}};
    SinkCapture pluginCandidateCapture;
    auto pluginCandidateSink = MakeSink(pluginCandidateCapture);
    Require(editApi.Apply(editApi.Context, pluginEdit, &enablePluginWorld,
                &pluginCandidateSink, &pluginEditError) != 0 &&
                pluginCandidateCapture.StaticModules ==
                    std::vector<std::string>{"tye.project.default"} &&
                pluginCandidateCapture.WorldModules["main"] ==
                    std::vector<std::string>{"tye.project.default"} &&
                commitEdit(pluginEdit) ==
                    project_abi::ProjectProfileEditStatus::Committed,
            "Plugin World selection did not create one effective candidate.");
    project_abi::ProjectProfileEditHandle stalePluginEdit;
    SinkCapture stalePluginCapture;
    auto stalePluginSink = MakeSink(stalePluginCapture);
    Require(editApi.Begin(editApi.Context, &request, &stalePluginEdit,
                &stalePluginSink, &pluginEditError) != 0,
            "Could not observe plugin inputs for a candidate.");
    const auto firstPluginManifest = pluginDirectory / "first/plugin.json";
    const auto originalFirstPlugin = pluginManifest("plugin.first", "2.0.0");
    Write(firstPluginManifest, originalFirstPlugin + " ");
    Require(commitEdit(stalePluginEdit) ==
                project_abi::ProjectProfileEditStatus::Stale,
            "A changed plugin manifest did not invalidate the candidate.");
    Write(firstPluginManifest, originalFirstPlugin);
    project_abi::ProjectProfileEditHandle disableEdit;
    SinkCapture disableCapture;
    auto disableSink = MakeSink(disableCapture);
    Require(editApi.Begin(editApi.Context, &request, &disableEdit,
                &disableSink, &pluginEditError) != 0,
            "Could not begin a plugin disable edit.");
    const project_abi::ProjectProfileEditOperation disablePlugin{
        sizeof(project_abi::ProjectProfileEditOperation),
        project_abi::ProjectProfileEditOperationKind::PluginEnable,
        0, 0, {}, {"plugin.first", 12}};
    SinkCapture disabledPlan;
    auto disabledSink = MakeSink(disabledPlan);
    Require(editApi.Apply(editApi.Context, disableEdit, &disablePlugin,
                &disabledSink, &pluginEditError) != 0 &&
                disabledPlan.StaticModules.empty() &&
                disabledPlan.WorldModules["main"].empty() &&
                commitEdit(disableEdit) ==
                    project_abi::ProjectProfileEditStatus::Committed,
            "Disabling the plugin did not remove only its derived requirements.");
    Write(pluginDirectory / "second/plugin.json",
          pluginManifest("plugin.second", "9.9.9"));
    Write(profilePath, enabledPlugins(secondSelection));
    SinkCapture rejectedPlugin;
    auto rejectedSink = MakeSink(rejectedPlugin);
    project_abi::ProjectSessionHandle rejectedSession;
    abi::ModuleError pluginError{};
    Require(api.OpenProject(api.Context, &request, &rejectedSession,
                &rejectedSink, &pluginError) == 0 &&
                std::string(pluginError.Code) == "project.plugin_module_unavailable",
            "A plugin module version conflict was accepted.");
    Write(pluginDirectory / "second/plugin.json",
          pluginManifest("plugin.second", "2.0.0"));
    Write(profilePath, enabledPlugins(
        "{\"id\":\"plugin.second\",\"worlds\":[\"missing\"]}"));
    pluginError = {};
    Require(api.OpenProject(api.Context, &request, &rejectedSession,
                &rejectedSink, &pluginError) == 0 &&
                std::string(pluginError.Code) == "project.plugin_world_invalid",
            "A plugin selected an unknown World.");
    Write(profilePath, savedProfile);
    project_abi::ProjectProfileEditHandle upgradeEdit;
    SinkCapture upgradeCapture;
    auto upgradeSink = MakeSink(upgradeCapture);
    Require(editApi.Begin(editApi.Context, &request, &upgradeEdit,
                &upgradeSink, &pluginEditError) != 0,
            "Could not begin an explicit profile migration.");
    const project_abi::ProjectProfileEditOperation upgradeProfile{
        sizeof(project_abi::ProjectProfileEditOperation),
        project_abi::ProjectProfileEditOperationKind::UpgradePluginProfile,
        0, 0, {}, {}};
    SinkCapture upgradedPlan;
    auto upgradedSink = MakeSink(upgradedPlan);
    Require(editApi.Apply(editApi.Context, upgradeEdit, &upgradeProfile,
                &upgradedSink, &pluginEditError) != 0 &&
                commitEdit(upgradeEdit) ==
                    project_abi::ProjectProfileEditStatus::Committed &&
                readProfile().find("\"schemaVersion\":4") !=
                    std::string::npos &&
                readProfile().find("\"enabledPlugins\":[]") !=
                    std::string::npos,
            "Explicit profile migration did not publish plugin schema 4.");
    {
        auto commandProfile = readProfile();
        const auto marker = commandProfile.find("\"worlds\":[]");
        Require(marker != std::string::npos,
            "Migrated profile has no World list to edit.");
        commandProfile.replace(marker, std::string("\"worlds\":[]").size(),
            "\"worlds\":[{\"key\":\"main\",\"name\":\"Main\","
            "\"validation\":\"debug\",\"install\":[]}]" );
        Write(profilePath, commandProfile);
        project_abi::ProjectProfileEditHandle commandEdit;
        SinkCapture commandBegin;
        auto commandBeginSink = MakeSink(commandBegin);
        abi::ModuleError commandError{};
        Require(editApi.Begin(editApi.Context, &request, &commandEdit,
                    &commandBeginSink, &commandError) != 0,
            "Could not begin an optional Command selection edit.");
        constexpr std::string_view commandKey = "test.project.optional_command";
        const project_abi::ProjectProfileEditOperation selectCommand{
            sizeof(project_abi::ProjectProfileEditOperation),
            project_abi::ProjectProfileEditOperationKind::WorldOptionalCommand,
            1, 0, {"main", 4}, {commandKey.data(), commandKey.size()}};
        SinkCapture commandCandidate;
        auto commandCandidateSink = MakeSink(commandCandidate);
        Require(editApi.Apply(editApi.Context, commandEdit, &selectCommand,
                    &commandCandidateSink, &commandError) != 0 &&
                    commandCandidate.WorldOptionalCommands["main"] ==
                        std::vector<std::string>{std::string(commandKey)},
            "A selected optional Command did not enter the candidate plan.");
        auto clearCommand = selectCommand;
        clearCommand.Enabled = 0;
        SinkCapture clearedCandidate;
        auto clearedSink = MakeSink(clearedCandidate);
        Require(editApi.Apply(editApi.Context, commandEdit, &clearCommand,
                    &clearedSink, &commandError) != 0 &&
                    clearedCandidate.WorldOptionalCommands.empty(),
            "Removing an optional Command did not clear its candidate selection.");
        SinkCapture restoredCandidate;
        auto restoredSink = MakeSink(restoredCandidate);
        Require(editApi.Apply(editApi.Context, commandEdit, &selectCommand,
                    &restoredSink, &commandError) != 0 &&
                    restoredCandidate.WorldOptionalCommands["main"] ==
                        std::vector<std::string>{std::string(commandKey)},
            "An optional Command could not be reselected in one candidate.");
        SelectionCapture commandSelections;
        project_abi::ProjectProfileSelectionSink commandSelectionSink{
            sizeof(project_abi::ProjectProfileSelectionSink), 0,
            &commandSelections, &CaptureSelection};
        Require(editApi.ReadSelections(editApi.Context, commandEdit,
                    &commandSelectionSink, &commandError) != 0 &&
                    commandSelections.Kinds == std::vector{
                        project_abi::ProjectProfileSelectionKind::WorldOptionalCommand} &&
                    commandSelections.Worlds == std::vector<std::string>{"main"} &&
                    commandSelections.Values ==
                        std::vector<std::string>{std::string(commandKey)} &&
                    commitEdit(commandEdit) ==
                        project_abi::ProjectProfileEditStatus::Committed,
            "An optional Command edit did not persist its explicit selection.");
        SinkCapture reopenedCommands;
        auto reopenedSink = MakeSink(reopenedCommands);
        project_abi::ProjectSessionHandle reopenedSession;
        Require(api.OpenProject(api.Context, &request, &reopenedSession,
                    &reopenedSink, &commandError) != 0 &&
                    reopenedCommands.WorldOptionalCommands["main"] ==
                        std::vector<std::string>{std::string(commandKey)} &&
                    api.CloseProject(api.Context, reopenedSession, &commandError) != 0,
            "A committed optional Command selection was lost on reopen.");
        auto duplicate = readProfile();
        constexpr std::string_view selection =
            "\"optionalCommands\":[\"test.project.optional_command\"]";
        const auto selectedAt = duplicate.find(selection);
        Require(selectedAt != std::string::npos,
            "Committed optional Command selection is missing from the profile.");
        duplicate.replace(selectedAt, selection.size(),
            "\"optionalCommands\":[\"test.project.optional_command\","
            "\"test.project.optional_command\"]");
        Write(profilePath, duplicate);
        SinkCapture rejectedCommands;
        auto rejectedSink = MakeSink(rejectedCommands);
        project_abi::ProjectSessionHandle rejectedSession;
        commandError = {};
        Require(api.OpenProject(api.Context, &request, &rejectedSession,
                    &rejectedSink, &commandError) == 0 &&
                    std::string(commandError.Code) ==
                        "project.world_optional_commands_invalid",
            "A World accepted a duplicate optional Command identity.");
    }
    Write(profilePath, savedProfile);
    std::filesystem::remove_all(pluginDirectory);
    std::filesystem::remove(projectRoot / ".tye/Packages/installed.json");
    const auto packageSource = root / "plugin-source";
    const auto packageManifest = [&](std::string_view id) {
        return std::string("{\"schemaVersion\":2,\"sourceRoot\":\"Assets\",\"projectConfiguration\":{\"origin\":\"original-project\"},\"id\":\"") +
            std::string(id) +
            "\",\"version\":\"1.0.0\",\"requiredModules\":[]}";
    };
    Write(packageSource / "plugin.json", packageManifest("plugin.local"));
    Write(packageSource / "Assets/material.bin", "material-payload");
    Write(packageSource / "Scripts/behavior.cpp", "script-payload");
    const auto sourceText = packageSource.string();
    const auto installLocal = [&] {
        abi::ModuleError installError{};
        const auto result = pluginApi.InstallLocal(pluginApi.Context,
            {rootText.data(), rootText.size()},
            {sourceText.data(), sourceText.size()}, &installError);
        return std::pair{result != 0, std::string(installError.Code)};
    };
    Require(installLocal().first, "A complete local plugin package did not install.");
    const auto installedCatalog = projectRoot / ".tye/Packages/installed.json";
    std::ifstream catalogStream(installedCatalog);
    const std::string catalogBeforeFailure(
        std::istreambuf_iterator<char>(catalogStream), {});
    Require(catalogBeforeFailure.find("plugin.local-") != std::string::npos,
            "The local plugin package was not registered in the installed catalog.");
    std::size_t publishedPackages = 0;
    for (const auto& entry : std::filesystem::directory_iterator(
             pluginDirectory)) {
        ++publishedPackages;
        Require(std::filesystem::is_regular_file(
                    entry.path() / "Assets/material.bin") &&
                    std::filesystem::is_regular_file(
                        entry.path() / "Scripts/behavior.cpp"),
                "Local plugin installation did not preserve package contents.");
    }
    const auto duplicateInstall = installLocal();
    if (publishedPackages != 1 || duplicateInstall.first ||
        duplicateInstall.second != "project.plugin_already_installed") {
        throw std::runtime_error(
            "A duplicate plugin identity was accepted: " +
            duplicateInstall.second);
    }
    Write(packageSource / "plugin.json", packageManifest("plugin.retry"));
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE",
                     "plugin_catalog_replace", 1) == 0,
            "Could not enable plugin catalog failure injection.");
    const auto failedInstall = installLocal();
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear plugin catalog failure injection.");
    std::ifstream unchangedCatalog(installedCatalog);
    Require(!failedInstall.first &&
                failedInstall.second == "project.plugin_catalog_write_failed" &&
                std::string(std::istreambuf_iterator<char>(unchangedCatalog), {}) ==
                    catalogBeforeFailure &&
                std::distance(std::filesystem::directory_iterator(
                                  pluginDirectory),
                              std::filesystem::directory_iterator{}) == 1,
            "A failed catalog publication left a new plugin package or changed the catalog.");
    const auto pendingPackages = pluginDirectory;
    Write(pendingPackages / ".tye-install-crashed/plugin.json",
          packageManifest("plugin.pending"));
    Write(pendingPackages / "plugin.orphan-crashed/plugin.json",
          packageManifest("plugin.orphan"));
    Write(pendingPackages / "plugin.orphan-crashed/.tye-install-pending", "");
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE",
                     "plugin_catalog_replace", 1) == 0,
            "Could not enable recovery failure injection.");
    const auto recoveredInstall = installLocal();
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear recovery failure injection.");
    Require(!recoveredInstall.first &&
                recoveredInstall.second == "project.plugin_catalog_write_failed" &&
                !std::filesystem::exists(pendingPackages / ".tye-install-crashed") &&
                !std::filesystem::exists(pendingPackages / "plugin.orphan-crashed") &&
                std::filesystem::exists(
                    projectRoot / ".tye/Backups/Packages/.tye-install-crashed/plugin.json") &&
                std::filesystem::exists(
                    projectRoot / ".tye/Backups/Packages/plugin.orphan-crashed/plugin.json") &&
                std::distance(std::filesystem::directory_iterator(pendingPackages),
                              std::filesystem::directory_iterator{}) == 1,
            "Pending plugin packages were not preserved outside the active package directory.");
    Write(pendingPackages / "plugin.list-crashed/plugin.json",
          packageManifest("plugin.list"));
    Write(pendingPackages / "plugin.list-crashed/.tye-install-pending", "");
    std::vector<std::string> listedPlugins;
    project_abi::ProjectPluginSink pluginSink{};
    pluginSink.Context = &listedPlugins;
    pluginSink.AddPlugin = [](void* context,
                              const project_abi::ProjectPluginInfoView* view,
                              abi::ModuleError*) noexcept -> std::uint32_t {
        auto& ids = *static_cast<std::vector<std::string>*>(context);
        ids.emplace_back(view->Id.Data, view->Id.Size);
        return 1;
    };
    abi::ModuleError listError{};
    Require(pluginApi.ListInstalled(pluginApi.Context,
                {rootText.data(), rootText.size()}, &pluginSink, &listError) != 0 &&
                listedPlugins == std::vector<std::string>{"plugin.local"} &&
                std::filesystem::exists(
                    projectRoot / ".tye/Backups/Packages/plugin.list-crashed/plugin.json") &&
                !std::filesystem::exists(pendingPackages / "plugin.list-crashed"),
            "Listing installed plugins did not recover an unreferenced package.");
    Write(packageSource / "plugin.json", packageManifest("plugin.symlink"));
    std::filesystem::create_symlink(root / "module.json",
                                    packageSource / "Assets/outside");
    const auto unsafeInstall = installLocal();
    Require(!unsafeInstall.first &&
                unsafeInstall.second == "project.plugin_package_invalid" &&
                std::distance(std::filesystem::directory_iterator(
                                  pluginDirectory),
                              std::filesystem::directory_iterator{}) == 1,
            "A plugin package symlink was accepted or left a partial installation.");
    std::filesystem::remove_all(pluginDirectory);
    std::filesystem::remove(packageSource / "Assets/outside");
    const auto outsidePackages = root / "outside-packages";
    std::filesystem::create_directories(outsidePackages);
    std::filesystem::create_directories(pluginDirectory.parent_path());
    std::filesystem::create_directory_symlink(
        outsidePackages, pluginDirectory);
    const auto escapedDestination = installLocal();
    Require(!escapedDestination.first &&
                escapedDestination.second == "project.plugin_package_path_invalid" &&
                std::filesystem::is_empty(outsidePackages),
            "A symlinked plugin destination escaped the project root.");
    std::filesystem::remove_all(pluginDirectory);
    std::filesystem::remove(installedCatalog);
    std::filesystem::remove(projectRoot / "Modules/project_manager.manifest.json");
    std::filesystem::remove(projectRoot / "Modules");
    auto boundaryProject = Project("Session One");
    boundaryProject.resize(tye::JsonInputLimits{}.Bytes, ' ');
    Write(projectRoot / ".tye/project.json", boundaryProject);
    Require(api.OpenProject(
                api.Context, &request, &first, &firstSink, &error) != 0 &&
                api.OpenProject(
                    api.Context, &request, &second, &secondSink, &error) != 0 &&
                first.IsValid() && second.IsValid() &&
                first.Value != second.Value,
            "ProjectManager did not isolate two ABI sessions.");
    const auto blocked = modules.UnloadAtEpochBoundary(loaded.Value());
    Require(!blocked && modules.IsLoaded(loaded.Value()),
            "An active ProjectManager capability lease did not block unload.");

    Write(projectRoot / "Assets/character.mesh", "mesh");
    std::filesystem::create_directory_symlink(root, projectRoot / "outside");
    const auto listDirectory = [&](project_abi::ProjectSessionHandle session,
                                   std::string_view path,
                                   DirectoryCapture& capture,
                                   abi::ModuleError& directoryError) {
        project_abi::ProjectDirectorySink sink{
            sizeof(project_abi::ProjectDirectorySink), &capture,
            &CaptureDirectoryEntry};
        return workspaceApi.ListDirectory(workspaceApi.Context, session,
            {path.data(), path.size()}, &sink, &directoryError);
    };
    DirectoryCapture rootEntries;
    abi::ModuleError directoryError{};
    Require(listDirectory(first, {}, rootEntries, directoryError) != 0 &&
                rootEntries.Names == std::vector<std::string>{
                    ".tye", "Assets", "Source", "launch_profiles", "outside"} &&
                rootEntries.Kinds[4] == project_abi::ProjectEntryKind::Symlink,
            "ProjectManager did not return a sorted project-relative directory view.");
    DirectoryCapture assetEntries;
    Require(listDirectory(second, "Assets", assetEntries, directoryError) != 0 &&
                assetEntries.Names == std::vector<std::string>{"character.mesh"} &&
                assetEntries.Paths == std::vector<std::string>{"Assets/character.mesh"} &&
                assetEntries.Kinds[0] == project_abi::ProjectEntryKind::File,
            "ProjectManager could not browse an opened project's Assets directory.");
    for (const auto path : {"../", "outside", ".tye/project.json", "/", "///"}) {
        DirectoryCapture denied;
        abi::ModuleError deniedError{};
        Require(listDirectory(first, path, denied, deniedError) == 0 &&
                    denied.Names.empty() && deniedError.Code[0] != '\0' &&
                    deniedError.Message[0] != '\0',
                "ProjectManager allowed an invalid directory traversal.");
    }
    DirectoryCapture rejected;
    rejected.Reject = true;
    Require(listDirectory(first, {}, rejected, directoryError) == 0,
            "ProjectManager ignored a directory sink rejection.");

    const auto markerManifest = projectRoot / "Source/Components.manifest.json";
    const std::string emptyCatalog = "{\"format\":1,\"components\":[]}\n";
    Write(markerManifest, emptyCatalog);
    Write(projectRoot / "Source/Components.schema.lock.json", emptyCatalog);
    const auto contents = [](const std::filesystem::path& path) {
        std::ifstream stream(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    const auto createMarker = [&](std::string_view name,
        std::string_view manifestPath = "Source/Components.manifest.json",
        project_abi::ProjectMarkerKind kind = project_abi::ProjectMarkerKind::Marker,
        project_abi::ProjectSessionHandle session = {}) {
        project_abi::ProjectMarkerDeclaration declaration{};
        declaration.Manifest = {manifestPath.data(), manifestPath.size()};
        declaration.Name = {name.data(), name.size()};
        declaration.Kind = kind;
        abi::ModuleError markerError{};
        const auto result = workspaceApi.CreateMarkerDeclaration(workspaceApi.Context,
            session.IsValid() ? session : first, &declaration, &markerError);
        return std::pair{result, std::string(markerError.Code)};
    };
    for (const auto stage : {"marker_header", "marker_write", "marker_replace"}) {
        ::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", stage, 1);
        const auto failed = createMarker("RollbackMarker");
        ::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
        Require(!failed.first && failed.second == "project.marker_write_failed" &&
                contents(markerManifest) == emptyCatalog &&
                !std::filesystem::exists(projectRoot / "Source/Data/Markers/RollbackMarker.hpp"),
                "Marker creation failure left a partial declaration or changed the manifest.");
    }
    Require(createMarker("PlayerMarker").first != 0,
            "ProjectManager could not create a compiled marker declaration.");
    const auto declarationText = contents(projectRoot / "Source/Data/Markers/PlayerMarker.hpp");
    const auto createdCatalog = contents(markerManifest);
    Require(declarationText.find("namespace tye::project_components") != std::string::npos &&
            declarationText.find("struct PlayerMarker {};") != std::string::npos &&
            createdCatalog.find("test.sessions.component.PlayerMarker") != std::string::npos &&
            createdCatalog.find("tye::project_components::PlayerMarker") != std::string::npos &&
            createdCatalog.find("Data/Markers/PlayerMarker.hpp") != std::string::npos &&
            createdCatalog.find("\"kind\":\"marker\"") != std::string::npos &&
            contents(projectRoot / "Source/Components.schema.lock.json") == emptyCatalog,
            "Declaration, compiled identity and schema workflow do not agree.");
    Require(createMarker("PlayerMarker").second == "project.marker_duplicate" &&
            contents(markerManifest) == createdCatalog &&
            contents(projectRoot / "Source/Data/Markers/PlayerMarker.hpp") == declarationText,
            "Duplicate creation overwrote the source type.");
    for (const auto name : {"class", "1Player", "Bad/Name", "Bad__Name", "Bad\nName"})
        Require(createMarker(name).second == "project.marker_name_invalid" &&
                contents(markerManifest) == createdCatalog,
                "Invalid C++ marker name changed project source.");
    Write(projectRoot / "Source/Data/Markers/Occupied.hpp", "user-owned source\n");
    Require(!createMarker("Occupied").first &&
            contents(projectRoot / "Source/Data/Markers/Occupied.hpp") == "user-owned source\n" &&
            contents(markerManifest) == createdCatalog,
            "Marker authoring overwrote an existing header.");
    Require(!createMarker("Escaped", "../Components.manifest.json").first &&
            !createMarker("Stale", "Source/Components.manifest.json",
                project_abi::ProjectMarkerKind::Marker, {999999}).first,
            "Marker authoring accepted an unowned path or stale session.");
    Write(projectRoot / "Other/Components.manifest.json", emptyCatalog);
    std::filesystem::create_directory_symlink(root, projectRoot / "Other/Data");
    Require(!createMarker("Redirected", "Other/Components.manifest.json").first &&
            contents(projectRoot / "Other/Components.manifest.json") == emptyCatalog,
            "Marker authoring followed a redirected source directory.");
    Require(createMarker("SolidLayer", "Source/Components.manifest.json",
                project_abi::ProjectMarkerKind::Layer).first &&
            contents(markerManifest).find("\"kind\":\"layer\"") != std::string::npos,
            "Layer authoring did not use the same compiled catalog.");

    Write(projectRoot / "src/gameplay.cpp", "int Gameplay() { return 1; }\n");
    Write(projectRoot / "build.json", R"({"schemaVersion":1,
      "target":"shared_library","sources":["src/gameplay.cpp"],
      "includeRoots":[],"output":"gameplay.dylib"})");
    const auto prepareBuild = [&](project_abi::ProjectSessionHandle session,
                                  BuildCapture& capture) {
        auto sink = project_abi::ProjectBuildPlanSink{
            sizeof(project_abi::ProjectBuildPlanSink), &capture,
            &CaptureBuildDirectory, &CaptureBuildArtifact, &AcceptOne, &AcceptOne};
        project_abi::ProjectBuildRequest buildRequest;
        project_abi::ProjectBuildHandle handle;
        abi::ModuleError buildError{};
        Require(buildApi.PrepareBuild(buildApi.Context, session, &buildRequest,
                    &handle, &sink, &buildError) != 0 && handle.IsValid(),
                "Could not prepare a project build.");
        return handle;
    };
    const auto cancelBuild = [&](project_abi::ProjectBuildHandle handle) {
        abi::ModuleError buildError{};
        Require(buildApi.CancelBuild(buildApi.Context, handle, &buildError) != 0 &&
                    buildApi.ReleaseBuild(buildApi.Context, handle, &buildError) != 0,
                "Could not cancel and release a prepared project build.");
    };

    project_abi::ProjectSettingsView settings;
    abi::ModuleError settingsError{};
    Require(settingsApi.Read(settingsApi.Context, first, &settings,
                             &settingsError) != 0 &&
                settings.RetainHistory == 0 && settings.Revision != 0,
            "Projects without a history setting must default to cleanup.");
    project_abi::ProjectSettingsWriteStatus writeStatus{};
    Require(settingsApi.SetRetainHistory(settingsApi.Context, first,
                settings.Revision, 1, &writeStatus, &settingsError) != 0 &&
                writeStatus == project_abi::ProjectSettingsWriteStatus::Committed &&
                settingsApi.Read(settingsApi.Context, second, &settings, &settingsError) != 0 &&
                settings.RetainHistory == 1,
            "An explicit history setting was not honored.");
    const auto originalRevision = settings.Revision;
    Require(settingsApi.SetRetainHistory(settingsApi.Context, first,
                originalRevision, 0, &writeStatus, &settingsError) != 0 &&
                writeStatus == project_abi::ProjectSettingsWriteStatus::Committed,
            "Could not persist the project history setting.");
    Require(settingsApi.Read(settingsApi.Context, second, &settings,
                             &settingsError) != 0 &&
                settings.RetainHistory == 0 &&
                settings.Revision != originalRevision,
            "The history setting did not persist across project sessions.");
    Require(settingsApi.SetRetainHistory(settingsApi.Context, first,
                originalRevision, 1, &writeStatus, &settingsError) != 0 &&
                writeStatus == project_abi::ProjectSettingsWriteStatus::Stale,
            "A stale settings edit overwrote a newer project manifest.");
    const auto disabledRevision = settings.Revision;
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "settings_replace", 1) == 0,
            "Could not enable project settings publication failure injection.");
    Require(settingsApi.SetRetainHistory(settingsApi.Context, first,
                disabledRevision, 1, &writeStatus, &settingsError) != 0 &&
                writeStatus == project_abi::ProjectSettingsWriteStatus::RetryableFailure,
            "A failed settings publication was not retryable.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear project settings publication failure injection.");
    Require(settingsApi.Read(settingsApi.Context, first, &settings,
                             &settingsError) != 0 &&
                settings.RetainHistory == 0 && settings.Revision == disabledRevision,
            "A failed settings publication changed the project manifest.");
    Require(settingsApi.SetRetainHistory(settingsApi.Context, first,
                disabledRevision, 0, &writeStatus, &settingsError) != 0 &&
                writeStatus == project_abi::ProjectSettingsWriteStatus::Committed &&
                settingsApi.Read(settingsApi.Context, first, &settings,
                                 &settingsError) != 0 &&
                settings.Revision == disabledRevision,
            "A no-op settings update rewrote the project manifest.");
    SinkCapture settingsOpenCapture;
    {
        const auto before=contents(projectRoot/".tye/project.json");
        auto values=settings;std::strcpy(values.Name,"模型实验 🚀");
        Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE","settings_replace",1)==0,"inject named settings publication failure");
        Require(settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && writeStatus==project_abi::ProjectSettingsWriteStatus::RetryableFailure && contents(projectRoot/".tye/project.json")==before,"named settings failure changed the original manifest");
        Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE")==0,"clear named settings publication failure");
        Require(settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && writeStatus==project_abi::ProjectSettingsWriteStatus::Committed && settingsApi.Read(settingsApi.Context,second,&settings,&settingsError) && std::string_view(settings.Name)=="模型实验 🚀" && settings.RetainHistory==0 && settings.Revision!=values.Revision,"named settings did not retry or persist across sessions");
        const auto saved=contents(projectRoot/".tye/project.json");
        Require(settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && writeStatus==project_abi::ProjectSettingsWriteStatus::Stale && contents(projectRoot/".tye/project.json")==saved,"stale named settings overwrote a newer manifest");
        values=settings;values.Name[0]=char(0xc0);values.Name[1]=char(0x80);values.Name[2]=0;
        Require(!settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && contents(projectRoot/".tye/project.json")==saved,"named settings accepted malformed UTF-8");
        values=settings;std::strcpy(values.Name,"\xc2\x85");Require(!settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && contents(projectRoot/".tye/project.json")==saved,"named settings accepted a Unicode control character");
        values=settings;std::memset(values.Name,'x',sizeof(values.Name));Require(!settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError),"named settings read an unterminated bounded name");
        values=settings;values.StructSize=4;Require(!settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError),"named settings accepted an incomplete value record");
        values=settings;Require(settingsApi.Write(settingsApi.Context,first,&values,&writeStatus,&settingsError) && writeStatus==project_abi::ProjectSettingsWriteStatus::Committed && contents(projectRoot/".tye/project.json")==saved,"no-op named settings rewrote the original manifest");
    }
    auto settingsOpenSink = MakeSink(settingsOpenCapture);
    project_abi::ProjectSessionHandle settingsSession;
    Require(api.OpenProject(api.Context, &request, &settingsSession,
                &settingsOpenSink, &settingsError) != 0 &&
                api.CloseProject(api.Context, settingsSession, &settingsError) != 0,
            "A project with retainHistory disabled could not reopen.");

    BuildCapture cancelledCandidate;
    const auto cancelled = prepareBuild(first, cancelledCandidate);
    Write(std::filesystem::path(cancelledCandidate.Directory) / "partial.o", "partial");
    Write(std::filesystem::path(cancelledCandidate.Directory) / "nested/partial.o",
          "partial");
    abi::ModuleError buildError{};
    Require(buildApi.CancelBuild(buildApi.Context, cancelled, &buildError) != 0,
            "Could not cancel the prepared build candidate.");
    const auto heldCandidate = cancelledCandidate.Directory + ".held";
    const auto guardDirectory = projectRoot / "outside-build-candidate";
    Write(guardDirectory / "guard.txt", "keep");
    std::filesystem::create_directory_symlink(
        guardDirectory, std::filesystem::path(cancelledCandidate.Directory) /
            "external-link");
    std::filesystem::rename(cancelledCandidate.Directory, heldCandidate);
    std::filesystem::create_directory_symlink(
        guardDirectory, cancelledCandidate.Directory);
    Require(buildApi.ReleaseBuild(buildApi.Context, cancelled, &buildError) == 0 &&
                std::filesystem::exists(guardDirectory / "guard.txt"),
            "A replaced candidate path was accepted for cleanup.");
    std::filesystem::remove(cancelledCandidate.Directory);
    std::filesystem::rename(heldCandidate, cancelledCandidate.Directory);
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "build_cleanup", 1) == 0,
            "Could not enable build cleanup failure injection.");
    Require(buildApi.ReleaseBuild(buildApi.Context, cancelled, &buildError) == 0 &&
                std::filesystem::exists(cancelledCandidate.Directory),
            "A failed candidate cleanup discarded its retryable build handle.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear build cleanup failure injection.");
    Require(buildApi.ReleaseBuild(buildApi.Context, cancelled, &buildError) != 0 &&
                !std::filesystem::exists(cancelledCandidate.Directory) &&
                std::filesystem::exists(guardDirectory / "guard.txt"),
            "A cancelled candidate was not cleaned after release retry.");

    BuildCapture failedCandidate;
    const auto failed = prepareBuild(first, failedCandidate);
    Write(std::filesystem::path(failedCandidate.Directory) / "partial.o", "partial");
    Require(buildApi.MarkBuildRunning(buildApi.Context, failed, &buildError) != 0,
            "Could not mark the failing build as running.");
    project_abi::ProjectBuildCompletionReport failedReport;
    failedReport.Completion = project_abi::ProjectBuildCompletion::Failed;
    failedReport.HasExitCode = 1;
    failedReport.ExitCode = 1;
    Require(buildApi.ReportBuildResult(buildApi.Context, failed,
                &failedReport, &buildError) != 0 &&
                buildApi.ReleaseBuild(buildApi.Context, failed, &buildError) != 0 &&
                !std::filesystem::exists(failedCandidate.Directory),
            "A completed failed build candidate was not cleaned.");

    BuildCapture succeededCandidate;
    const auto succeeded = prepareBuild(first, succeededCandidate);
    Write(succeededCandidate.Artifact, "compiled artifact");
    Require(buildApi.MarkBuildRunning(buildApi.Context, succeeded, &buildError) != 0,
            "Could not mark the successful build as running.");
    project_abi::ProjectBuildCompletionReport succeededReport;
    succeededReport.Completion = project_abi::ProjectBuildCompletion::Succeeded;
    succeededReport.HasExitCode = 1;
    succeededReport.ExitCode = 0;
    Require(buildApi.ReportBuildResult(buildApi.Context, succeeded,
                &succeededReport, &buildError) != 0 &&
                buildApi.ReleaseBuild(buildApi.Context, succeeded, &buildError) != 0 &&
                std::filesystem::exists(succeededCandidate.Artifact),
            "History cleanup removed a successful active artifact.");

    auto invalidSetting = Project("Invalid setting");
    invalidSetting.insert(invalidSetting.size() - 1, ",\"retainHistory\":1");
    Write(projectRoot / ".tye/project.json", invalidSetting);
    Require(settingsApi.Read(settingsApi.Context, first, &settings,
                             &settingsError) == 0,
            "ProjectManager accepted a non-boolean history setting.");
    Write(projectRoot / ".tye/project.json", Project("Session One"));

    Write(projectRoot / ".tye/project.json", Project("Cache candidate", "CustomCache"));
    SinkCapture cacheCapture;
    const auto cacheCandidate = Refresh(api, first, cacheCapture);
    Require(cacheCandidate.Kind == project_abi::ProjectRefreshKind::CandidateReady,
            "Changing cacheRoot did not produce a refresh candidate.");
    BuildCapture beforeCommit;
    cancelBuild(prepareBuild(first, beforeCommit));
    Require(std::filesystem::path(beforeCommit.Directory).parent_path() ==
                std::filesystem::canonical(projectRoot) / ".tye/Cache/build-candidates" &&
                !std::filesystem::exists(beforeCommit.Directory),
            "Default cleanup must use the active cache root until the new root commits.");
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "commit", 1) == 0,
            "Could not enable ProjectManager commit failure injection.");
    Require(Commit(api, first, cacheCandidate.Candidate).Status ==
                project_abi::ProjectCommitStatus::RetryableFailure,
            "The injected cacheRoot commit failure was not retryable.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear ProjectManager commit failure injection.");
    BuildCapture afterFailedCommit;
    cancelBuild(prepareBuild(first, afterFailedCommit));
    Require(std::filesystem::path(afterFailedCommit.Directory).parent_path() ==
                std::filesystem::canonical(projectRoot) / ".tye/Cache/build-candidates",
            "A failed cacheRoot commit changed the active build directory.");
    Require(Commit(api, first, cacheCandidate.Candidate).Status ==
                project_abi::ProjectCommitStatus::Committed,
            "The cacheRoot refresh did not commit.");
    BuildCapture afterCommit;
    cancelBuild(prepareBuild(first, afterCommit));
    Require(std::filesystem::path(afterCommit.Directory).parent_path() ==
                std::filesystem::canonical(projectRoot) / "CustomCache/build-candidates",
            "A committed cacheRoot did not move the build directory.");

    Write(projectRoot / ".tye/project.json", Project("Candidate One"));
    SinkCapture firstRefreshCapture;
    SinkCapture secondRefreshCapture;
    const auto firstCandidate = Refresh(api, first, firstRefreshCapture);
    const auto secondCandidate = Refresh(api, second, secondRefreshCapture);
    Require(
        firstCandidate.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
            secondCandidate.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
            firstCandidate.Candidate.IsValid() &&
            secondCandidate.Candidate.IsValid() &&
            firstCandidate.CandidateFingerprint != 0 &&
            secondCandidate.CandidateFingerprint != 0 &&
            firstCandidate.Candidate.Value != secondCandidate.Candidate.Value &&
            firstCandidate.CandidateFingerprint !=
                secondCandidate.CandidateFingerprint &&
            firstRefreshCapture.Name == "Candidate One" &&
            secondRefreshCapture.Name == "Candidate One",
        "Independent Sessions did not prepare independent candidates.");
    Write(projectRoot / ".tye/project.json", Project("Candidate Two"));
    Require(
        Commit(api, first, firstCandidate.Candidate).Status ==
                project_abi::ProjectCommitStatus::Stale &&
            Commit(api, second, secondCandidate.Candidate).Status ==
                project_abi::ProjectCommitStatus::Stale,
        "An atomic commit did not stale candidates after their inputs changed.");
    SinkCapture replacementCapture;
    const auto replacement = Refresh(api, first, replacementCapture);
    Require(replacement.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
                replacement.Candidate.IsValid(),
            "A stale candidate was not superseded by the latest valid plan.");

    Write(projectRoot / ".tye/project.json", "{\"schemaVersion\":1}");
    SinkCapture invalidCapture;
    static_cast<void>(Refresh(api, first, invalidCapture, false));
    Require(
        Commit(api, first, replacement.Candidate).Status ==
            project_abi::ProjectCommitStatus::Stale,
        "A failed newer observation left an older candidate publishable.");
    SinkCapture repeatedInvalidCapture;
    const auto repeatedInvalid = Refresh(api, first, repeatedInvalidCapture);
    Require(repeatedInvalid.Kind == project_abi::ProjectRefreshKind::Unchanged &&
                repeatedInvalidCapture.Plans == 0,
            "The same invalid file generation was reparsed.");

    Write(projectRoot / ".tye/project.json", Project("Committed"));
    SinkCapture committedCapture;
    const auto committed = Refresh(api, first, committedCapture);
    Require(committed.Kind == project_abi::ProjectRefreshKind::CandidateReady,
            "A corrected file did not produce a candidate.");
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "commit", 1) == 0,
            "Could not enable ProjectManager commit failure injection.");
    const auto retryable = Commit(api, first, committed.Candidate);
    Require(retryable.Status ==
                project_abi::ProjectCommitStatus::RetryableFailure &&
                retryable.CommittedGeneration == 0 &&
                !retryable.Candidate.IsValid() &&
                retryable.CandidateFingerprint == 0,
            "A retryable commit failure reported an identity as committed.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear ProjectManager commit failure injection.");
    const auto commit = Commit(api, first, committed.Candidate);
    Require(commit.Status == project_abi::ProjectCommitStatus::Committed &&
                commit.CommittedGeneration == committed.ObservedGeneration &&
                commit.Candidate.Value == committed.Candidate.Value &&
                commit.CandidateFingerprint == committed.CandidateFingerprint,
            "ProjectManager did not return the exact committed identity.");
    Require(
        Commit(api, first, committed.Candidate).Status ==
            project_abi::ProjectCommitStatus::Stale,
        "A committed candidate remained reusable.");
    Require(api.CloseProject(api.Context, first, &error) != 0,
            "ProjectManager did not return structured close success.");
    DirectoryCapture closedEntries;
    Require(listDirectory(first, {}, closedEntries, directoryError) == 0 &&
                closedEntries.Names.empty(),
            "A closed project session still exposed its directory tree.");

    SinkCapture survivingCapture;
    const auto surviving = Refresh(api, second, survivingCapture);
    Require(surviving.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
                survivingCapture.Name == "Committed",
            "Closing one ABI Session disturbed the other Session.");
    api.CancelRefresh(api.Context, second, surviving.Candidate);
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "close", 1) == 0,
            "Could not enable ProjectManager close failure injection.");
    Require(api.CloseProject(api.Context, second, &error) == 0,
            "ProjectManager ignored an injected close failure.");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "Could not clear ProjectManager close failure injection.");
    SinkCapture afterFailedCloseCapture;
    Require(
        Refresh(api, second, afterFailedCloseCapture).Kind ==
            project_abi::ProjectRefreshKind::Unchanged,
        "A failed close discarded the live ProjectManager session.");
    Require(api.CloseProject(api.Context, second, &error) != 0,
            "ProjectManager close did not recover after a retryable failure.");

    buildCapability.Value() = {};
    settingsCapability.Value() = {};
    workspaceCapability.Value() = {};
    editCapability.Value() = {};
    pluginCapability.Value() = {};
    sourceCapability.Value() = {};
    capability.Value() = {};
    Require(modules.UnloadAtEpochBoundary(loaded.Value()) &&
                !modules.IsLoaded(loaded.Value()),
            "ProjectManager did not unload after Sessions and lease closed.");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    return 0;
}

}  // namespace

int main(int argumentCount, char** arguments) {
    try {
        if (argumentCount != 2) {
            throw std::runtime_error("Expected the ProjectManager library path.");
        }
        return Run(arguments[1]);
    } catch (const std::exception& exception) {
        std::cerr << "project manager session test failed: "
                  << exception.what() << '\n';
        return 1;
    }
}

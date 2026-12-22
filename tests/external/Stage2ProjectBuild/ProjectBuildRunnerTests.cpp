#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include <Bootstrapper/default/service/ProjectBuildRunner.hpp>
#include <Bootstrapper/default/service/EngineLaunch.hpp>
#include <Bootstrapper/default/service/ProjectWorldBuild.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessServiceTestHooks.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include "../../fixtures/ExplicitResourceTestBudget.hpp"

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << content;
    Require(static_cast<bool>(output), "Could not write a project fixture.");
}

tye::service::ProjectBuildSnapshot WaitBuild(
    tye::service::ProjectBuildRunner& runner,
    tye::project::abi::ProjectBuildHandle handle) {
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = runner.Poll(handle);
        if (!result) {
            throw std::runtime_error("Build polling failed: " +
                std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message()));
        }
        if (result.Value().Phase ==
                tye::project::abi::ProjectBuildPhase::Succeeded ||
            result.Value().Phase ==
                tye::project::abi::ProjectBuildPhase::Failed ||
            result.Value().Phase ==
                tye::project::abi::ProjectBuildPhase::Cancelled) {
            return std::move(result).Value();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("Build polling timed out.");
}

void CheckWorldBuildHistory(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    using History = tye::service::WorldBuildHistory;
    using Action = History::Action;
    Write(root / ".tye/Settings/WorldBuild.json",
        R"({"schemaVersion":1,"description":"build.json","module":"game","sourceRoot":"Source"})");
    const std::string description = R"({"target":"cmake_library","publishTo":"game.dylib","cmakeTarget":"game"})";
    Write(root / "build.json", description);
    Write(root / "CMakeLists.txt", "include(cmake/Game.cmake)");
    Write(root / "cmake/Game.cmake", "add_compile_definitions(VALUE=1)");
    const auto source = root / "Source/game.cpp";
    Write(source, "X");
    Write(root / "game.dylib", "X");
    auto settings = tye::service::ProjectWorldBuild::Read(fs::canonical(root));
    Require(settings && settings.Value(), "Cannot read World build settings.");
    const auto& config = *settings.Value();
    const auto stamp = fs::last_write_time(config.PublishedLibrary);
    fs::last_write_time(source, stamp - std::chrono::seconds(2));
    const auto observe = [&] {
        auto inputs = tye::service::ObserveWorldBuildInputs(config);
        Require(static_cast<bool>(inputs), "Cannot inspect World build inputs.");
        return inputs.Value();
    };
    History history;
    const auto focus = [&] { return history.OnFocus(config.PublishedLibrary, stamp, observe()); };
    Require(focus() == Action::Skip, "Initial focus rebuilt a current library.");
    Write(root / ".project-build/CMakeFiles/generated.cmake", "generated");
    Require(focus() == Action::Skip, "Generated build files triggered a rebuild loop.");
    Write(root / "build.json", R"({"target":"cmake_library","publishTo":"game.dylib","cmakeTarget":"other"})");
    Require(focus() == Action::Build, "A change to the build description was missed.");
    Write(root / "build.json", description);
    Write(root / "CMakeLists.txt", "include(cmake/Game.cmake)\nadd_compile_definitions(DEBUG)");
    Require(focus() == Action::Build, "A root CMake change was missed.");
    Write(root / "CMakeLists.txt", "include(cmake/Game.cmake)");
    Write(root / "cmake/Game.cmake", "add_compile_definitions(VALUE=2)");
    Require(focus() == Action::Build, "An included CMake change was missed.");
    Write(root / "cmake/Game.cmake", "add_compile_definitions(VALUE=1)");
    Write(root / "Source/data.inc", "#define DATA 2");
    Require(focus() == Action::Build, "A new .inc input was missed.");
    fs::remove(root / "Source/data.inc");
    Require(focus() == Action::Skip, "Restoring build inputs should restore the baseline.");
    Write(source, "Y");
    fs::last_write_time(source, stamp + std::chrono::seconds(2));
    Require(focus() == Action::Build && focus() == Action::Build,
        "An unconfirmed build suppressed a retry.");
    Write(config.PublishedLibrary, "Y");
    fs::last_write_time(config.PublishedLibrary, stamp);
    history = {config.PublishedLibrary, stamp, observe().Digest, true};
    Require(focus() == Action::Adopt, "A sibling World must reuse the published image.");
    Write(source, "X");
    fs::last_write_time(source, stamp - std::chrono::seconds(2));
    Require(focus() == Action::Build, "Restoring the first World's inputs reused the sibling's image.");
}

#if defined(__APPLE__)
bool WaitForFile(const std::filesystem::path& file) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (std::filesystem::exists(file)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

int RunLeaseChild(const std::filesystem::path& host, const std::filesystem::path& store, int fd) {
    if (!WaitForFile(store / "parent-released")) return 3;
    {
        auto lease = tye::service::SharedEngineRelease::Open(store, host, fd);
        if (!lease || lease.Value()->Host() != host || ::fcntl(fd, F_GETFD) != -1 ||
            ::fcntl(lease.Value()->Descriptor(), F_GETFD) == -1) return 4;
    }
    Write(store / "child-released", "");
    return 0;
}

void CheckEngineRestart(const std::filesystem::path& store, const std::filesystem::path& executable) {
    namespace fs = std::filesystem;
    using Release = tye::service::SharedEngineRelease;
    const std::string oldId(64, 'a'), nextId(64, 'b');
    Write(store / ".lock", "");
    for (const auto& id : {oldId, nextId}) {
        Write(store / "leases" / (id + ".lock"), "");
        Write(store / id / "release-id", id + "\n");
        fs::create_directories(store / id / "modules");
        fs::create_directories(store / id / "bin");
        fs::copy_file(executable, store / id / "bin/tye_host");
    }
    Write(store / "current", oldId + "\n");
    tye::bootstrap::ProcessService processes;
    int closed = -1;
    {
        auto lease = Release::Open(store);
        Require(static_cast<bool>(lease), "Could not open the original release.");
        closed = lease.Value()->Descriptor();
        Write(store / "current", nextId + "\n");
        Require(!Release::Open(store, {}, closed) && ::fcntl(closed, F_GETFD) >= 0,
            "Opening a different release consumed the original lease.");
        tye::bootstrap::ProcessLaunchRequest child;
        child.Executable = lease.Value()->Host();
        child.Arguments = {"--engine-lease-fd", "9999", "--lease-child", store.string()};
        tye::service::AttachEngineLease(child, *lease.Value());
        Require(static_cast<bool>(processes.LaunchDetached(std::move(child))),
            "Could not launch the replacement Host.");
    }
    Require(fs::exists(store / oldId), "Parent collected the replacement Host's release.");
    Write(store / "parent-released", "");
    Require(WaitForFile(store / "child-released") && !fs::exists(store / oldId) &&
            fs::exists(store / nextId), "Restart failed to transfer or retire the engine lease.");
    Require(!Release::Open(store, {}, closed), "A stale descriptor was reused as the new lock.");
    tye::bootstrap::ProcessLaunchRequest invalid;
    invalid.Executable = "/usr/bin/true";
    invalid.InheritedDescriptor = closed;
    auto rejected = processes.LaunchDetached(std::move(invalid));
    Require(!rejected && rejected.GetError().Code() == "bootstrap.process.descriptor_invalid",
        "Detached launch accepted a closed descriptor.");
}
#endif

void Run(const std::filesystem::path& projectManagerLibrary, const std::filesystem::path& executable) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-stage2-runner-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "Assets");
    CheckWorldBuildHistory(root / "world-build");
#if defined(__APPLE__)
    CheckEngineRestart(std::filesystem::canonical(root) / "store", executable);
#endif
    Write(root / ".tye/project.json", R"({"schemaVersion":1,"id":"stage2.runner",
        "name":"Build Runner","retainHistory":true,"defaultLaunchProfile":"launch_profiles/default.json"})");
    Write(root / "launch_profiles/default.json", R"({
        "schemaVersion":3,"id":"default",
        "resources":{"assetRoot":"Assets","updates":{"watch":false,
        "pollMilliseconds":1,"maxPendingMiB":8,"maxPendingMiBPerSource":4,
        "maxConcurrentPrepares":1,"dirtyPolicy":"reject"},
        "dataCatalogs":[],"importers":[],"representations":[]},
        "modules":[],"staticInstall":[],"worlds":[]})");
    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp"],"includeRoots":[],
        "output":"gameplay.dylib"})");
    Write(root / "src/gameplay.cpp",
        "extern \"C\" int Stage2Gameplay() { return 7; }\n");

    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    tye::ModuleManager modules(events, tye::test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    const auto manifest = std::filesystem::path(
        projectManagerLibrary.string() + ".manifest.json");
    tye::service::ProjectSession project;
    auto opened = project.Open(
        {manifest, root, {}, {}, std::chrono::milliseconds(250)}, modules);
    if (!opened) {
        throw std::runtime_error("Could not open build project: " +
            std::string(opened.GetError().Code()) + ": " + std::string(opened.GetError().Message()));
    }
    auto settings = project.ReadSettings();
    Require(static_cast<bool>(settings) && settings.Value().RetainHistory == 1,
        "The Host could not read the configured project history setting.");
    const auto settingsRevision = settings.Value().Revision;
    auto disabledHistory = project.SetRetainHistory(settingsRevision, false);
    Require(static_cast<bool>(disabledHistory) &&
        disabledHistory.Value() ==
            tye::project::abi::ProjectSettingsWriteStatus::Committed,
        "The Host could not persist the project history setting.");
    settings = project.ReadSettings();
    Require(static_cast<bool>(settings) && settings.Value().RetainHistory == 0,
        "The Host did not read back the updated history setting.");
    auto staleHistory = project.SetRetainHistory(settingsRevision, true);
    Require(static_cast<bool>(staleHistory) &&
        staleHistory.Value() ==
            tye::project::abi::ProjectSettingsWriteStatus::Stale,
        "The Host did not surface a project settings conflict.");
    tye::bootstrap::ProcessService processes;
    {
        tye::service::ProjectBuildRunner failedStart(project, processes,
            {root / "missing-compiler", {}});
        Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "build_cleanup", 1) == 0,
            "Could not inject a candidate cleanup failure.");
        auto rejected = failedStart.Start("build.json");
        auto stillBlocked = failedStart.Close();
        ::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
        Require(!rejected && rejected.GetError().Code() == "project.build_cleanup_failed" &&
                    !stillBlocked && static_cast<bool>(failedStart.Close()),
            "A failed start must retain its candidate until cleanup can be retried.");
    }
    auto restoredHistory = project.SetRetainHistory(
        settings.Value().Revision, true);
    Require(static_cast<bool>(restoredHistory) &&
        restoredHistory.Value() ==
            tye::project::abi::ProjectSettingsWriteStatus::Committed,
        "The Host could not restore history retention for the build test.");
    {
        tye::service::ProjectBuildRunner invalidPlan(project, processes,
            {"/usr/bin/clang++", {root / "missing-sdk"}});
        auto rejected = invalidPlan.Start();
        Require(!rejected &&
            rejected.GetError().Code() == "project.build_host_include_invalid",
            "Invalid Host include root did not fail before process launch.");
    }
    {
        tye::service::ProjectBuildRunner invalidCompiler(project, processes,
            {root / "missing-compiler", {}});
        auto rejected = invalidCompiler.Start();
        Require(!rejected &&
            rejected.GetError().Code() != "project.build_active" &&
            rejected.GetError().Code() != "project.build_cleanup_failed",
            "Failed compiler launch left a live build request.");
    }
    tye::service::ProjectBuildRunner runner(project, processes,
        {"/usr/bin/clang++", {}});

    auto first = runner.Start();
    Require(static_cast<bool>(first), "Could not start successful build.");
    auto firstStatus = WaitBuild(runner, first.Value());
    Require(firstStatus.Phase == tye::project::abi::ProjectBuildPhase::Succeeded &&
        firstStatus.ExitCode == 0 &&
        firstStatus.ActiveArtifactGeneration == 1 &&
        std::filesystem::is_regular_file(firstStatus.ActiveArtifact),
        "Real compiler success did not publish a candidate.");
    const auto activeArtifact = firstStatus.ActiveArtifact;
    Require(static_cast<bool>(project.ReleaseBuild(first.Value())),
        "Could not release successful build.");

    Write(root / "src/gameplay.cpp", "int broken = ;\n");
    auto failed = runner.Start();
    Require(static_cast<bool>(failed), "Could not start failing build.");
    auto failedStatus = WaitBuild(runner, failed.Value());
    Require(failedStatus.Phase == tye::project::abi::ProjectBuildPhase::Failed &&
        failedStatus.ExitCode.has_value() && *failedStatus.ExitCode != 0 &&
        failedStatus.ActiveArtifactGeneration == 1 &&
        failedStatus.ActiveArtifact == activeArtifact &&
        failedStatus.DiagnosticMessage.find("error:") != std::string::npos,
        "Compiler failure erased the last active artifact or diagnostics.");
    Require(static_cast<bool>(project.ReleaseBuild(failed.Value())),
        "Could not release failed build.");

    Write(root / "src/gameplay.cpp",
        "extern \"C\" int Stage2Gameplay() { return 9; }\n");
    auto cancelling = runner.Start();
    Require(static_cast<bool>(cancelling), "Could not start cancellable build.");
    auto prematureClose = project.Close();
    Require(!prematureClose &&
        prematureClose.GetError().Code() == "project.build_active",
        "Project session closed while its compiler was active.");
    auto cancelled = runner.Cancel(cancelling.Value());
    Require(static_cast<bool>(cancelled) &&
        cancelled.Value().Phase ==
            tye::project::abi::ProjectBuildPhase::Cancelled &&
        cancelled.Value().ActiveArtifact == activeArtifact,
        "Cancellation did not preserve the old artifact.");
    Require(static_cast<bool>(project.ReleaseBuild(cancelling.Value())),
        "Could not release cancelled build.");
    Require(static_cast<bool>(runner.Close()), "Could not close build runner.");

    const auto blockingCompiler = root / "blocking-compiler";
    const auto compilerReady = root / "blocking-compiler.ready";
    Write(blockingCompiler,
        "#!/bin/sh\ntrap '' TERM\n: > \"" + compilerReady.string() +
        "\"\nwhile :; do /bin/sleep 1; done\n");
    std::filesystem::permissions(blockingCompiler,
        std::filesystem::perms::owner_exec,
        std::filesystem::perm_options::add);
    tye::service::ProjectBuildRunner blockedRunner(project, processes,
        {blockingCompiler, {}});
    auto blocked = blockedRunner.Start();
    Require(static_cast<bool>(blocked), "Could not start blocking compiler.");
    const auto readyDeadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(2);
    while (!std::filesystem::exists(compilerReady) &&
           std::chrono::steady_clock::now() < readyDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(std::filesystem::exists(compilerReady),
        "Blocking compiler did not enter its live process interval.");
    tye::bootstrap::process_service_test::SetManagedReapingPaused(true);
    const auto closeStarted = std::chrono::steady_clock::now();
    auto pending = blockedRunner.Close();
    const auto closeElapsed = std::chrono::steady_clock::now() - closeStarted;
    auto stillOpen = project.Close();
    tye::bootstrap::process_service_test::SetManagedReapingPaused(false);
    auto completed = blockedRunner.Close();
    Require(!pending &&
        pending.GetError().Code() == "bootstrap.process.kill_reap_timeout" &&
        closeElapsed >= std::chrono::milliseconds(2900) &&
        closeElapsed < std::chrono::seconds(5),
        "Build close did not report a bounded child-reap timeout.");
    Require(!stillOpen && stillOpen.GetError().Code() == "project.build_active",
        "Project DSO retired while its compiler completion was pending.");
    Require(static_cast<bool>(completed),
        "Timed-out compiler could not be completed after late reap.");
    auto blockedStatus = project.QueryBuild(blocked.Value());
    Require(blockedStatus && blockedStatus.Value().Phase ==
        tye::project::abi::ProjectBuildPhase::Cancelled &&
        blockedStatus.Value().ActiveArtifact == activeArtifact,
        "Late completion did not cancel the build and preserve its old artifact.");
    Require(static_cast<bool>(project.ReleaseBuild(blocked.Value())),
        "Could not release the late-completed build.");
    Write(root / "src/gameplay.cpp", "int broken_again = ;\n");
    auto invalidArtifactBuild = runner.Start();
    Require(static_cast<bool>(invalidArtifactBuild),
        "Could not start build with a changed active artifact.");
    const auto outsideArtifact =
        std::filesystem::path(root.string() + "-outside-artifact");
    Write(outsideArtifact, "outside");
    std::filesystem::remove(activeArtifact);
    std::filesystem::create_symlink(outsideArtifact, activeArtifact);
    auto invalidArtifactQuery = project.QueryBuild(invalidArtifactBuild.Value());
    Require(!invalidArtifactQuery &&
        invalidArtifactQuery.GetError().Code() == "project.build_artifact_invalid",
        "Active artifact replacement did not fail closed in ProjectSession.");
    auto retiredDespiteInvalidArtifact =
        WaitBuild(runner, invalidArtifactBuild.Value());
    Require(retiredDespiteInvalidArtifact.Phase ==
                tye::project::abi::ProjectBuildPhase::Failed &&
            retiredDespiteInvalidArtifact.DiagnosticCode ==
                "project.build_artifact_invalid" &&
            retiredDespiteInvalidArtifact.ActiveArtifact.empty() &&
            static_cast<bool>(project.ReleaseBuild(invalidArtifactBuild.Value())),
        "A changed artifact path prevented completed build retirement.");
    Require(static_cast<bool>(project.Close()),
        "Project session could not close after compiler reap.");
    std::filesystem::remove_all(root);
    std::filesystem::remove(outsideArtifact);
}

}  // namespace

int main(int argc, char** argv) {
    try {
#if defined(__APPLE__)
        if (argc == 5 && std::string_view(argv[1]) == "--lease-child" &&
            std::string_view(argv[3]) == "--engine-lease-fd")
            return RunLeaseChild(argv[0], argv[2], std::stoi(argv[4]));
#endif
        if (argc != 2) return 2;
        Run(argv[1], argv[0]);
        std::cout << "Real ProjectBuild runner tests passed.\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}

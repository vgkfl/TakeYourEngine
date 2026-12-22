#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>

namespace {
using namespace std::chrono_literals;
using namespace tye::bootstrap;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, std::string_view value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write restart fixture.");
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
}

int Run(
    const std::filesystem::path& host,
    const std::filesystem::path& projectManager) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
                      ("tye-runtime-restart-test-" + serial);
    const auto project = root / "Project";
    const auto profile = project / "launch_profiles/default.json";
    std::filesystem::create_directories(project / "Assets");
    const auto managerBinary = root / projectManager.filename();
    std::filesystem::copy_file(projectManager, managerBinary);

    std::filesystem::copy_file(projectManager.string() + ".manifest.json", root / "project-manager.module.json");
    Write(project / ".tye/project.json", R"({
  "schemaVersion":1,"id":"test.restart","name":"Restart Test",
  "defaultLaunchProfile":"launch_profiles/default.json","cacheRoot":".tye"
})");
    Write(profile, R"({
  "schemaVersion":3,"id":"default",
  "resources":{"assetRoot":"Assets","updates":{"watch":false,
    "pollMilliseconds":10,"maxPendingMiB":16,
    "maxPendingMiBPerSource":8,"maxConcurrentPrepares":1,
    "dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},
  "modules":[],"staticInstall":[],"worlds":[]
})");
    const auto runtime = root / "runtime.json";
    Write(runtime, R"({
  "schemaVersion":4,
  "projectManager":{"manifest":"project-manager.module.json",
    "projectRoot":"Project","restartOnChange":true},
  "scheduler":{"ambiguousAccessPolicy":"reject"},
  "runtimeChanges":{"pollMilliseconds":10,"maxPendingChanges":8,
    "maxConcurrentBuilds":2,"maxStateMiB":16,"maxStateMiBPerChange":8}
})");

    Bootstrapper bootstrapper;
    ProcessLaunchRequest request;
    request.Executable = host;
    request.Arguments = {
        "--runtime-config", runtime.string(),
        "--epochs", "100000000"};
    request.WorkingDirectory = root;
    auto launched = bootstrapper.LaunchProcess(std::move(request));
    Require(static_cast<bool>(launched),
            "could not launch the restart integration host");
    const auto handle = launched.Value();

    std::this_thread::sleep_for(2s);
    Write(profile, R"({
      "schemaVersion":3,"id":"default",
      "resources":{"assetRoot":"Assets","updates":{"watch":false,
        "pollMilliseconds":10,"maxPendingMiB":16,
        "maxPendingMiBPerSource":8,"maxConcurrentPrepares":1,
        "dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},
      "modules":[],"staticInstall":[],
      "worlds":[{"key":"main","name":"Main","validation":"safe","startActive":true,"install":[]}]
    })");
    auto waited = bootstrapper.WaitProcess(handle, 8s);
    if (!waited || !waited.Value().has_value()) {
        static_cast<void>(bootstrapper.StopProcess(handle));
        throw std::runtime_error(
            "the changed project input did not stop the original Session");
    }
    const auto snapshot = *waited.Value();
    Require(
        snapshot.State == ProcessState::Exited && snapshot.ExitCode == 0,
        "the original host did not complete a successful restart handoff");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(handle)),
            "could not release the restart integration process");

    std::this_thread::sleep_for(500ms);
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    return 0;
}

}  // namespace

int main(int argumentCount, char** arguments) {
    try {
        Require(argumentCount == 3,
                "Expected host and ProjectManager paths.");
        return Run(arguments[1], arguments[2]);
    } catch (const std::exception& exception) {
        std::cerr << "runtime restart test failed: "
                  << exception.what() << '\n';
        return 1;
    }
}

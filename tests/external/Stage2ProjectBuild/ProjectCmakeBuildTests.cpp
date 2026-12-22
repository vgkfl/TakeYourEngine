#include <Bootstrapper/default/service/ProjectBuildRunner.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include "../../fixtures/ExplicitResourceTestBudget.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(std::string(message)); }
void Write(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path); output << content;
    Require(static_cast<bool>(output), "fixture write failed");
}
std::string Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}
tye::service::ProjectBuildSnapshot Wait(tye::service::ProjectBuildRunner& runner,
    tye::project::abi::ProjectBuildHandle handle) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = runner.Poll(handle);
        if (!result) throw std::runtime_error(std::string(result.GetError().Message()));
        if (result.Value().Phase >= tye::project::abi::ProjectBuildPhase::Succeeded)
            return std::move(result).Value();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("CMake build did not terminate");
}
}
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const auto root = std::filesystem::temp_directory_path() / ("tye-project-cmake-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        Write(root / ".tye/project.json", R"({"schemaVersion":1,"id":"test.cmake","name":"CMake isolation","defaultLaunchProfile":"profile.json"})");
        Write(root / "profile.json", R"({"schemaVersion":3,"id":"test","resources":{"assetRoot":"Assets","updates":{"watch":false,"pollMilliseconds":1,"maxPendingMiB":8,"maxPendingMiBPerSource":4,"maxConcurrentPrepares":1,"dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},"modules":[],"staticInstall":[],"worlds":[]})");
        std::filesystem::create_directory(root / "Assets");
        Write(root / "module.cpp", "extern \"C\" int Test() { return 7; }\n");
        Write(root / "Declaration.json", "{\"test\":1}\n");
        Write(root / "Modules/test.dylib", "old-library");
        Write(root / "Modules/test.dylib.manifest.json", "{\"test\":1}\n");
        Write(root / "CMakeLists.txt", R"(cmake_minimum_required(VERSION 3.20)
project(Test LANGUAGES CXX)
add_library(test SHARED module.cpp)
add_custom_target(my-game DEPENDS test)
set_target_properties(test PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
add_custom_command(TARGET test POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_SOURCE_DIR}/Declaration.json" "$<TARGET_FILE:test>.manifest.json")
add_custom_target(delayed COMMAND "${CMAKE_COMMAND}" -E sleep 20)
)");
        const std::string publishing = R"({"schemaVersion":2,"target":"cmake_library","buildDirectory":".project-build","cmakeTarget":"my-game","artifact":".project-build/bin/test.dylib","output":"test.dylib","publishTo":"Modules/test.dylib")";
        Write(root / "build.json", publishing + R"(,"retainCandidate":true})");
        tye::bootstrap::ProcessService processes;
        tye::bootstrap::ProcessLaunchRequest configure;
        configure.Executable = argv[2]; configure.WorkingDirectory = root;
        configure.Arguments = {"-S", root.string(), "-B", (root / ".project-build").string()};
        auto launched = processes.Launch(configure, false);
        Require(static_cast<bool>(launched), "CMake configure did not launch");
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        bool configured = false;
        while (std::chrono::steady_clock::now() < deadline) {
            auto status = processes.Query(launched.Value());
            Require(static_cast<bool>(status), "CMake configure query failed");
            if (tye::bootstrap::IsTerminal(status.Value().State)) {
                Require(status.Value().ExitCode == 0, "CMake configure failed");
                Require(static_cast<bool>(processes.Release(launched.Value())), "configure process not released");
                configured = true; break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Require(configured, "CMake configure timed out");
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        tye::ModuleManager modules(events, tye::test::ExplicitResourceBudget());
        modules.BindResourceManager(resources);
        tye::service::ProjectSession project;
        auto opened = project.Open(
            {std::string(argv[1]) + ".manifest.json", root, {}, {}, std::chrono::milliseconds(250)}, modules);
        if (!opened) throw std::runtime_error(std::string(opened.GetError().Message()));
        tye::service::ProjectBuildRunner runner(project, processes, {"/usr/bin/clang++", {}, argv[2]});
        const auto build = [&] {
            auto handle = runner.Start();
            if (!handle) throw std::runtime_error(std::string(handle.GetError().Message()));
            auto result = Wait(runner, handle.Value());
            std::cout << "phase=" << static_cast<unsigned>(result.Phase)
                << " diagnostic=" << result.DiagnosticMessage << '\n';
            Require(static_cast<bool>(project.ReleaseBuild(handle.Value())), "build record not released");
            return result;
        };
        auto success = build();
        Require(success.Phase == tye::project::abi::ProjectBuildPhase::Succeeded,
            "isolated CMake build/publication failed");
        const auto published = Read(root / "Modules/test.dylib");
        Require(published != "old-library" && published == Read(success.ActiveArtifact),
            "candidate bytes were not atomically published");
        const auto stamp = std::filesystem::last_write_time(root / "Modules/test.dylib");
        const auto unchanged = build();
        Require(unchanged.Phase == tye::project::abi::ProjectBuildPhase::Succeeded &&
            std::filesystem::last_write_time(root / "Modules/test.dylib") == stamp,
            "no-op build queued an unnecessary module replacement");
        // Collection may clone bytes, but cannot link to a mutable CMake output.
        Write(root / ".project-build/bin/test.dylib", "rewritten-output");
        Require(Read(unchanged.ActiveArtifact) == published && Read(success.ActiveArtifact) == published,
            "later CMake output writes mutated an accepted candidate");
        Write(root / ".project-build/bin/test.dylib", published);
        const auto editSource = [&](std::string_view content) {
            // The local Unix Makefiles toolchain compares whole-second times.
            // Ensure this fixture edit is observable without forcing real builds.
            auto previousTime = std::filesystem::last_write_time(root / "module.cpp");
            const auto object = root / ".project-build/CMakeFiles/test.dir/module.cpp.o";
            if (std::filesystem::exists(object))
                previousTime = std::max(previousTime, std::filesystem::last_write_time(object));
            const auto previousEdit = std::chrono::floor<std::chrono::seconds>(previousTime);
            while (std::chrono::floor<std::chrono::seconds>(
                       std::filesystem::file_time_type::clock::now()) <= previousEdit)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            Write(root / "module.cpp", content);
        };
        editSource("invalid C++\n");
        Require(build().Phase == tye::project::abi::ProjectBuildPhase::Failed &&
            Read(root / "Modules/test.dylib") == published, "failed compile published a stale artifact");
        editSource("extern \"C\" int Test() { return 8; }\n");
        Write(root / "Declaration.json", "{\"test\":2}\n");
        Require(build().Phase == tye::project::abi::ProjectBuildPhase::Failed &&
            Read(root / "Modules/test.dylib") == published, "changed declaration overwrote the live module");
        Write(root / "Declaration.json", "{\"test\":1}\n");
        editSource("extern \"C\" int Test() { return 9; }\n");
        ::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "build_publish_replace", 1);
        const auto injected = build();
        ::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
        Require(injected.Phase == tye::project::abi::ProjectBuildPhase::Failed &&
            Read(root / "Modules/test.dylib") == published, "failed publication replaced the live module");
        Write(root / "delayed.json", R"({"schemaVersion":2,"target":"cmake_library","buildDirectory":".project-build","cmakeTarget":"delayed","artifact":".project-build/bin/test.dylib","output":"test.dylib"})");
        auto handle = runner.Start("delayed.json");
        Require(static_cast<bool>(handle), "delayed build did not start");
        auto cancelled = runner.Cancel(handle.Value());
        Require(cancelled && cancelled.Value().Phase == tye::project::abi::ProjectBuildPhase::Cancelled &&
            Read(root / "Modules/test.dylib") == published, "cancelled build published bytes");
        Require(static_cast<bool>(project.ReleaseBuild(handle.Value())), "cancelled record not released");
        Write(root / "build.json", publishing + "}");
        const auto candidates = root / ".tye/Cache/build-candidates";
        const auto count = [&] {
            return std::distance(std::filesystem::directory_iterator(candidates),
                std::filesystem::directory_iterator{});
        };
        const auto existing = count();
        const auto current = build();
        Require(current.Phase == tye::project::abi::ProjectBuildPhase::Succeeded &&
            current.ActiveArtifact == std::filesystem::canonical(root / "Modules/test.dylib") &&
            count() == existing &&
            Read(current.ActiveArtifact) != published,
            "default publishing build did not release its duplicate candidate");
        Require(static_cast<bool>(runner.Close()), "build runner did not close");
        Require(static_cast<bool>(project.Close()), "project did not close");
        std::filesystem::remove_all(root);
        std::cout << "CMake candidate/publication/failure/declaration/cancel=ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\nEvidence: " << root << '\n'; return 1;
    }
}

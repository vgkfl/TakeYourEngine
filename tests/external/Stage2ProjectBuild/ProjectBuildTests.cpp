#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../../modules/ordinary/ProjectManager/module.cpp"

namespace {

using namespace tye;
namespace build_abi = tye::project::abi;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, const std::string& value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << value;
    Require(static_cast<bool>(output), "Could not write test input.");
}

struct PlanCapture final {
    std::string Directory;
    std::string Artifact;
    std::vector<std::string> Sources;
    std::vector<std::string> Includes;
};

std::uint32_t SetDirectory(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<PlanCapture*>(context)->Directory.assign(value.Data, value.Size);
    return 1;
}

std::uint32_t SetArtifact(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<PlanCapture*>(context)->Artifact.assign(value.Data, value.Size);
    return 1;
}

std::uint32_t AddSource(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<PlanCapture*>(context)->Sources.emplace_back(value.Data, value.Size);
    return 1;
}

std::uint32_t AddInclude(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<PlanCapture*>(context)->Includes.emplace_back(value.Data, value.Size);
    return 1;
}

build_abi::ProjectBuildPlanSink PlanSink(PlanCapture& capture) {
    return {sizeof(build_abi::ProjectBuildPlanSink), &capture,
        &SetDirectory, &SetArtifact, &AddSource, &AddInclude};
}

struct StatusCapture final {
    std::string ActiveArtifact;
    std::string DiagnosticCode;
    std::string Diagnostic;
};

std::uint32_t SetActiveArtifact(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<StatusCapture*>(context)->ActiveArtifact.assign(
        value.Data == nullptr ? "" : value.Data, value.Size);
    return 1;
}

std::uint32_t SetDiagnostic(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<StatusCapture*>(context)->Diagnostic.assign(
        value.Data == nullptr ? "" : value.Data, value.Size);
    return 1;
}

std::uint32_t SetDiagnosticCode(
    void* context, build_abi::StringView value, abi::ModuleError*) noexcept {
    static_cast<StatusCapture*>(context)->DiagnosticCode.assign(
        value.Data == nullptr ? "" : value.Data, value.Size);
    return 1;
}

build_abi::ProjectBuildStatus Query(
    build_abi::ProjectBuildHandle handle,
    StatusCapture& capture) {
    auto sink = build_abi::ProjectBuildStatusSink{
        sizeof(build_abi::ProjectBuildStatusSink), &capture,
        &SetActiveArtifact, &SetDiagnosticCode, &SetDiagnostic};
    build_abi::ProjectBuildStatus status;
    abi::ModuleError error{};
    Require(BuildProvider.QueryBuild(
        BuildProvider.Context, handle, &status, &sink, &error) == 1,
        "Build query failed.");
    return status;
}

build_abi::ProjectBuildHandle Prepare(
    build_abi::ProjectSessionHandle session,
    PlanCapture& capture,
    bool expectedSuccess = true) {
    auto sink = PlanSink(capture);
    build_abi::ProjectBuildRequest request;
    build_abi::ProjectBuildHandle handle;
    abi::ModuleError error{};
    const auto success = BuildProvider.PrepareBuild(
        BuildProvider.Context, session, &request, &handle, &sink, &error);
    Require((success != 0) == expectedSuccess,
        expectedSuccess ? "Build preparation failed." :
                          "Invalid build preparation succeeded.");
    return handle;
}

void Report(
    build_abi::ProjectBuildHandle handle,
    build_abi::ProjectBuildCompletion completion,
    std::string_view diagnostic,
    bool expectedSuccess = true) {
    abi::ModuleError error{};
    const build_abi::ProjectBuildCompletionReport report{
        sizeof(build_abi::ProjectBuildCompletionReport),
        completion, 0, 0,
        completion == build_abi::ProjectBuildCompletion::Failed ? 1 : 0,
        1, {"build.compiler", sizeof("build.compiler") - 1},
        {diagnostic.data(), diagnostic.size()}};
    const auto success = BuildProvider.ReportBuildResult(
        BuildProvider.Context, handle, &report, &error);
    Require((success != 0) == expectedSuccess,
        expectedSuccess ? "Build completion failed." :
                          "Invalid build completion succeeded.");
}

void Run() {
    Require(Capabilities.size() == 6 &&
        Capabilities[1].Capability == build_abi::ProjectBuildApi::TyeCapabilityId &&
        Capabilities[1].Interface == &BuildProvider,
        "The build capability was not exported by ProjectManager.");
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-stage2-build-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "src");
    std::filesystem::create_directories(root / "include");
    Write(root / ".tye/project.json", R"({"schemaVersion":1,"id":"stage2.build",
        "name":"Build Plan","defaultLaunchProfile":"profile.json",
        "cacheRoot":"CustomCache"})");
    Write(root / "src/gameplay.cpp", "extern \"C\" int Gameplay() { return 1; }\n");
    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp"],"includeRoots":["include"],
        "output":"gameplay.dylib"})");
    build_abi::ProjectSessionHandle session{101};
    {
        std::lock_guard lock(Manager.Mutex);
        ProjectSession stored;
        stored.ProjectRoot = std::filesystem::canonical(root).string();
        stored.CacheRoot = root / "CustomCache";
        Manager.Sessions.emplace(session.Value, std::move(stored));
    }
    PlanCapture first;
    const auto initial = Prepare(session, first);
    Require(initial.IsValid() && first.Sources.size() == 1 &&
        first.Includes.size() == 1 &&
        std::filesystem::is_directory(first.Directory) &&
        std::filesystem::path(first.Directory).parent_path() ==
            std::filesystem::canonical(root) / "CustomCache/build-candidates" &&
        !std::filesystem::exists(root / ".tye/Cache"),
        "The first build plan is incomplete.");
    PlanCapture busy;
    Prepare(session, busy, false);
    abi::ModuleError error{};
    Require(CloseProject(&Manager, session, &error) == 0,
        "A project session closed with an active build.");
    Require(BuildProvider.ReleaseBuild(
        BuildProvider.Context, initial, &error) == 0,
        "An active build was released.");
    Require(BuildProvider.MarkBuildRunning(
        BuildProvider.Context, initial, &error) == 1,
        "The Host could not mark the first build running.");
    Report(initial, build_abi::ProjectBuildCompletion::Succeeded, "", false);
    Write(first.Artifact, "compiled artifact");
    Report(initial, build_abi::ProjectBuildCompletion::Succeeded, "compiled");
    StatusCapture firstStatus;
    const auto successful = Query(initial, firstStatus);
    Require(successful.Phase == build_abi::ProjectBuildPhase::Succeeded &&
        successful.ActiveArtifactGeneration == 1 &&
        firstStatus.ActiveArtifact == first.Artifact,
        "Success did not publish the first artifact.");

    PlanCapture failedPlan;
    const auto failed = Prepare(session, failedPlan);
    Require(failedPlan.Directory != first.Directory,
        "Candidate directories were reused.");
    Require(BuildProvider.MarkBuildRunning(
        BuildProvider.Context, failed, &error) == 1,
        "The second build could not start.");
    Report(failed, build_abi::ProjectBuildCompletion::Failed, "compiler error");
    StatusCapture failedStatus;
    const auto failedResult = Query(failed, failedStatus);
    Require(failedResult.Phase == build_abi::ProjectBuildPhase::Failed &&
        failedResult.ActiveArtifactGeneration == 1 &&
        failedStatus.ActiveArtifact == first.Artifact &&
        failedStatus.DiagnosticCode == "build.compiler" &&
        failedResult.HasExitCode == 1 && failedResult.ExitCode == 1 &&
        failedStatus.Diagnostic == "compiler error",
        "A failed build discarded the active artifact or diagnostics.");

    PlanCapture cancellingPlan;
    const auto cancelling = Prepare(session, cancellingPlan);
    Require(BuildProvider.MarkBuildRunning(
        BuildProvider.Context, cancelling, &error) == 1,
        "The third build could not start.");
    Require(BuildProvider.CancelBuild(
        BuildProvider.Context, cancelling, &error) == 1,
        "Cancellation request failed.");
    StatusCapture pendingStatus;
    Require(Query(cancelling, pendingStatus).Phase ==
        build_abi::ProjectBuildPhase::CancelRequested,
        "Cancellation incorrectly claimed the runner had exited.");
    PlanCapture stillBusy;
    Prepare(session, stillBusy, false);
    Report(cancelling, build_abi::ProjectBuildCompletion::Succeeded, "", false);
    Report(cancelling, build_abi::ProjectBuildCompletion::Cancelled, "stopped");

    PlanCapture preparedCancelPlan;
    const auto preparedCancel = Prepare(session, preparedCancelPlan);
    Require(BuildProvider.CancelBuild(
        BuildProvider.Context, preparedCancel, &error) == 1,
        "Prepared cancellation failed.");
    Require(BuildProvider.MarkBuildRunning(
        BuildProvider.Context, preparedCancel, &error) == 0,
        "A cancelled build was started.");

    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["../outside.cpp"],"includeRoots":[],
        "output":"gameplay.dylib"})");
    PlanCapture traversal;
    Prepare(session, traversal, false);
    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp"],"includeRoots":[],
        "output":"../outside.dylib"})");
    PlanCapture outputTraversal;
    Prepare(session, outputTraversal, false);

    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp","src/gameplay.cpp"],"includeRoots":[],
        "output":"gameplay.dylib"})");
    PlanCapture duplicates;
    Prepare(session, duplicates, false);

    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp"],"includeRoots":[],
        "output":"gameplay.dylib"})");
    PlanCapture forged;
    const auto forgedHandle = Prepare(session, forged);
    Require(BuildProvider.MarkBuildRunning(
        BuildProvider.Context, forgedHandle, &error) == 1,
        "The forged-artifact build could not start.");
    const auto outside = root.parent_path() /
        (root.filename().string() + "-outside.dylib");
    Write(outside, "not a candidate artifact");
    std::filesystem::create_symlink(outside, forged.Artifact);
    Report(forgedHandle, build_abi::ProjectBuildCompletion::Succeeded,
        "untrusted output", false);
    Report(forgedHandle, build_abi::ProjectBuildCompletion::Failed,
        "output rejected");
    StatusCapture forgedStatus;
    Require(Query(forgedHandle, forgedStatus).ActiveArtifactGeneration == 1 &&
        forgedStatus.ActiveArtifact == first.Artifact,
        "A symlinked candidate replaced the active artifact.");

    for (const auto handle : {initial, failed, cancelling,
             preparedCancel, forgedHandle}) {
        Require(BuildProvider.ReleaseBuild(
            BuildProvider.Context, handle, &error) == 1,
            "A terminal build could not be released.");
    }
    Require(CloseProject(&Manager, session, &error) == 1,
        "The project session did not close after all builds exited.");
    std::filesystem::remove(outside);
    std::filesystem::remove_all(root);
}

}  // namespace

int main() {
    try {
        Run();
        std::cout << "Stage2 ProjectBuild plan/state tests passed.\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace {
std::mutex PublicationGateMutex;
std::condition_variable PublicationGate;
bool PublicationEntered = false, PublicationContinue = false;
std::atomic_bool PausePublication{false};
std::atomic<unsigned> PublicationTemporaries{0};
int PublicationMkstemp(char* path) {
    const auto fd = ::mkstemp(path);
    if (fd >= 0) {
        ++PublicationTemporaries;
        if (PausePublication.load()) {
            std::unique_lock lock(PublicationGateMutex);
            PublicationEntered = true;
            PublicationGate.notify_all();
            PublicationGate.wait(lock, [] { return PublicationContinue; });
        }
    }
    return fd;
}
}

// Pause a real publication after reserving its temporary, without adding a
// production callback. Other threads use the actual provider while it waits.
#define mkstemp PublicationMkstemp
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#undef mkstemp

namespace {
std::string ReadBytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

struct PublicationFixture {
    IdentityFixture Input;
    project_abi::ProjectSessionHandle Session = Input.Open();
    std::filesystem::path Live = Input.Root / "Modules/test.dylib";
    std::filesystem::path Candidate = Input.Root / ".tye/Cache/build-candidates/1-1/test.dylib";
    PublicationFixture() {
        Input.Write("Modules/test.dylib", "OLD!");
        Input.Write("Modules/test.dylib.manifest.json", "{}");
        Input.Write(Candidate, "NEW!");
        Input.Write(Candidate.string()+".manifest.json", "{}");
        ProjectBuild build;
        build.Session = Session.Value;
        build.Phase = project_abi::ProjectBuildPhase::Running;
        build.CandidateDirectory = Candidate.parent_path();
        build.OutputArtifact = Candidate;
        build.PublishTo = Live;
        build.PublishManifest = "{}";
        build.PublishVersion = ReadFileVersion(Live);
        Input.Owner.Builds.emplace(1, std::move(build));
        Input.Owner.Sessions.at(Session.Value).ActiveBuild = 1;
    }
    bool Complete(project_abi::ProjectBuildCompletion completion, tye::abi::ModuleError& error) {
        project_abi::ProjectBuildCompletionReport report;
        report.Completion = completion;report.HasExitCode = 1;report.ExitCode = 0;
        return ReportBuildResult(&Input.Owner, {1}, &report, &error) != 0;
    }
    void Release(bool success) {
        if (!success) RequireIdentity(Complete(project_abi::ProjectBuildCompletion::Failed, Input.Error), "finish rejected publication");
        RequireIdentity(ReleaseBuild(&Input.Owner, {1}, &Input.Error) == 1 &&
            CloseProject(&Input.Owner, Session, &Input.Error) == 1, "release publication fixture");
        for (const auto& entry : std::filesystem::directory_iterator(Live.parent_path()))
            RequireIdentity(!entry.path().filename().string().starts_with(".tye-build-publish-"), "publication leaked a temporary");
    }
};

void ChangedLive(bool replace) {
    PublicationFixture f;
    const auto stamp = std::filesystem::last_write_time(f.Live);
    if (replace) {
        f.Input.Write("Modules/replacement", "EXT!");
        std::filesystem::last_write_time(f.Input.Root/"Modules/replacement", stamp);
        std::filesystem::rename(f.Input.Root/"Modules/replacement", f.Live);
    } else {
        f.Input.Write(f.Live, "EXT!");
        std::filesystem::last_write_time(f.Live, stamp);
    }
    RequireIdentity(!f.Complete(project_abi::ProjectBuildCompletion::Succeeded, f.Input.Error) &&
        std::string_view(f.Input.Error.Code) == "project.build_publish_failed" && ReadBytes(f.Live) == "EXT!" &&
        f.Input.Owner.Sessions.at(f.Session.Value).ActiveArtifactGeneration == 0 &&
        !f.Input.Owner.Builds.at(1).Completing, "same-stamp external library update was overwritten");
    f.Release(false);
}

void ConcurrentPreparation(std::string_view action) {
    PublicationFixture f;
    PublicationEntered = PublicationContinue = false;
    PausePublication = true;
    tye::abi::ModuleError resultError{};
    bool result = true;
    std::thread worker([&] { result = f.Complete(project_abi::ProjectBuildCompletion::Succeeded, resultError); });
    {
        std::unique_lock lock(PublicationGateMutex);
        PublicationGate.wait(lock, [] { return PublicationEntered; });
    }
    bool unlocked = f.Input.Owner.Mutex.try_lock();
    if (unlocked) f.Input.Owner.Mutex.unlock();
    bool cancelled = false, duplicateRejected = false;
    if (unlocked) {
        duplicateRejected = !f.Complete(project_abi::ProjectBuildCompletion::Succeeded, f.Input.Error);
        if (action == "cancel") cancelled = CancelBuild(&f.Input.Owner, {1}, &f.Input.Error) != 0;
    }
    if (action == "live") {
        const auto stamp = std::filesystem::last_write_time(f.Live);
        f.Input.Write(f.Live, "EXT!");std::filesystem::last_write_time(f.Live, stamp);
    } else if (action == "candidate") f.Input.Write(f.Candidate, "LATE");
    else if (action == "manifest") f.Input.Write(f.Live.string()+".manifest.json", "[]");
    else if (action == "parent") {
        const auto moved = f.Input.Root / "moved-modules";
        std::filesystem::rename(f.Live.parent_path(), moved);
        std::filesystem::create_directory_symlink(moved, f.Live.parent_path());
    }
    {
        std::lock_guard lock(PublicationGateMutex);PublicationContinue = true;
    }
    PublicationGate.notify_all();worker.join();PausePublication = false;
    RequireIdentity(unlocked && duplicateRejected, "bulk publication held the manager lock or admitted duplicate completion");
    RequireIdentity(!result && ReadBytes(f.Live) == (action == "live" ? "EXT!" : "OLD!") &&
        !f.Input.Owner.Builds.at(1).Completing &&
        f.Input.Owner.Sessions.at(f.Session.Value).ActiveArtifactGeneration == 0,
        "cancelled or changed publication adopted a stale prepared candidate");
    if (action == "cancel") {
        RequireIdentity(cancelled && f.Complete(project_abi::ProjectBuildCompletion::Cancelled, f.Input.Error), "cancel did not win during preparation");
        f.Release(true);
    } else f.Release(false);
}

void UnchangedBuild() {
    PublicationFixture f;
    f.Input.Write(f.Candidate, "OLD!");
    const auto version = ReadFileVersion(f.Live);
    const auto before = PublicationTemporaries.load();
    RequireIdentity(f.Complete(project_abi::ProjectBuildCompletion::Succeeded, f.Input.Error) &&
        ReadFileVersion(f.Live) == version && PublicationTemporaries.load() == before &&
        f.Input.Owner.Sessions.at(f.Session.Value).ActiveArtifactGeneration == 1,
        "unchanged build rewrote live bytes or created a full publication copy");
    f.Release(true);
}
}

int main() {
    try {
        ChangedLive(false);ChangedLive(true);
        for (const auto action : {"cancel", "live", "candidate", "manifest", "parent"}) ConcurrentPreparation(action);
        UnchangedBuild();
        std::cout << "Project publication: preserved timestamps, cancellation, unlocked preparation and no-op=ok\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}

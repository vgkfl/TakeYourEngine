#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
bool ArmCleanupAllocationFailure = false;
bool FailNextCleanupAllocation = false;
bool CleanupAllocationFailed = false;
int CleanupRootDescriptor = -1;
int CleanupTestOpen(const char* path, int flags, mode_t mode = 0) {
    const int result = ::open(path, flags, mode);
    if (result >= 0 && ArmCleanupAllocationFailure) {
        ArmCleanupAllocationFailure = false;
        CleanupRootDescriptor = result;
        FailNextCleanupAllocation = true;
    }
    return result;
}
}

void* operator new(std::size_t size) {
    if (FailNextCleanupAllocation) {
        FailNextCleanupAllocation = false;
        CleanupAllocationFailed = true;
        throw std::bad_alloc();
    }
    if (auto* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }

// Execute the real open before failing the next real path allocation. This
// include-provider test adds no production fault hook or exported state.
#define open CleanupTestOpen
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#undef open

int main() {
    try {
        IdentityFixture fixture;
        const std::string cache = ".tye/Cache/" + std::string(96, 'c') + "/nested";
        fixture.Write(".tye/project.json", "{\"schemaVersion\":1,\"id\":\"identity.test\","
            "\"name\":\"Cleanup\",\"defaultLaunchProfile\":\"launch_profiles/default.json\","
            "\"retainHistory\":false,\"cacheRoot\":\"" + cache + "\"}");
        fixture.Write("source.cpp", "int value;\n");
        fixture.Write("build.json", R"({"schemaVersion":1,"target":"shared_library",
            "sources":["source.cpp"],"includeRoots":[],"output":"test.dylib"})");
        const auto session = fixture.Open();
        project_abi::ProjectBuildPlanSink sink;
        sink.Context = &fixture;
        sink.SetCandidateDirectory = sink.SetOutputArtifact = sink.AddSource =
            sink.AddIncludeRoot =
                &AcceptIdentityPlan<void*, project_abi::StringView, tye::abi::ModuleError*>;
        project_abi::ProjectBuildRequest request;
        project_abi::ProjectBuildHandle build;
        RequireIdentity(PrepareBuild(&fixture.Owner, session, &request, &build,
            &sink, &fixture.Error) == 1 && CancelBuild(&fixture.Owner, build,
            &fixture.Error) == 1, "prepare and cancel the owned build candidate");
        const auto candidate = fixture.Owner.Builds.at(build.Value).CandidateDirectory;
        fixture.Write(candidate / "nested/content", "owned");

        // Keep fixture ownership in the parent so a pre-fix terminate also
        // leaves no test directory behind. Only this isolated child is probed.
        const auto child = ::fork();
        RequireIdentity(child >= 0, "fork isolated cleanup probe");
        if (child == 0) {
            try {
                ArmCleanupAllocationFailure = true;
                const auto result = ReleaseBuild(&fixture.Owner, build, &fixture.Error);
                const bool descriptorClosed = CleanupRootDescriptor >= 0 &&
                    ::fcntl(CleanupRootDescriptor, F_GETFD) == -1 && errno == EBADF;
                RequireIdentity(CleanupAllocationFailed && !FailNextCleanupAllocation &&
                    result == 0 && descriptorClosed &&
                    std::string_view(fixture.Error.Code) == "project.build_release_failed" &&
                    fixture.Owner.Builds.contains(build.Value) &&
                    std::filesystem::is_directory(candidate),
                    "allocation failure must return with original handle and no directory fd");
                RequireIdentity(ReleaseBuild(&fixture.Owner, build, &fixture.Error) == 1 &&
                    !fixture.Owner.Builds.contains(build.Value) &&
                    !std::filesystem::exists(candidate),
                    "the original terminal candidate must remain cleanable on retry");
                ::_exit(0);
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                ::_exit(1);
            }
        }
        int status = 0;
        RequireIdentity(::waitpid(child, &status, 0) == child,
            "wait for isolated cleanup probe");
        std::cout << "cleanup_probe_status=" << status << '\n';
        RequireIdentity(WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "ReleaseBuild must survive a real allocation failure after opening its root");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

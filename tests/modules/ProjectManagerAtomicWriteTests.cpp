#include <cstdlib>
#include <new>
#include <unistd.h>

namespace {
bool ArmEditAllocationFailure = false;
bool FailNextEditAllocation = false;
bool EditAllocationFailed = false;
int EditTestFsync(int fd) noexcept {
    const auto result = ::fsync(fd);
    if (ArmEditAllocationFailure) {
        ArmEditAllocationFailure = false;
        FailNextEditAllocation = true;
    }
    return result;
}
}
void* operator new(std::size_t size) {
    if (FailNextEditAllocation) {
        FailNextEditAllocation = false;
        EditAllocationFailed = true;
        throw std::bad_alloc();
    }
    if (auto* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }

// Redirect only the syscall in this include-provider test translation unit.
// The wrapper executes real fsync, then fails one real post-write allocation.
#define fsync EditTestFsync
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#undef fsync

int main() {
    try {
        IdentityFixture fixture;
        project_abi::ProjectProfileEditHandle edit;
        RequireIdentity(BeginProfileEdit(&fixture.Owner, &fixture.Request, &edit,
            &fixture.Sink, &fixture.Error) == 1, "begin atomic-write fixture");
        const auto original = fixture.Owner.ProfileEdits.at(edit.Value).Original;
        ArmEditAllocationFailure = true;
        project_abi::ProjectProfileEditStatus status{};
        const auto result = CommitProfileEdit(&fixture.Owner, edit, &status, &fixture.Error);
        RequireIdentity(EditAllocationFailed && !FailNextEditAllocation && result == 0 &&
            fixture.Owner.ProfileEdits.contains(edit.Value) &&
            tye::ReadJsonInput(fixture.Root / "launch_profiles/default.json").Value() == original,
            "post-write allocation failure must leave the original edit and profile");
        std::size_t temporaryFiles = 0;
        for (const auto& entry : std::filesystem::directory_iterator(fixture.Root / "launch_profiles"))
            if (entry.path().filename().string().starts_with("default.json.tye-edit-")) ++temporaryFiles;
        const auto retry = CommitProfileEdit(&fixture.Owner, edit, &status, &fixture.Error);
        RequireIdentity(retry == 1 && status == project_abi::ProjectProfileEditStatus::Committed &&
            fixture.Owner.ProfileEdits.empty(), "the original atomic-write candidate must remain retryable");
        std::cout << "temporary_files_after_exception=" << temporaryFiles << '\n';
        RequireIdentity(temporaryFiles == 0, "atomic-write exception must remove its temporary file");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

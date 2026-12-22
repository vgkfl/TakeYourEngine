#include <cstdlib>
#include <new>

namespace {
thread_local unsigned FailActionAllocations = 0, ActionAllocationFailures = 0;
}
void* operator new(std::size_t size) {
    if (FailActionAllocations) {
        --FailActionAllocations;
        ++ActionAllocationFailures;
        throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }

// Use the actual Host implementation and the existing real-manager fixture.
// Only allocation failure is injected; no provider or runtime is substituted.
#define main ProjectMonitorOriginalMain
#include "../kernel/DefaultProjectMonitorTests.cpp"
#undef main

int main(int argc, char** argv) {
    try {
        RequireMonitor(argc == 2, "expected project action failure selector");
        MonitorFixture fixture;
        const std::string_view mode = argv[1];
        if (mode == "workspace") {
            tye::service::ProjectWorkspacePanelBridge bridge;
            FailActionAllocations = 2;
            bridge.Update(fixture.Project, fixture.Modules, fixture.ProjectMutex, &fixture.Runtime);
            FailActionAllocations = 0;
            RequireMonitor(ActionAllocationFailures == 0,
                "missing-provider workspace rejection allocated after fixed-error migration");
            bridge.Update(fixture.Project, fixture.Modules, fixture.ProjectMutex, &fixture.Runtime);
            bridge.Close(fixture.Project, fixture.ProjectMutex);
        } else if (mode == "directory") {
            tye::bootstrap::DefaultEpochBoundary boundary{
                fixture.Runtime, fixture.Scheduling, fixture.Events, fixture.Worlds};
            boundary.Project = &fixture.Project;
            boundary.ProjectMutex = &fixture.ProjectMutex;
            boundary.Modules = &fixture.Modules;
            FailActionAllocations = 1;
            boundary.UpdateProjectDirectory();
            FailActionAllocations = 0;
            RequireMonitor(ActionAllocationFailures == 0,
                "missing-provider directory rejection allocated after fixed-error migration");
            boundary.UpdateProjectDirectory();
        } else throw std::runtime_error("unknown project action failure selector");
        std::cout << "Project action failure passed: " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        FailActionAllocations = 0;
        std::cerr << error.what() << '\n';
        return 1;
    }
}

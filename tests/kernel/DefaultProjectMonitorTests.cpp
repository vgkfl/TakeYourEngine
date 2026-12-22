// Exercise the actual private Host monitor and its real dependencies. Including
// the implementation keeps the test out of the public/installed API.
#include "../../engine/source/Bootstrapper/base/DefaultStartMethod.cpp"

#include <iostream>
#include <stdexcept>

namespace {
void RequireMonitor(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}

struct MonitorFixture final {
    std::shared_ptr<tye::BudgetLedger> Budget;
    tye::EventLog Events;
    tye::ResourceManager Resources;
    tye::WorldManager Worlds;
    tye::ModuleManager Modules;
    tye::Executor Execution;
    tye::Scheduler Scheduling;
    tye::RuntimeControl Runtime;
    tye::service::ProjectSession Project;
    std::mutex ProjectMutex;

    static std::shared_ptr<tye::BudgetLedger> MakeBudget() {
        auto result = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        RequireMonitor(result.IsSuccess(), "could not create monitor test budget");
        return std::move(result).Value();
    }
    MonitorFixture()
        : Budget(MakeBudget()), Resources(Events, Budget.get()), Worlds(Events),
          Modules(Events, Budget.get()), Scheduling(Execution, Events),
          Runtime(Resources, Modules, Worlds, Scheduling, Events, {}, Budget.get()) {}
};

void MonitorLifetime(const std::string_view mode) {
    MonitorFixture fixture;
    bool caught = false;
    try {
        tye::bootstrap::DefaultEpochBoundary boundary{
            fixture.Runtime, fixture.Scheduling, fixture.Events, fixture.Worlds};
        boundary.Project = &fixture.Project;
        boundary.ProjectMutex = &fixture.ProjectMutex;
        boundary.RestartOnChange = true;
        boundary.StartProjectMonitor();
        const auto thread = boundary.ProjectMonitor.get_id();
        RequireMonitor(boundary.ProjectMonitor.joinable(), "monitor did not start");
        boundary.StartProjectMonitor();
        RequireMonitor(boundary.ProjectMonitor.get_id() == thread,
            "duplicate Start replaced the active monitor");
        // A closed real session exercises the monitor error/backoff path. Wait
        // for its observable result before testing destruction during activity.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (fixture.Events.Count("project.session_closed") == 0 &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        RequireMonitor(fixture.Events.Count("project.session_closed") == 1,
            "monitor did not observe the session or duplicated its diagnostic");
        if (mode == "exception") throw std::runtime_error("monitor-unwind");
        if (mode == "explicit") {
            boundary.StopProjectMonitor();
            boundary.StopProjectMonitor();
            RequireMonitor(!boundary.ProjectMonitor.joinable(), "Stop did not join");
        }
    } catch (const std::runtime_error& error) {
        RequireMonitor(mode == "exception" && std::string_view(error.what()) == "monitor-unwind",
            error.what());
        caught = true;
    }
    RequireMonitor(caught == (mode == "exception"), "exception propagation changed");
    // No monitor may access these owners when the fixture now tears down.
    RequireMonitor(fixture.Events.Count("project.session_closed") == 1,
        "monitor diagnostic state changed after join");
}
}

int main(int argc, char** argv) {
    try {
        RequireMonitor(argc == 2, "expected monitor lifetime selector");
        const std::string_view mode = argv[1];
        RequireMonitor(mode == "scope" || mode == "exception" || mode == "explicit",
            "unknown monitor lifetime selector");
        MonitorLifetime(mode);
        std::cout << "Default project monitor passed: " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

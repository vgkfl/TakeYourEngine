#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessTypes.hpp>
#include "../../../engine/source/Bootstrapper/service/ProcessService.hpp"

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Run(const std::filesystem::path& executable) {
    tye::bootstrap::ProcessService processes;
    tye::bootstrap::ProcessLaunchRequest request;
    request.Executable = executable;
    request.Arguments = {"emit"};
    request.CaptureOutputBytes = 4096;
    auto launched = processes.Launch(request, false);
    Require(static_cast<bool>(launched), "Could not launch capture fixture.");
    auto waited = processes.Wait(launched.Value(), std::chrono::seconds(5));
    Require(static_cast<bool>(waited) && waited.Value().has_value(),
        "Capture fixture did not exit.");
    const auto& snapshot = *waited.Value();
    Require(snapshot.ExitCode == 0 &&
        snapshot.CapturedOutput.find("stdout marker") != std::string::npos &&
        snapshot.CapturedOutput.find("stderr marker") != std::string::npos &&
        !snapshot.OutputTruncated,
        "Combined output capture lost a stream.");
    Require(static_cast<bool>(processes.Release(launched.Value())),
        "Could not release capture fixture.");

    request.Arguments = {"flood"};
    request.CaptureOutputBytes = 1024;
    launched = processes.Launch(request, false);
    Require(static_cast<bool>(launched), "Could not launch output flood fixture.");
    waited = processes.Wait(launched.Value(), std::chrono::seconds(5));
    Require(static_cast<bool>(waited) && waited.Value().has_value(),
        "Output flood fixture blocked on the capture pipe.");
    Require(waited.Value()->CapturedOutput.size() == 1024 &&
        waited.Value()->OutputTruncated,
        "Output flood was not bounded and marked truncated.");
    Require(static_cast<bool>(processes.Release(launched.Value())),
        "Could not release output flood fixture.");

    request.Arguments = {"wait"};
    launched = processes.Launch(request, false);
    Require(static_cast<bool>(launched), "Could not launch cancellable fixture.");
    auto stopped = processes.Stop(launched.Value());
    Require(static_cast<bool>(stopped) &&
        tye::bootstrap::IsTerminal(stopped.Value().State),
        "Stop did not reap the capture fixture.");
    Require(static_cast<bool>(processes.Release(launched.Value())),
        "Could not release cancelled fixture.");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string mode = argv[1];
        if (mode == "emit") {
            std::cout << "stdout marker\n" << std::flush;
            std::cerr << "stderr marker\n" << std::flush;
            return 0;
        }
        if (mode == "flood") {
            for (int i = 0; i < 128; ++i) {
                std::cout << std::string(1024, 'X');
            }
            std::cout << std::flush;
            return 0;
        }
        if (mode == "wait") {
            std::this_thread::sleep_for(std::chrono::seconds(20));
            return 0;
        }
    }
    try {
        Run(std::filesystem::canonical(argv[0]));
        std::cout << "Bounded process capture tests passed.\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}

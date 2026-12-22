#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>

#if defined(__APPLE__)
#include <csignal>
#include <unistd.h>
#endif

namespace {

bool ParseInteger(std::string_view value, int& output) {
    const auto parsed = std::from_chars(
        value.data(), value.data() + value.size(), output);
    return parsed.ec == std::errc{} &&
           parsed.ptr == value.data() + value.size();
}

bool WriteFile(const std::filesystem::path& path, std::string_view value) {
    std::ofstream output(path, std::ios::trunc);
    output << value;
    return output.good();
}

#if defined(__APPLE__)
volatile std::sig_atomic_t TerminationSignal = 0;

void OnTermination(int signal) {
    TerminationSignal = signal;
}
#endif

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 2) {
        return EXIT_FAILURE;
    }
    const std::string_view mode(argv[1]);
    if (mode == "raw-output") {
#if defined(__APPLE__)
        const char output[] = "raw-stdout\n";
        const char error[] = "raw-stderr\n";
        const auto writtenOutput = ::write(STDOUT_FILENO, output, sizeof(output) - 1);
        const auto writtenError = ::write(STDERR_FILENO, error, sizeof(error) - 1);
        const bool complete = writtenOutput == sizeof(output) - 1 &&
            writtenError == sizeof(error) - 1;
        if (argc == 3 && !WriteFile(argv[2], complete ? "raw-output-ok\n" : "raw-output-bad-fds\n"))
            return EXIT_FAILURE;
        return complete ? EXIT_SUCCESS : 41;
#else
        return EXIT_FAILURE;
#endif
    }
    if (mode == "record") {
        if (argc < 3) {
            return EXIT_FAILURE;
        }
        std::ofstream output(argv[2], std::ios::trunc);
        output << std::filesystem::current_path().string() << '\n';
        for (int index = 3; index < argc; ++index) {
            output << argv[index] << '\n';
        }
        output.flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return output.good() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (mode == "environment") {
        if (argc != 4) return EXIT_FAILURE;
        const char* value = std::getenv(argv[3]);
        return WriteFile(argv[2], value ? value : "<unset>")
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (mode == "sleep") {
        int milliseconds = 0;
        if (argc != 3 || !ParseInteger(argv[2], milliseconds) ||
            milliseconds < 0) {
            return EXIT_FAILURE;
        }
        std::this_thread::sleep_for(
            std::chrono::milliseconds(milliseconds));
        return EXIT_SUCCESS;
    }
    if (mode == "exit") {
        int code = 0;
        int delay = 0;
        if (argc != 4 || !ParseInteger(argv[2], code) ||
            !ParseInteger(argv[3], delay) || delay < 0) {
            return EXIT_FAILURE;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        return code;
    }
    if (mode == "touch-delay") {
        int delay = 0;
        if (argc != 4 || !ParseInteger(argv[3], delay) || delay < 0) {
            return EXIT_FAILURE;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        return WriteFile(argv[2], "detached-complete\n")
                   ? EXIT_SUCCESS
                   : EXIT_FAILURE;
    }
    if (mode == "term-aware") {
#if defined(__APPLE__)
        if (argc != 3) {
            return EXIT_FAILURE;
        }
        const std::filesystem::path marker(argv[2]);
        std::signal(SIGTERM, &OnTermination);
        if (!WriteFile(marker.string() + ".ready", "ready\n")) {
            return EXIT_FAILURE;
        }
        while (TerminationSignal == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return WriteFile(
                   marker,
                   std::to_string(TerminationSignal) + "\n")
                   ? EXIT_SUCCESS
                   : EXIT_FAILURE;
#else
        return EXIT_FAILURE;
#endif
    }
    if (mode == "ignore-term") {
#if defined(__APPLE__)
        if (argc != 3) {
            return EXIT_FAILURE;
        }
        std::signal(SIGTERM, SIG_IGN);
        if (!WriteFile(argv[2], "ready\n")) {
            return EXIT_FAILURE;
        }
        while (true) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
#else
        return EXIT_FAILURE;
#endif
    }
    return EXIT_FAILURE;
}

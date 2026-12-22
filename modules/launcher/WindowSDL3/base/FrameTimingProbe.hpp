#ifndef TYE_WINDOW_SDL3_FRAME_TIMING_PROBE_HPP
#define TYE_WINDOW_SDL3_FRAME_TIMING_PROBE_HPP

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <time.h>
#include <vector>

namespace tye::window {

// Opt-in measurement only: allocation happens at Bind, file I/O at destruction.
class FrameTimingProbe final {
public:
    struct Sample final {
        std::uint64_t Frame, Ticket, WindowSequence, Snapshot;
        std::uint32_t Width, Height, DrawCalls, Instances, InFlight;
        std::uint64_t BeginNs, EndNs;
        std::uint64_t ProcessCpuNs = 0;
        std::uint32_t RenderMode = 0;
    };

    static std::shared_ptr<FrameTimingProbe> Create() {
        const auto* path = std::getenv("TYE_TEST_STAGE2_FRAME_TIMING_TRACE");
        const auto* requested = std::getenv("TYE_TEST_STAGE2_RENDER_MODE");
        const std::string_view mode = requested ? requested : "full";
        const std::uint32_t value = mode == "full" ? 0 : mode == "no-present" ? 1 :
            mode == "logic-only" ? 2 : mode == "latest-60" ? 3 : 4;
        if (value == 4 || (value != 0 && (!path || !*path)))
            throw std::invalid_argument("Render isolation requires a known mode and frame timing output");
        if (!path || !*path) return {};
        return std::make_shared<FrameTimingProbe>(path, value);
    }

    explicit FrameTimingProbe(const char* path, std::uint32_t mode = 0)
        : _path(path), _renderMode(mode) {
        _samples.reserve(MaxSamples);
    }

    static bool LogicOnlyRequested() noexcept {
        const auto* mode = std::getenv("TYE_TEST_STAGE2_RENDER_MODE");
        const auto* trace = std::getenv("TYE_TEST_STAGE2_FRAME_TIMING_TRACE");
        return mode && std::string_view(mode) == "logic-only" && trace && *trace;
    }

    bool IsLogicOnly() const noexcept { return _renderMode == 2; }
    bool SkipsPresentation() const noexcept { return _renderMode == 1 || _renderMode == 2; }
    bool CoalescesPresentation() const noexcept { return _renderMode == 3; }

    static std::uint64_t Now() noexcept {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<
            std::chrono::nanoseconds>(std::chrono::steady_clock::now()
                .time_since_epoch()).count());
    }

    bool Record(Sample sample) noexcept {
        if (_samples.size() == MaxSamples) return false;
        timespec cpu{};
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) != 0) return false;
        sample.ProcessCpuNs = static_cast<std::uint64_t>(cpu.tv_sec) * 1000000000ULL +
            static_cast<std::uint64_t>(cpu.tv_nsec);
        sample.RenderMode = _renderMode;
        _samples.push_back(sample);
        return true;
    }

    ~FrameTimingProbe() {
        if (_samples.empty()) return;
        auto* file = std::fopen(_path.c_str(), "w");
        if (!file) {
            std::fprintf(stderr, "Cannot open frame timing trace: %s\n", _path.c_str());
            return;
        }
        bool ok = std::fprintf(file,
            "frame,ticket,window_sequence,snapshot,width,height,draw_calls,instances,"
            "in_flight,begin_ns,end_ns,process_cpu_ns,render_mode\n") >= 0;
        for (const auto& sample : _samples) {
            ok = (std::fprintf(file, "%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%llu,%llu,%llu,%u\n",
                static_cast<unsigned long long>(sample.Frame),
                static_cast<unsigned long long>(sample.Ticket),
                static_cast<unsigned long long>(sample.WindowSequence),
                static_cast<unsigned long long>(sample.Snapshot),
                sample.Width, sample.Height, sample.DrawCalls, sample.Instances,
                sample.InFlight, static_cast<unsigned long long>(sample.BeginNs),
                static_cast<unsigned long long>(sample.EndNs),
                static_cast<unsigned long long>(sample.ProcessCpuNs), sample.RenderMode) >= 0) && ok;
        }
        if (std::fclose(file) != 0) ok = false;
        if (!ok) std::fprintf(stderr, "Cannot write frame timing trace: %s\n", _path.c_str());
    }

private:
    static constexpr std::size_t MaxSamples = 100000;
    std::string _path;
    std::uint32_t _renderMode = 0;
    std::vector<Sample> _samples;
};

} // namespace tye::window

#endif

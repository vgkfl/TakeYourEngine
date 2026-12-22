#include <Audio/base/AudioWorld.hpp>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

int main(int argc, char**) {
    using namespace tye::audio;
    const auto check = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    World first({7, 1}, {{2, 1}, 1}), second({8, 1}, {{2, 1}, 1});
    if (argc > 1) {
        check(first.OpenDevice() == Unavailable && first.Submit(512) == Unavailable,
              "missing device did not preserve the offline World");
        return 0;
    }
    check(first.OpenDevice() == Ok && first.OpenDevice() == Ok && second.OpenDevice() == Ok,
          "audio device could not open");
    std::array<float, 9600> samples{};
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = .04f * std::sin(6.283185307179586f * 440.f * static_cast<float>(i) / SampleRate);
    ClipHandle clip{};
    VoiceHandle voice{};
    check(second.CreateClip(samples.data(), samples.size(), &clip) == Ok && second.Play(clip, 1, &voice) == Ok,
          "device PCM fixture failed");
    first.Reset();
    AudioStats stats{};
    check(first.Describe(&stats) == Ok && stats.DeviceOpen == 0 && second.Submit(4096) == Ok &&
          second.Submit(4096) == Ok && second.Submit(1408) == Ok,
          "closing one World affected another World device");
    bool drained = false;
    for (int i = 0; i < 100; ++i) {
        check(second.Describe(&stats) == Ok && stats.DeviceOpen == 1 && stats.MixedFrames == 9600,
              "device state/cursor accounting failed");
        if (stats.QueuedFrames == 0) { drained = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(drained, "device did not consume queued PCM within one second");
    const float sample = .01f;
    VoiceParams looping{}; looping.Loop = 1;
    check(second.CreateClip(&sample, 1, &clip) == Ok && second.PlayVoice(clip, &looping, &voice) == Ok,
          "device queue capacity fixture failed");
    bool backpressure = false;
    for (int attempt = 0; attempt < 32; ++attempt) {
        AudioStats before{}, after{};
        check(second.Describe(&before) == Ok, "device queue statistics unavailable");
        const auto status = second.Submit(MaxMixFrames);
        check(second.Describe(&after) == Ok && after.QueuedFrames <= MaxQueuedFrames,
              "device queue exceeded its frame bound");
        if (status == Full) {
            check(after.MixedFrames == before.MixedFrames, "queue rejection advanced voice time");
            backpressure = true;
            break;
        }
        check(status == Ok, "device queue admission failed");
    }
    check(backpressure, "device queue failed to apply bounded backpressure");
    check(second.CloseDevice() == Ok && second.CloseDevice() == Ok && second.OpenDevice() == Ok,
          "device close/reopen failed");
    second.Reset();
    check(second.Play(clip, 1, &voice) == Missing && second.Describe(&stats) == Ok && stats.DeviceOpen == 0,
          "reset retained voice identity or device");
    std::cout << "Two audio Worlds opened independently; 9600 stereo frames consumed; close/reopen/reset passed.\n";
}

#include <Audio/base/AudioWorld.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <thread>

namespace {

using namespace tye::audio;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

constexpr tye::WorldHandle WorldId{7, 3};
constexpr tye::ModuleGenerationOwner Owner{{5, 2}, 11};

void TestMixAndLifecycle() {
    World world(WorldId, Owner);
    const std::array samples{0.25f, -0.5f, 1.f};
    ClipHandle clip{};
    Check(world.CreateClip(samples.data(), samples.size(), &clip) == Ok,
          "clip creation failed");
    VoiceHandle voice{};
    Check(world.Play(clip, 2.f, &voice) == Ok, "voice creation failed");
    std::array<float, 4> output{9, 9, 9, 9};
    Check(world.Mix(output.data(), output.size()) == Ok &&
          output == std::array<float, 4>{0.5f, -1.f, 1.f, 0.f},
          "offline mix, saturation or voice completion failed");
    AudioStats stats{};
    Check(world.Describe(&stats) == Ok && stats.Clips == 1 &&
          stats.Voices == 0 && stats.MixedFrames == 4,
          "mix statistics mismatch");
    Check(world.Stop(voice) == Missing && world.DestroyClip(clip) == Ok &&
          world.Play(clip, 1.f, &voice) == Missing,
          "finished or destroyed identity remained active");
    world.Reset();
    ClipHandle next{};
    Check(world.CreateClip(samples.data(), samples.size(), &next) == Ok &&
          next.Serial > clip.Serial && world.DestroyClip(clip) == Missing,
          "quiesce reused a stale clip identity");
}

void TestIsolationAndFailureState() {
    World world(WorldId, Owner);
    World otherWorld({8, 3}, Owner);
    World otherGeneration(WorldId, {{5, 2}, 12});
    const std::array samples{0.1f, 0.2f};
    ClipHandle clip{};
    Check(world.CreateClip(samples.data(), samples.size(), &clip) == Ok,
          "fixture clip failed");
    VoiceHandle unchanged{};
    unchanged.Serial = 99;
    Check(otherWorld.Play(clip, 1.f, &unchanged) == Invalid &&
          otherGeneration.Play(clip, 1.f, &unchanged) == Invalid &&
          unchanged.Serial == 99, "foreign clip identity accepted");
    std::array invalid{0.2f, std::nanf("")};
    ClipHandle old = clip;
    Check(world.CreateClip(invalid.data(), invalid.size(), &old) == Invalid &&
          old == clip, "invalid clip changed caller output");
    float sentinel = 37;
    Check(world.Mix(&sentinel, MaxMixFrames + 1) == Invalid &&
          sentinel == 37, "rejected mix changed caller output");
    AudioStats stats{};
    Check(world.Describe(&stats) == Ok && stats.Clips == 1 &&
          stats.Voices == 0 && stats.MixedFrames == 0,
          "rejection changed World state");
}

void TestCapacity() {
    World world(WorldId, Owner);
    const float sample = 1;
    ClipHandle clip{};
    for (std::uint32_t i = 0; i < MaxClips; ++i)
        Check(world.CreateClip(&sample, 1, &clip) == Ok,
              "clip capacity under-admitted");
    const auto last = clip;
    Check(world.CreateClip(&sample, 1, &clip) == Full && clip == last,
          "clip capacity over-admitted");
    VoiceHandle voice{};
    for (std::uint32_t i = 0; i < MaxVoices; ++i)
        Check(world.Play(last, 1, &voice) == Ok,
              "voice capacity under-admitted");
    const auto lastVoice = voice;
    Check(world.Play(last, 1, &voice) == Full && voice == lastVoice,
          "voice capacity over-admitted");
    Check(world.DestroyClip(last) == Ok, "clip destruction failed");
    AudioStats stats{};
    Check(world.Describe(&stats) == Ok && stats.Voices == 0,
          "destroy did not stop clip voices");
}

void TestSilenceSparseVoicesAndSumOrder() {
    World batched(WorldId, Owner);
    World split(WorldId, Owner);
    for (auto* world : {&batched, &split}) {
        std::array<float, MaxMixFrames> silence;
        silence.fill(9);
        Check(world->Mix(silence.data(), silence.size()) == Ok &&
              std::all_of(silence.begin(), silence.end(), [](float value) { return value == 0; }),
              "empty mixer did not clear its complete output");
        const std::array a{0.5f, -0.25f, 1e-8f, 0.125f};
        const std::array b{-0.5f, 0.5f};
        const std::array c{1e-8f, 1e-8f, 1e-8f};
        ClipHandle first{}, second{}, third{};
        Check(world->CreateClip(a.data(), a.size(), &first) == Ok &&
              world->CreateClip(b.data(), b.size(), &second) == Ok &&
              world->CreateClip(c.data(), c.size(), &third) == Ok,
              "sparse clip fixture failed");
        VoiceHandle voice{}, hole{};
        Check(world->Play(first, 1, &voice) == Ok &&
              world->Play(second, 1, &hole) == Ok &&
              world->Play(third, 1, &voice) == Ok &&
              world->Stop(hole) == Ok && world->Play(second, 1, &voice) == Ok,
              "voice hole/reuse fixture failed");
    }
    std::array<float, 6> all{}, chunks{};
    Check(batched.Mix(all.data(), all.size()) == Ok &&
          split.Mix(chunks.data(), 2) == Ok && split.Mix(chunks.data() + 2, 4) == Ok &&
          all == chunks && all == std::array<float, 6>{1e-8f, 0.25f, 2e-8f, 0.125f, 0, 0},
          "sparse mixing changed slot sum order, cursors or silent tail");
    AudioStats stats{};
    Check(batched.Describe(&stats) == Ok && stats.Voices == 0 &&
          stats.MixedFrames == MaxMixFrames + 6,
          "silent fast path or completion changed mixed frame accounting");

    std::array<float, MaxMixFrames + 7> zeroGain;
    zeroGain.fill(0.5f);
    ClipHandle clip{};
    VoiceHandle voice{};
    Check(batched.CreateClip(zeroGain.data(), zeroGain.size(), &clip) == Ok &&
          batched.Play(clip, 0, &voice) == Ok,
          "zero-gain voice fixture failed");
    std::array<float, MaxMixFrames> output;
    output.fill(9);
    Check(batched.Mix(output.data(), output.size()) == Ok &&
          std::all_of(output.begin(), output.end(), [](float value) { return value == 0; }) &&
          batched.Describe(&stats) == Ok && stats.Voices == 1,
          "zero-gain active voice did not advance across the first batch");
    std::array<float, 8> tail;
    tail.fill(9);
    Check(batched.Mix(tail.data(), tail.size()) == Ok &&
          std::all_of(tail.begin(), tail.end(), [](float value) { return value == 0; }) &&
          batched.Stop(voice) == Missing && batched.Describe(&stats) == Ok && stats.Voices == 0,
          "zero-gain voice did not complete before the silent tail");
}

void TestConcurrentMixAndVoiceChanges() {
    World world(WorldId, Owner);
    std::array<float, 128> samples;
    samples.fill(0.25f);
    ClipHandle clip{};
    Check(world.CreateClip(samples.data(), samples.size(), &clip) == Ok,
          "concurrent mix clip fixture failed");
    std::atomic<bool> valid{true};
    std::thread mixer([&] {
        std::array<float, 64> output{};
        for (int iteration = 0; iteration < 256; ++iteration) {
            AudioStats stats{};
            if (world.Mix(output.data(), output.size()) != Ok ||
                world.Describe(&stats) != Ok || stats.Clips != 1 || stats.Voices > MaxVoices ||
                !std::all_of(output.begin(), output.end(), [](float value) {
                    return std::isfinite(value) && value >= -1 && value <= 1;
                })) valid.store(false, std::memory_order_relaxed);
        }
    });
    std::thread controller([&] {
        for (int iteration = 0; iteration < 256; ++iteration) {
            VoiceHandle voice{};
            if (world.Play(clip, 1, &voice) != Ok) {
                valid.store(false, std::memory_order_relaxed);
                continue;
            }
            const auto stopped = world.Stop(voice);
            if (stopped != Ok && stopped != Missing) valid.store(false, std::memory_order_relaxed);
        }
    });
    mixer.join(); controller.join();
    AudioStats stats{};
    Check(valid.load() && world.Describe(&stats) == Ok && stats.MixedFrames == 256 * 64 &&
          stats.Voices == 0, "Concurrent voice changes corrupted the active mix snapshot");
}

void TestDenseMixMatchesFrameOrder() {
    World world(WorldId, Owner);
    constexpr std::array<std::uint32_t, 3> lengths{257, 31, 8};
    std::array<std::array<float, 257>, 3> pcm{};
    std::array<ClipHandle, 3> clips{};
    for (std::size_t clip = 0; clip < pcm.size(); ++clip) {
        for (std::size_t frame = 0; frame < pcm[clip].size(); ++frame)
            pcm[clip][frame] = float(int((frame * 73 + clip * 19) % 199) - 99) / 137.f;
        Check(world.CreateClip(pcm[clip].data(), lengths[clip], &clips[clip]) == Ok,
              "dense reference clip fixture failed");
    }
    for (std::uint32_t slot = 0; slot < MaxVoices; ++slot) {
        VoiceHandle handle{};
        Check(world.Play(clips[slot % clips.size()], float(slot + 1) * 0.0137f, &handle) == Ok,
              "dense reference voice fixture failed");
    }
    std::array<float, 300> expected{}, actual{};
    for (std::size_t frame = 0; frame < expected.size(); ++frame) {
        float sum = 0;
        for (std::uint32_t slot = 0; slot < MaxVoices; ++slot) {
            const auto clip = slot % clips.size();
            if (frame < lengths[clip]) sum += pcm[clip][frame] * (float(slot + 1) * 0.0137f);
        }
        expected[frame] = std::clamp(sum, -1.f, 1.f);
    }
    Check(world.Mix(actual.data(), actual.size()) == Ok && actual == expected,
          "block mixer changed frame-order floating-point output");
}

}  // namespace

namespace {
void TestStereoRateLoopSpatialAndRamps() {
    World world(WorldId, Owner);
    ClipHandle clip{};
    VoiceHandle voice{};
    const std::array stereo{.25f, -.5f, .75f, -.25f};
    std::array<float, 8> output{};
    Check(world.CreatePcmClip(stereo.data(), 2, 2, SampleRate, &clip) == Ok &&
          world.Play(clip, 1, &voice) == Ok && world.MixStereo(output.data(), 3) == Ok &&
          std::equal(stereo.begin(), stereo.end(), output.begin()) && output[4] == 0 && output[5] == 0,
          "stereo clip channels or silent tail changed");
    world.Reset();
    const std::array ramp{0.f, 1.f};
    Check(world.CreatePcmClip(ramp.data(), 2, 1, 24000, &clip) == Ok &&
          world.Play(clip, 1, &voice) == Ok && world.Mix(output.data(), 4) == Ok &&
          std::equal(output.begin(), output.begin() + 4, std::array{0.f, .5f, 1.f, 1.f}.begin()),
          "fractional-rate interpolation or end sample failed");
    world.Reset();
    const std::array loop{.25f, .75f};
    VoiceParams params{};
    params.Loop = 1;
    Check(world.CreateClip(loop.data(), 2, &clip) == Ok && world.PlayVoice(clip, &params, &voice) == Ok &&
          world.Mix(output.data(), 4) == Ok && output[0] == .25f && output[1] == .75f && output[2] == .25f && output[3] == .75f,
          "loop boundary failed");
    params.Gain = 0;
    params.RampFrames = 4;
    Check(world.UpdateVoice(voice, &params) == Ok && world.Mix(output.data(), 2) == Ok &&
          output[0] == .1875f && output[1] == .375f && world.Mix(output.data(), 2) == Ok &&
          output[0] == .0625f && output[1] == 0, "gain ramp depended on mix block boundaries");
    world.Reset();
    const float one = 1;
    params = {};
    params.Loop = 1;
    params.SpatialBlend = 1;
    params.Position = {5, 0, 0};
    params.MinDistance = 0;
    params.MaxDistance = 10;
    params.RampFrames = 0;
    Check(world.CreateClip(&one, 1, &clip) == Ok && world.PlayVoice(clip, &params, &voice) == Ok &&
          world.MixStereo(output.data(), 1) == Ok && std::abs(output[0]) < 1e-6f && std::abs(output[1] - .5f) < 1e-6f,
          "spatial attenuation or equal-power right pan failed");
    params.Position.X = -5;
    Check(world.UpdateVoice(voice, &params) == Ok && world.MixStereo(output.data(), 1) == Ok &&
          std::abs(output[0] - .5f) < 1e-6f && output[1] == 0, "left spatial pan failed");
    Listener listener{};
    listener.Position.X = -100;
    Check(world.SetListener(&listener) == Ok && world.MixStereo(output.data(), 1) == Ok &&
          output[0] == 0 && output[1] == 0, "far sound was not attenuated");
    auto invalid = params;
    invalid.Pitch = std::nanf("");
    Check(world.UpdateVoice(voice, &invalid) == Invalid && world.Stop(voice) == Ok &&
          world.UpdateVoice(voice, &params) == Missing, "voice input/stale-handle validation failed");
}

void TestStreamingBackpressureAndDsp() {
    World world(WorldId, Owner);
    ClipHandle stream{};
    VoiceHandle voice{}, sentinel{};
    sentinel.Serial = 909;
    Check(world.CreateStream(1, SampleRate, &stream) == Ok, "stream creation failed");
    const std::array first{.1f, .2f, .3f};
    const std::array last{.4f, .5f};
    Check(world.AppendStream(stream, first.data(), 3, 0) == Ok && world.Play(stream, 1, &voice) == Ok &&
          world.Play(stream, 1, &sentinel) == Full && sentinel.Serial == 909,
          "stream admitted more than one reader");
    std::array<float, 5> output{};
    AudioStats stats{};
    Check(world.Mix(output.data(), 5) == Ok && output == std::array{.1f, .2f, .3f, 0.f, 0.f} &&
          world.Describe(&stats) == Ok && stats.UnderrunFrames == 2 && stats.Voices == 1,
          "underflow lost cursor or retired an unfinished stream");
    Check(world.AppendStream(stream, last.data(), 2, 1) == Ok && world.Mix(output.data(), 3) == Ok &&
          output[0] == .4f && output[1] == .5f && output[2] == 0 && world.Stop(voice) == Missing &&
          world.AppendStream(stream, last.data(), 2, 0) == Invalid,
          "stream EOS or underflow recovery failed");
    world.Reset();
    std::array<float, MaxClipFrames> ring{};
    ring.fill(.125f);
    Check(world.CreateStream(1, SampleRate, &stream) == Ok &&
          world.AppendStream(stream, ring.data(), ring.size(), 0) == Ok &&
          world.AppendStream(stream, last.data(), 2, 0) == Full && world.Play(stream, 1, &voice) == Ok,
          "stream capacity did not apply backpressure");
    std::array<float, MaxMixFrames * 2> mixed{};
    Check(world.MixStereo(mixed.data(), MaxMixFrames) == Ok &&
          world.AppendStream(stream, ring.data(), MaxMixFrames, 1) == Ok,
          "consumed stream pages were not reusable");
    std::uint32_t remaining = MaxClipFrames;
    while (remaining) {
        const auto frames = std::min(remaining, MaxMixFrames);
        Check(world.MixStereo(mixed.data(), frames) == Ok &&
              std::all_of(mixed.begin(), mixed.begin() + frames * 2, [](float value) { return value == .125f; }),
              "stream ring wrap corrupted its sample sequence");
        remaining -= frames;
    }
    Check(world.Describe(&stats) == Ok && stats.Voices == 0, "wrapped EOS did not retire");
    world.Reset();
    for (std::size_t i = 0; i < ring.size(); ++i) ring[i] = i % 2 ? -.5f : .5f;
    ClipHandle clip{};
    Check(world.CreateClip(ring.data(), ring.size(), &clip) == Ok && world.Play(clip, 1, &voice) == Ok,
          "filter fixture failed");
    OutputSettings settings{};
    settings.LowPassHz = 1000;
    Check(world.ConfigureOutput(&settings) == Ok && world.Mix(mixed.data(), 512) == Ok &&
          std::all_of(mixed.begin() + 128, mixed.begin() + 512, [](float value) {
              return std::isfinite(value) && std::abs(value) < .01f;
          }), "biquad did not reject high-frequency signal");
    world.Reset();
    ring.fill(1);
    Check(world.CreateClip(ring.data(), ring.size(), &clip) == Ok && world.Play(clip, 1, &voice) == Ok,
          "compressor fixture failed");
    settings = {};
    settings.ThresholdDb = -12;
    settings.Ratio = 4;
    settings.AttackMillis = .1f;
    Check(world.ConfigureOutput(&settings) == Ok && world.MixStereo(mixed.data(), 512) == Ok &&
          mixed[1022] > .34f && mixed[1022] < .37f && mixed[1022] == mixed[1023],
          "compressor threshold, ratio or stereo linking failed");
    settings.LowPassHz = std::nanf("");
    Check(world.ConfigureOutput(&settings) == Invalid && world.Submit(0) == Invalid &&
          world.Submit(1) == Unavailable, "invalid DSP/device input accepted");
}
} // namespace

int main() {
    TestMixAndLifecycle();
    TestIsolationAndFailureState();
    TestCapacity();
    TestSilenceSparseVoicesAndSumOrder();
    TestConcurrentMixAndVoiceChanges();
    TestDenseMixMatchesFrameOrder();
    TestStereoRateLoopSpatialAndRamps();
    TestStreamingBackpressureAndDsp();
}

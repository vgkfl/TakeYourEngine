#include "ClipSampler.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace tye::animation {

class PreparedClip final {
public:
    ClipInfo Info;
    std::vector<Track> Tracks;
    std::vector<Sample> Samples;
    Sample RootStart, RootEnd;
    Quat RootInverseStart, CycleRotation;
};

namespace {

// The common skeleton fits a bounded call-local buffer. Larger accepted clips
// retain the existing heap fallback; no TLS or shared mutable clip state escapes.
class PoseScratch final {
    std::array<Sample, 256> _small;
    std::vector<Sample> _large;
public:
    explicit PoseScratch(std::uint32_t count) {
        if (count > _small.size()) _large.resize(count);
    }
    Sample* Data() noexcept { return _large.empty() ? _small.data() : _large.data(); }
};

bool Finite(const Vec3& value) noexcept {
    return std::isfinite(value.X) && std::isfinite(value.Y) &&
           std::isfinite(value.Z);
}

bool Finite(const Quat& value) noexcept {
    const double norm = static_cast<double>(value.X) * value.X +
        static_cast<double>(value.Y) * value.Y + static_cast<double>(value.Z) * value.Z +
        static_cast<double>(value.W) * value.W;
    return std::isfinite(norm) && norm >= 1e-24;
}

bool Finite(const Sample& value) noexcept {
    return std::isfinite(value.TimeSeconds) && Finite(value.Translation) &&
           Finite(value.Rotation) && Finite(value.Scale);
}

Quat Normalize(const Quat& value) noexcept;

bool Valid(const ClipReader& clip, PreparedClip& prepared) {
    const auto& info = clip.Info;
    if (!std::isfinite(info.DurationSeconds) ||
        info.DurationSeconds <= 0.0f || info.BoneCount == 0 ||
        info.BoneCount > 1'000'000 || clip.TrackCount != info.BoneCount ||
        clip.SampleCount < clip.TrackCount || clip.SampleCount > 16'000'000 ||
        info.RootMotionBoneIndex < 0 ||
        static_cast<std::uint32_t>(info.RootMotionBoneIndex) >= info.BoneCount ||
        !Finite(info.CycleDelta) || !clip.Context ||
        !clip.ReadTrack || !clip.ReadSample) {
        return false;
    }
    prepared.Info = info;
    prepared.Tracks.resize(info.BoneCount);
    prepared.Samples.reserve(static_cast<std::size_t>(clip.SampleCount));
    std::vector<bool> seen(info.BoneCount);
    std::uint64_t next = 0;
    for (std::uint64_t index = 0; index < clip.TrackCount; ++index) {
        Track track;
        if (!clip.ReadTrack(clip.Context, index, &track) ||
            track.BoneIndex >= info.BoneCount || seen[track.BoneIndex] ||
            track.FirstSample != next || track.SampleCount == 0 ||
            track.SampleCount > clip.SampleCount - next) {
            return false;
        }
        seen[track.BoneIndex] = true;
        prepared.Tracks[track.BoneIndex] = track;
        float previous = -1.0f;
        for (std::uint64_t sampleIndex = next;
             sampleIndex < next + track.SampleCount; ++sampleIndex) {
            Sample sample;
            if (!clip.ReadSample(clip.Context, sampleIndex, &sample) ||
                !Finite(sample) || sample.TimeSeconds < previous ||
                sample.TimeSeconds > info.DurationSeconds) {
                return false;
            }
            if (sampleIndex == next && sample.TimeSeconds != 0.0f)
                return false;
            if (sampleIndex + 1 == next + track.SampleCount &&
                sample.TimeSeconds != info.DurationSeconds)
                return false;
            sample.Rotation = Normalize(sample.Rotation);
            prepared.Samples.push_back(sample);
            previous = sample.TimeSeconds;
        }
        next += track.SampleCount;
    }
    return next == clip.SampleCount &&
           prepared.Samples.size() == clip.SampleCount;
}

bool ReadPreparedSample(void* context, std::uint64_t index,
                        Sample* output) noexcept {
    const auto& clip = *static_cast<const PreparedClip*>(context);
    if (!output || index >= clip.Samples.size()) return false;
    *output = clip.Samples[static_cast<std::size_t>(index)];
    return true;
}

ClipReader PreparedReader(const PreparedClip& clip) noexcept {
    return {clip.Info, clip.Tracks.size(), clip.Samples.size(),
            const_cast<PreparedClip*>(&clip), nullptr, &ReadPreparedSample};
}

Vec3 Lerp(const Vec3& a, const Vec3& b, float t) noexcept {
    return {a.X + (b.X - a.X) * t,
            a.Y + (b.Y - a.Y) * t,
            a.Z + (b.Z - a.Z) * t};
}

Quat Normalize(const Quat& value) noexcept {
    const double length = std::sqrt(
        static_cast<double>(value.X) * value.X +
        static_cast<double>(value.Y) * value.Y +
        static_cast<double>(value.Z) * value.Z +
        static_cast<double>(value.W) * value.W);
    if (length < 1e-12 ||
        !std::isfinite(length)) return {};
    return {static_cast<float>(value.X / length), static_cast<float>(value.Y / length),
            static_cast<float>(value.Z / length), static_cast<float>(value.W / length)};
}

Quat Multiply(const Quat& a, const Quat& b) noexcept {
    return Normalize({
        a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
        a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
        a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
        a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z});
}

Quat Inverse(const Quat& value) noexcept {
    const auto normalized = Normalize(value);
    return {-normalized.X, -normalized.Y, -normalized.Z, normalized.W};
}

Quat Slerp(Quat a, Quat b, float t) noexcept {
    a = Normalize(a);
    b = Normalize(b);
    float dot = a.X * b.X + a.Y * b.Y + a.Z * b.Z + a.W * b.W;
    if (dot < 0.0f) {
        b = {-b.X, -b.Y, -b.Z, -b.W};
        dot = -dot;
    }
    if (dot > 0.9995f) {
        return Normalize({a.X + (b.X - a.X) * t,
                          a.Y + (b.Y - a.Y) * t,
                          a.Z + (b.Z - a.Z) * t,
                          a.W + (b.W - a.W) * t});
    }
    const auto angle = std::acos(std::clamp(dot, -1.0f, 1.0f));
    const auto sine = std::sin(angle);
    const auto left = std::sin((1.0f - t) * angle) / sine;
    const auto right = std::sin(t * angle) / sine;
    return Normalize({a.X * left + b.X * right,
                      a.Y * left + b.Y * right,
                      a.Z * left + b.Z * right,
                      a.W * left + b.W * right});
}

Quat Power(Quat base, std::uint64_t exponent) noexcept {
    Quat result;
    while (exponent != 0) {
        if ((exponent & 1u) != 0) result = Multiply(base, result);
        exponent >>= 1u;
        if (exponent != 0) base = Multiply(base, base);
    }
    return result;
}

bool SampleAt(const ClipReader& clip, const Track& track,
              float seconds, Sample& output) noexcept {
    std::uint64_t first = track.FirstSample;
    std::uint64_t last = first + track.SampleCount;
    while (first < last) {
        const auto middle = first + (last - first) / 2;
        Sample sample;
        if (!clip.ReadSample(clip.Context, middle, &sample)) return false;
        if (sample.TimeSeconds < seconds) first = middle + 1;
        else last = middle;
    }
    const auto begin = static_cast<std::uint64_t>(track.FirstSample);
    const auto end = begin + track.SampleCount;
    if (first == begin)
        return clip.ReadSample(clip.Context, first, &output);
    if (first == end)
        return clip.ReadSample(clip.Context, end - 1, &output);
    Sample left, right;
    if (!clip.ReadSample(clip.Context, first - 1, &left) ||
        !clip.ReadSample(clip.Context, first, &right)) return false;
    const auto span = right.TimeSeconds - left.TimeSeconds;
    const auto alpha = span > 0.0f ?
        (seconds - left.TimeSeconds) / span : 0.0f;
    output = {seconds, Lerp(left.Translation, right.Translation, alpha),
              Slerp(left.Rotation, right.Rotation, alpha),
              Lerp(left.Scale, right.Scale, alpha)};
    return Finite(output);
}

struct TimePoint final {
    std::uint64_t Cycles = 0;
    float Phase = 0.0f;
};

bool SplitTime(double seconds, float duration, TimePoint& output) noexcept {
    const auto cycles = std::floor(seconds / duration);
    if (cycles < 0.0 ||
        cycles >= static_cast<double>(std::numeric_limits<std::uint64_t>::max()))
        return false;
    output.Cycles = static_cast<std::uint64_t>(cycles);
    auto phase = seconds - cycles * duration;
    if (phase >= duration) {
        phase = 0.0;
        ++output.Cycles;
    }
    output.Phase = static_cast<float>(phase);
    return true;
}

}  // namespace

PreparedClipPtr PrepareClip(const ClipReader& clip) noexcept {
    try {
        auto prepared = std::make_shared<PreparedClip>();
        if (!Valid(clip, *prepared)) return {};
        const auto reader = PreparedReader(*prepared);
        const auto& root = prepared->Tracks[prepared->Info.RootMotionBoneIndex];
        if (!SampleAt(reader, root, 0, prepared->RootStart) ||
            !SampleAt(reader, root, prepared->Info.DurationSeconds, prepared->RootEnd)) return {};
        prepared->RootInverseStart = Inverse(prepared->RootStart.Rotation);
        prepared->CycleRotation = Multiply(prepared->RootEnd.Rotation, prepared->RootInverseStart);
        return prepared;
    } catch (...) {
        return {};
    }
}

bool SampleMotion(const PreparedClip& prepared, double previousSeconds,
                  double currentSeconds, MotionFrame& output) noexcept {
    const auto clip = PreparedReader(prepared);
    if (!std::isfinite(previousSeconds) || !std::isfinite(currentSeconds) ||
        previousSeconds < 0.0 || currentSeconds < previousSeconds ||
        !output.LocalPose || output.PoseCapacity < clip.Info.BoneCount)
        return false;
    try {
        const auto& tracks = prepared.Tracks;
        TimePoint previous, current;
        if (!SplitTime(previousSeconds, clip.Info.DurationSeconds, previous) ||
            !SplitTime(currentSeconds, clip.Info.DurationSeconds, current))
            return false;

        PoseScratch scratch(clip.Info.BoneCount);
        auto* pose = scratch.Data();
        for (std::uint32_t bone = 0; bone < clip.Info.BoneCount; ++bone) {
            if (!SampleAt(clip, tracks[bone], current.Phase, pose[bone]))
                return false;
        }
        const auto& root = tracks[clip.Info.RootMotionBoneIndex];
        const auto& start = prepared.RootStart;
        const auto& end = prepared.RootEnd;
        const auto& after = pose[clip.Info.RootMotionBoneIndex];
        Sample before;
        if (previous.Phase == current.Phase) before = after;
        else if (previous.Phase == 0) before = start;
        else if (!SampleAt(clip, root, previous.Phase, before)) return false;
        const double cycles = static_cast<double>(current.Cycles) -
                              static_cast<double>(previous.Cycles);
        const double deltaX = static_cast<double>(after.Translation.X - before.Translation.X) +
                              cycles * (end.Translation.X - start.Translation.X);
        const double deltaZ = static_cast<double>(after.Translation.Z - before.Translation.Z) +
                              cycles * (end.Translation.Z - start.Translation.Z);
        if (!std::isfinite(deltaX) || !std::isfinite(deltaZ) ||
            std::abs(deltaX) > std::numeric_limits<float>::max() ||
            std::abs(deltaZ) > std::numeric_limits<float>::max()) return false;

        const auto& cycleRotation = prepared.CycleRotation;
        const auto beforeRotation = Multiply(
            Power(cycleRotation, previous.Cycles),
            Multiply(before.Rotation, prepared.RootInverseStart));
        const auto afterRotation = Multiply(
            Power(cycleRotation, current.Cycles),
            Multiply(after.Rotation, prepared.RootInverseStart));
        const auto deltaRotation = Multiply(afterRotation, Inverse(beforeRotation));
        if (!Finite(deltaRotation)) return false;

        auto& visualRoot = pose[clip.Info.RootMotionBoneIndex];
        visualRoot.Translation.X = start.Translation.X;
        visualRoot.Translation.Z = start.Translation.Z;
        visualRoot.Rotation = start.Rotation;
        std::copy_n(pose, clip.Info.BoneCount, output.LocalPose);
        output.PoseCount = clip.Info.BoneCount;
        output.DeltaMeters = {static_cast<float>(deltaX), 0.0f,
                              static_cast<float>(deltaZ)};
        output.DeltaRotation = deltaRotation;
        return true;
    } catch (...) {
        return false;
    }
}

bool SampleMotion(const ClipReader& clip, double previousSeconds,
                  double currentSeconds, MotionFrame& output) noexcept {
    if (!std::isfinite(previousSeconds) || !std::isfinite(currentSeconds) ||
        previousSeconds < 0.0 || currentSeconds < previousSeconds ||
        !output.LocalPose || output.PoseCapacity < clip.Info.BoneCount)
        return false;
    const auto prepared = PrepareClip(clip);
    return prepared && SampleMotion(*prepared, previousSeconds,
                                    currentSeconds, output);
}

bool BlendMotionFrames(const MotionFrame& source, const MotionFrame& target,
                       float targetWeight, MotionFrame& output) noexcept {
    if (!std::isfinite(targetWeight) || targetWeight < 0.0f ||
        targetWeight > 1.0f || !source.LocalPose || !target.LocalPose ||
        !output.LocalPose || source.PoseCount == 0 ||
        source.PoseCount > 1'000'000 ||
        source.PoseCount != target.PoseCount ||
        source.PoseCount > source.PoseCapacity ||
        target.PoseCount > target.PoseCapacity ||
        output.PoseCapacity < source.PoseCount ||
        !Finite(source.DeltaMeters) || !Finite(target.DeltaMeters) ||
        !Finite(source.DeltaRotation) || !Finite(target.DeltaRotation))
        return false;

    try {
        PoseScratch scratch(source.PoseCount);
        auto* blended = scratch.Data();
        for (std::uint32_t bone = 0; bone < source.PoseCount; ++bone) {
            const auto& a = source.LocalPose[bone];
            const auto& b = target.LocalPose[bone];
            if (!Finite(a) || !Finite(b)) return false;
            Sample sample{
                a.TimeSeconds + (b.TimeSeconds - a.TimeSeconds) * targetWeight,
                Lerp(a.Translation, b.Translation, targetWeight),
                Slerp(a.Rotation, b.Rotation, targetWeight),
                Lerp(a.Scale, b.Scale, targetWeight)};
            if (!Finite(sample)) return false;
            blended[bone] = sample;
        }
        const auto delta = Lerp(source.DeltaMeters, target.DeltaMeters,
                                targetWeight);
        const auto rotation = Slerp(source.DeltaRotation,
                                    target.DeltaRotation, targetWeight);
        if (!Finite(delta) || !Finite(rotation)) return false;
        std::copy_n(blended, source.PoseCount, output.LocalPose);
        output.PoseCount = source.PoseCount;
        output.DeltaMeters = delta;
        output.DeltaRotation = rotation;
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace tye::animation

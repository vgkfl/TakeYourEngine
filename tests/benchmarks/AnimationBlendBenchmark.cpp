#include <Animation/core/ClipSampler.hpp>

#include <chrono>
#include <cstdio>
#include <vector>

int main() {
    constexpr std::size_t BoneCount = 138;
    constexpr int Iterations = 100'000;
    std::vector<tye::animation::Sample> sourcePose(BoneCount);
    std::vector<tye::animation::Sample> targetPose(BoneCount);
    std::vector<tye::animation::Sample> outputPose(BoneCount);
    for (std::size_t i = 0; i < BoneCount; ++i) {
        sourcePose[i].Translation = {static_cast<float>(i), 0.0f, 0.0f};
        targetPose[i].Translation = {static_cast<float>(i), 1.0f, 1.0f};
        targetPose[i].Rotation = {0.0f, 0.38268343f, 0.0f, 0.92387953f};
    }
    tye::animation::MotionFrame source{sourcePose.data(), BoneCount, BoneCount,
                                       {0.0f, 0.0f, 0.0f}, {}};
    tye::animation::MotionFrame target{targetPose.data(), BoneCount, BoneCount,
                                       {0.1f, 0.0f, 0.2f}, {}};
    tye::animation::MotionFrame output{outputPose.data(), BoneCount, 0, {}, {}};
    double checksum = 0.0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < Iterations; ++i) {
        const float weight = static_cast<float>((i % 8) + 1) / 9.0f;
        if (!tye::animation::BlendMotionFrames(source, target, weight, output))
            return 1;
        checksum += output.LocalPose[i % BoneCount].Translation.Y;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto microseconds = std::chrono::duration<double, std::micro>(
        elapsed).count() / Iterations;
    std::printf("bones=%zu iterations=%d blend_us=%.3f checksum=%.3f\n",
                BoneCount, Iterations, microseconds, checksum);
    return 0;
}

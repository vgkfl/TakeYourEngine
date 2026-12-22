#include <Render/include/Support/tye/render/CameraMath.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

template <typename Callback>
double NanosecondsPerSphere(const std::vector<std::array<float, 3>>& centers,
                            std::uint32_t passes, Callback&& callback,
                            std::uint64_t& visibleCount) {
    const auto begin = std::chrono::steady_clock::now();
    std::uint64_t count = 0;
    for (std::uint32_t pass = 0; pass < passes; ++pass)
        for (const auto& center : centers) {
            bool visible = false;
            if (!callback(center, visible)) return -1;
            count += visible;
        }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    visibleCount = count;
    return std::chrono::duration<double, std::nano>(elapsed).count() /
           (double(centers.size()) * passes);
}

} // namespace

int main() {
    tye::render::CameraPose pose{};
    pose.Forward = {0, 0, 1};
    tye::render::CameraLens lens{};
    lens.Aspect = 16.0f / 9.0f;
    lens.Near = 0.1f;
    lens.Far = 250.0f;
    std::array<float, 16> matrix{};
    tye::render::Frustum frustum{};
    if (!tye::render::BuildClipFromWorld(pose, lens, matrix) ||
        !tye::render::BuildFrustum(matrix, frustum)) return 1;

    std::vector<std::array<float, 3>> centers;
    centers.reserve(10000);
    for (std::uint32_t i = 0; i < 10000; ++i)
        centers.push_back({float(int(i % 200) - 100),
                           float(int((i / 200) % 50) - 25),
                           float((i * 37) % 300) + 1});
    constexpr std::uint32_t passes = 200;
    std::uint64_t singleCount = 0, preparedCount = 0;
    const auto single = NanosecondsPerSphere(centers, passes,
        [&](const auto& center, bool& visible) {
            return tye::render::SphereInView(matrix, center, 1.0f, visible);
        }, singleCount);
    const auto prepared = NanosecondsPerSphere(centers, passes,
        [&](const auto& center, bool& visible) {
            return tye::render::SphereInFrustum(frustum, center, 1.0f, visible);
        }, preparedCount);
    if (single < 0 || prepared < 0 || singleCount != preparedCount) return 2;
    std::printf("spheres=%zu passes=%u visible=%llu single_ns=%.2f prepared_ns=%.2f\n",
        centers.size(), passes,
        static_cast<unsigned long long>(preparedCount), single, prepared);
}

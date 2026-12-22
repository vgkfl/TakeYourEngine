#pragma once
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Render/include/Data/tye/render/Lighting.hpp>
#include <array>
#include <filesystem>
#include <vector>

struct SceneSnapshot {
    std::uint32_t entities = 0;
    std::vector<TyeTransformTrsV3> cubes;
    std::vector<std::pair<TyeTransformTrsV3, tye::render::Light>> lights;
    std::array<float, 3> color{};
};

SceneSnapshot LoadScene(const std::filesystem::path& assets);

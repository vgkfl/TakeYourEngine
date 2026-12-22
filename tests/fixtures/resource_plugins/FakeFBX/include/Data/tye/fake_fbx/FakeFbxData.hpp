#ifndef TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_FBX_DATA_HPP
#define TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_FBX_DATA_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace tye::fake_data {

struct RuntimeUploadState final {
    std::uint64_t Token = 0;
};

struct Vertex final {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

struct Mesh final {
    static constexpr const char* TyeStableTypeName = "tye.fake.mesh";

    std::string Label;
    std::vector<Vertex> Vertices;
    std::vector<std::uint32_t> Indices;

    RuntimeUploadState UploadState;
};

struct Animation final {
    static constexpr const char* TyeStableTypeName = "tye.fake.animation";

    std::string Label;
    std::vector<float> Keyframes;
};

}  // namespace tye::fake_data

#endif  // TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_FBX_DATA_HPP

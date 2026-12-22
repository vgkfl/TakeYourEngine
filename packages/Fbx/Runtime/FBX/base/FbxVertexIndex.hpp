#ifndef TYE_FBX_PRIVATE_VERTEX_INDEX_HPP
#define TYE_FBX_PRIVATE_VERTEX_INDEX_HPP

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "FBX/include/Data/tye/fbx/FbxData.hpp"

namespace tye::fbx_private {

struct VertexIdentity final {
    std::array<std::uint32_t, 17> Words{};
    bool operator==(const VertexIdentity&) const = default;
};

inline VertexIdentity IdentifyVertex(const fbx_data::Vertex& vertex,
                                     std::uint32_t controlPoint) noexcept {
    auto bits = [](float value) { return std::bit_cast<std::uint32_t>(value); };
    return {{controlPoint,
        bits(vertex.Position.X), bits(vertex.Position.Y), bits(vertex.Position.Z),
        bits(vertex.Normal.X), bits(vertex.Normal.Y), bits(vertex.Normal.Z),
        bits(vertex.TexCoord.X), bits(vertex.TexCoord.Y),
        vertex.BoneIndices[0], vertex.BoneIndices[1],
        vertex.BoneIndices[2], vertex.BoneIndices[3],
        bits(vertex.BoneWeights[0]), bits(vertex.BoneWeights[1]),
        bits(vertex.BoneWeights[2]), bits(vertex.BoneWeights[3])}};
}

struct VertexIdentityHash final {
    std::size_t operator()(const VertexIdentity& identity) const noexcept {
        std::uint64_t hash = 14695981039346656037ull;
        for (const auto word : identity.Words) {
            hash ^= word;
            hash *= 1099511628211ull;
        }
        return static_cast<std::size_t>(hash);
    }
};

// One table per source mesh node: preserve control-point ownership and every
// emitted attribute bit, including material-specific UV transforms and skinning.
class VertexIndex final {
public:
    VertexIndex(std::vector<fbx_data::Vertex>& vertices, std::size_t limit,
                std::size_t sourceCorners)
        : _vertices(vertices), _limit(limit) {
        if (_vertices.size() > _limit) throw std::runtime_error("FBX vertex limit exceeded");
        _indices.reserve(std::min(sourceCorners, _limit - _vertices.size()));
    }

    std::uint32_t Insert(const fbx_data::Vertex& vertex, std::uint32_t controlPoint) {
        const auto identity = IdentifyVertex(vertex, controlPoint);
        if (const auto found = _indices.find(identity); found != _indices.end()) {
            return found->second;
        }
        if (_vertices.size() >= _limit) throw std::runtime_error("FBX vertex limit exceeded");
        const auto index = static_cast<std::uint32_t>(_vertices.size());
        _vertices.push_back(vertex);
        try {
            _indices.emplace(identity, index);
        } catch (...) {
            _vertices.pop_back();
            throw;
        }
        return index;
    }

private:
    std::vector<fbx_data::Vertex>& _vertices;
    std::size_t _limit;
    std::unordered_map<VertexIdentity, std::uint32_t, VertexIdentityHash> _indices;
};

} // namespace tye::fbx_private

#endif

#ifndef TYE_RENDER_METAL_PASS_GRAPH_HPP
#define TYE_RENDER_METAL_PASS_GRAPH_HPP

#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <Render/include/Interface/tye/render/GpuGraph.hpp>

namespace tye::render::metal {
struct CompiledGpuGraph final {
    std::uint64_t Identity = 0, Version = 0;
    std::vector<GpuResource> Resources;
    std::vector<GpuBufferResource> Buffers;
    std::vector<BufferBinding> Sharing;
    std::vector<GpuPass> Passes; // Compiled execution order.
    std::vector<std::uint64_t> InputProducers; // Earlier pass bits for current resource reads.
    // Physical texture owner in Resources. Only equal, single-sample frame
    // textures with disjoint lifetimes may use the same allocation.
    std::vector<unsigned> TextureOwners;
    bool UsesRetainedOutputs = false;
    struct Program final {
        GpuProgramFormat Format;
        std::string Bytes;
        friend bool operator==(const Program&, const Program&) = default;
    };
    std::map<std::uint32_t, Program> Shaders;
    bool Same(const CompiledGpuGraph&) const noexcept;
};
bool CompileGpuGraph(const GpuGraphView&, CompiledGpuGraph&, bool ordered = false) noexcept;

using ResourceId = std::uint32_t;
using PassId = std::uint32_t;

struct Pass final {
    PassId Id = 0;
    std::vector<ResourceId> Reads;
    std::vector<ResourceId> Writes;
    std::vector<PassId> DependsOn;
};

// Pass order is a consequence of explicit dependencies, never an event number.
class PassGraph final {
public:
    bool Add(Pass pass);
    bool Compile(std::vector<PassId>& order) const;

private:
    std::vector<Pass> _passes;
};

} // namespace tye::render::metal

#endif

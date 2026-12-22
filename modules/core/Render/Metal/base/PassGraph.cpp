#include "PassGraph.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace tye::render::metal {
bool CompiledGpuGraph::Same(const CompiledGpuGraph& other) const noexcept {
    return Identity == other.Identity && Version == other.Version &&
           Resources == other.Resources && Buffers == other.Buffers && Sharing == other.Sharing &&
           Passes == other.Passes && Shaders == other.Shaders;
}

bool CompileGpuGraph(const GpuGraphView& input, CompiledGpuGraph& output, bool ordered) noexcept {
    try {
        if (!ValidGraphSize(input.StructSize) || !input.Identity || !input.Version ||
            !input.Resources || !input.Passes || !input.ResourceCount || !input.PassCount ||
            input.ResourceCount > MaxGpuResources || input.PassCount > MaxGpuPasses ||
            input.BufferCount > MaxGpuBuffers || (input.BufferCount && (!input.Buffers || !ordered)) ||
            input.ShaderCount > MaxGpuPrograms || (input.ShaderCount && !input.Shaders)) return false;
        CompiledGpuGraph candidate;
        candidate.Identity=input.Identity; candidate.Version=input.Version;
        candidate.Resources.assign(input.Resources,input.Resources+input.ResourceCount);
        if (input.BufferCount) candidate.Buffers.assign(input.Buffers,input.Buffers+input.BufferCount);
        for (unsigned i = 0; i < input.ShaderCount; ++i) {
            const auto& shader = input.Shaders[i];
            if (!shader.Id || !shader.Source || !shader.SourceBytes) return false;
            switch (shader.Format) {
                case GpuProgramFormat::MetalSource:
                case GpuProgramFormat::MetalMeshDeformationV1:
                    if (shader.SourceBytes > MaxFullscreenShaderBytes ||
                        std::memchr(shader.Source,0,shader.SourceBytes)) return false;
                    break;
                case GpuProgramFormat::MetalFullscreenLibrary:
                    if (shader.SourceBytes < 4 || shader.SourceBytes > MaxFullscreenLibraryBytes ||
                        std::memcmp(shader.Source,"MTLB",4) != 0) return false;
                    break;
                default: return false;
            }
            if (!candidate.Shaders.try_emplace(shader.Id,CompiledGpuGraph::Program{
                shader.Format,std::string(shader.Source,shader.SourceBytes)}).second) return false;
        }
        std::unordered_set<std::uint32_t> usedShaders;
        std::unordered_set<std::uint32_t> historyWriters;
        std::unordered_map<std::uint32_t,GpuResource> resources;
        std::unordered_set<std::uint32_t> retained, retainedWriters;
        unsigned targets=0, outputs=0, shadows=0, historyCount=0;
        std::uint64_t fixedBytes=0,sampleBytes=0;
        for (const auto& r : candidate.Resources) {
            if (!r.Id || !resources.emplace(r.Id,r).second || bool(r.Width)!=bool(r.Height) ||
                r.Width>8192 || r.Height>8192 || r.ScaleDivisor == 0 || r.ScaleDivisor > 64 ||
                (r.Width && r.ScaleDivisor != 1)) return false;
            switch (r.Format) {
                case GpuFormat::TargetColor:
                    ++targets;
                    if (r.Width || r.ScaleDivisor != 1) return false;
                    break;
                case GpuFormat::Color8:
                case GpuFormat::Depth32:
                case GpuFormat::R32Float:
                case GpuFormat::Rgba16Float:
                    break;
                default: return false;
            }
            unsigned copies = 1;
            if (r.Storage == GpuStorage::History) {
                if (!ordered || (r.Format != GpuFormat::R32Float && r.Format != GpuFormat::Rgba16Float))
                    return false;
                ++historyCount;
                copies = 2;
            } else if (r.Storage == GpuStorage::Retained) {
                if (!ordered || r.Format == GpuFormat::TargetColor) return false;
                retained.insert(r.Id);
            } else if (r.Storage == GpuStorage::FrameMsaa2) {
                if (!ordered || (r.Format!=GpuFormat::Rgba16Float && r.Format!=GpuFormat::Depth32)) return false;
                sampleBytes+=std::uint64_t{r.Width}*r.Height*2*(r.Format==GpuFormat::Rgba16Float?8:4);
            } else if (r.Storage != GpuStorage::Frame) {
                return false;
            }
            fixedBytes+=std::uint64_t{r.Width}*r.Height*copies*(r.Format == GpuFormat::Rgba16Float ? 8 : 4);
        }
        std::unordered_map<std::uint32_t,GpuBufferResource> buffers;
        std::unordered_set<unsigned> imports, exports, written;
        std::unordered_set<std::uint64_t> keys;
        candidate.Sharing.resize(candidate.Buffers.size());
        if (input.StructSize==sizeof(ScopedGpuGraph)) {
            const auto& scoped=*reinterpret_cast<const ScopedGpuGraph*>(&input);
            std::copy_n(scoped.Bindings,input.BufferCount,candidate.Sharing.begin());
        }
        for (const auto& buffer : candidate.Buffers) {
            const auto binding=candidate.Sharing[&buffer-candidate.Buffers.data()];
            if (binding.Domain!=BufferDomain::View) {
                if (binding.Domain>BufferDomain::Shared || binding.Role>BufferRole::ClearOnExit ||
                    binding.Pressure>BufferPressure::Expand || buffer.Storage!=GpuStorage::Frame ||
                    !binding.Key || !keys.insert(binding.Key).second) return false;
                if (binding.Role==BufferRole::Write) exports.insert(buffer.Id);
                else imports.insert(buffer.Id);
                fixedBytes+=std::uint64_t{buffer.ElementCount}*buffer.Stride*(binding.Pressure==BufferPressure::Expand?2:1);
            } else if (binding!=BufferBinding{}) return false;
            const auto bytes = std::uint64_t{buffer.ElementCount} * buffer.Stride;
            if (!buffer.Id || !buffer.ElementCount || !buffer.Stride || buffer.Stride % 4 ||
                bytes > MaxGpuGraphBytes || resources.contains(buffer.Id) ||
                !buffers.emplace(buffer.Id,buffer).second) return false;
            if (buffer.Storage == GpuStorage::Retained) retained.insert(buffer.Id);
            else if (buffer.Storage != GpuStorage::Frame) return false;
            fixedBytes += bytes;
        }
        if (targets!=1 || fixedBytes>MaxGpuGraphBytes || sampleBytes>MaxGpuGraphBytes) return false;
        const auto is=[&](unsigned id,GpuFormat f) { return resources.contains(id)&&resources.at(id).Format==f; };
        const auto byteColor=[&](unsigned id) { return is(id,GpuFormat::Color8)||is(id,GpuFormat::TargetColor); };
        const auto sceneColor=[&](unsigned id) { return byteColor(id)||is(id,GpuFormat::Rgba16Float); };
        const auto color=[&](unsigned id) { return sceneColor(id)||is(id,GpuFormat::R32Float); };
        const auto sameExtent = [&](unsigned left, unsigned right) {
            const auto& a = resources.at(left);
            const auto& b = resources.at(right);
            return a.Width == b.Width && a.Height == b.Height && a.ScaleDivisor == b.ScaleDivisor;
        };
        PassGraph graph;
        std::unordered_map<std::uint32_t,GpuPass> passes;
        std::unordered_map<std::uint32_t,Pass> resourceUses;
        for (unsigned i=0;i<input.PassCount;++i) {
            const auto& p=input.Passes[i];
            if (!p.Id || p.DependencyCount>8 || p.TextureInputCount > MaxGpuTextureInputs ||
                p.BufferCount > MaxGpuBufferBindings ||
                !passes.emplace(p.Id,p).second ||
                (p.ColorLoad!=AttachmentLoad::Clear && p.ColorLoad!=AttachmentLoad::Load) ||
                (p.DepthLoad!=AttachmentLoad::Clear && p.DepthLoad!=AttachmentLoad::Load) ||
                (p.ColorStore!=AttachmentStore::Store && p.ColorStore!=AttachmentStore::Discard) ||
                (p.DepthStore!=AttachmentStore::Store && p.DepthStore!=AttachmentStore::Discard)) return false;
            Pass node{.Id=p.Id};
            node.DependsOn.assign(p.DependsOn,p.DependsOn+p.DependencyCount);
            if (ordered) {
                for (const auto dependency : node.DependsOn)
                    if (dependency == p.Id || !passes.contains(dependency)) return false;
                if (i != 0) node.DependsOn.push_back(input.Passes[i-1].Id);
            }
            const auto msaa = [&](std::uint32_t id) {
                return resources.contains(id) && resources.at(id).Storage==GpuStorage::FrameMsaa2;
            };
            if (msaa(p.Color) || msaa(p.Depth)) {
                if (!msaa(p.Color) || !msaa(p.Depth) ||
                    (p.Operation!=GpuOperation::Clear && p.Operation!=GpuOperation::Sky &&
                     p.Operation!=GpuOperation::Forward && p.Operation!=GpuOperation::MeshGraph)) return false;
            }
            const bool mesh = p.Operation == GpuOperation::MeshGraph;
            const bool routedMesh = mesh && p.MeshTag;
            const bool compute = p.Operation == GpuOperation::Compute;
            const bool nativeRender = p.Operation == GpuOperation::NativeRender;
            const bool nativeCompute = p.Operation == GpuOperation::NativeCompute;
            const bool native = nativeRender || nativeCompute;
            const bool upload = p.Operation == GpuOperation::Upload;
            const bool graphInputs = mesh || compute || native || p.Operation == GpuOperation::FullscreenGraph;
            const bool programmable = !native && !routedMesh &&
                (graphInputs || p.Operation == GpuOperation::Fullscreen);
            const bool drawsScene = mesh || p.Operation == GpuOperation::Forward ||
                p.Operation == GpuOperation::DirectionalShadow || p.Operation == GpuOperation::PlanarReflection;
            if ((!programmable && p.Shader) ||
                (p.Operation==GpuOperation::Forward &&
                    (!(p.Parameters[0]>=0 && p.Parameters[0]<=9 && std::floor(p.Parameters[0])==p.Parameters[0]) ||
                     !std::all_of(p.Parameters+1,p.Parameters+4,[](float f){return f>=0 && f<=1;}))) ||
                (p.Operation==GpuOperation::DirectionalShadow &&
                    (!(p.Parameters[0]>=0 && p.Parameters[0]<=8) || p.Parameters[1]!=0 || p.Parameters[2]!=0 || p.Parameters[3]!=0)) ||
                (!(programmable || native || p.Operation==GpuOperation::Forward || p.Operation==GpuOperation::DirectionalShadow) && std::any_of(std::begin(p.Parameters),std::end(p.Parameters),
                    [](float value){ return value != 0; })) ||
                (native && (!ordered || !p.NativeCapability || !p.NativeOwner.IsValid() || !p.NativeEntry ||
                    !std::all_of(std::begin(p.Parameters),std::end(p.Parameters),
                        [](float value){ return std::isfinite(value); }))) ||
                (!native && (p.NativeCapability || p.NativeOwner != ModuleGenerationOwner{} || p.NativeEntry)) ||
                (programmable && (!candidate.Shaders.contains(p.Shader) ||
                    !std::all_of(std::begin(p.Parameters), std::end(p.Parameters),
                        [](float value) { return std::isfinite(value); }))) ||
                (!graphInputs && (p.TextureInputCount || (!upload && p.BufferCount))) || (!drawsScene && p.DrawLayers) ||
                (!(compute || nativeCompute || upload) && p.BufferWriteMask) || (!compute && p.WorkItems) ||
                p.BufferWriteMask >= (1u << p.BufferCount) ||
                std::any_of(p.Buffers + p.BufferCount,std::end(p.Buffers),
                    [](auto id) { return id != 0; }) ||
                (!mesh && p.MeshBlend != GpuMeshBlend::Opaque) ||
                (p.Operation != GpuOperation::PlanarReflection &&
                    std::any_of(std::begin(p.ReflectionPlane), std::end(p.ReflectionPlane),
                        [](float value) { return value != 0; })) ||
                p.PreviousTextureInputsMask >= (1u << p.TextureInputCount) ||
                std::any_of(p.TextureInputs + p.TextureInputCount, std::end(p.TextureInputs),
                    [](auto value) { return value != 0; })) return false;
            const auto supports = [&](GpuProgramFormat format) {
                switch (format) {
                    case GpuProgramFormat::MetalSource: return true;
                    case GpuProgramFormat::MetalFullscreenLibrary: return p.Operation == GpuOperation::Fullscreen;
                    case GpuProgramFormat::MetalMeshDeformationV1: return ordered && mesh;
                }
                return false;
            };
            if (programmable && !supports(candidate.Shaders.at(p.Shader).Format)) return false;
            if (routedMesh) {
                if (!ordered || !p.MeshMaterialCount || p.MeshMaterialCount > MaxMeshMaterialSlots ||
                    (p.Untagged != MissingMeshTag::Skip && p.Untagged != MissingMeshTag::UseSlotZero))
                    return false;
                for (unsigned slot = 0; slot < p.MeshMaterialCount; ++slot) {
                    const auto& material = p.MeshMaterials[slot];
                    if (!material.Shader) {
                        if (material != GpuMeshMaterialSlot{} || p.MeshBlend != GpuMeshBlend::Opaque)
                            return false;
                        continue;
                    }
                    const auto shader = candidate.Shaders.find(material.Shader);
                    if (material.UseModelInputs > 1 || shader == candidate.Shaders.end() ||
                        !supports(shader->second.Format) ||
                        !std::all_of(std::begin(material.Parameters),std::end(material.Parameters),
                            [](float value){return std::isfinite(value);})) return false;
                    usedShaders.insert(material.Shader);
                }
            } else if (p.MeshTag || p.MeshMaterialCount || p.Untagged != MissingMeshTag::Skip) return false;
            for (auto i = p.MeshMaterialCount; i < MaxMeshMaterialSlots; ++i)
                if (p.MeshMaterials[i] != GpuMeshMaterialSlot{}) return false;
            for (std::uint32_t slot = 0; slot < p.BufferCount; ++slot) {
                const auto id = p.Buffers[slot];
                const auto buffer = buffers.find(id);
                if (buffer == buffers.end()) return false;
                const bool writes = (p.BufferWriteMask & (1u << slot)) != 0;
                for (std::uint32_t prior = 0; prior < slot; ++prior)
                    if (p.Buffers[prior] == id && (writes || (p.BufferWriteMask & (1u << prior))))
                        return false;
                if (writes) {
                    if (imports.contains(id)) return false;
                    written.insert(id);
                    if (compute && buffer->second.ElementCount != p.WorkItems) return false;
                    node.Writes.push_back(id);
                } else if (!imports.contains(id)) {
                    node.Reads.push_back(id);
                }
            }
            switch(p.Operation) {
                case GpuOperation::Upload:
                    if (p.Trigger != GpuPassTrigger::Manual || p.BufferCount != 1 || p.BufferWriteMask != 1 ||
                        p.Color || p.Depth || p.Source || p.SampleDepth) return false;
                    break;
                case GpuOperation::Clear:
                    if ((!p.Color && !p.Depth) ||
                        (p.Color && (!color(p.Color) || p.ColorLoad != AttachmentLoad::Clear)) ||
                        (p.Depth && (!is(p.Depth,GpuFormat::Depth32) || p.DepthLoad != AttachmentLoad::Clear)) ||
                        p.Source || p.SampleDepth) return false;
                    break;
                case GpuOperation::Sky:
                    if (!sceneColor(p.Color) || !is(p.Depth,GpuFormat::Depth32) || p.Source || p.SampleDepth) return false;
                    break;
                case GpuOperation::Forward:
                case GpuOperation::PlanarReflection:
                    if (!sceneColor(p.Color) || !is(p.Depth,GpuFormat::Depth32) || p.Source ||
                        (p.SampleDepth && (!is(p.SampleDepth,GpuFormat::Depth32) || p.SampleDepth==p.Depth))) return false;
                    if (p.Operation == GpuOperation::PlanarReflection) {
                        const auto* plane = p.ReflectionPlane;
                        const double normal = std::hypot(double{plane[0]}, double{plane[1]}, double{plane[2]});
                        if (!ordered || !std::isfinite(normal) || std::abs(normal - 1.0) > 1e-4 ||
                            !std::isfinite(plane[3]) || is(p.Color,GpuFormat::TargetColor) ||
                            p.ColorLoad != AttachmentLoad::Clear || p.DepthLoad != AttachmentLoad::Clear) return false;
                    }
                    if (p.SampleDepth) node.Reads.push_back(p.SampleDepth);
                    break;
                case GpuOperation::DirectionalShadow:
                    if (++shadows>1 || p.Color || !is(p.Depth,GpuFormat::Depth32) ||
                        !resources.at(p.Depth).Width || p.DepthLoad!=AttachmentLoad::Clear || p.Source || p.SampleDepth) return false;
                    break;
                case GpuOperation::Copy:
                    if (!color(p.Color) || !color(p.Source) || p.Color==p.Source || p.Depth || p.SampleDepth ||
                        !sameExtent(p.Color,p.Source) ||
                        (resources.at(p.Color).Format!=resources.at(p.Source).Format &&
                         !(byteColor(p.Color) && byteColor(p.Source)))) return false;
                    node.Reads.push_back(p.Source); node.Writes.push_back(p.Color); break;
                case GpuOperation::Fullscreen:
                    if (!color(p.Color) ||
                        !(is(p.Source,GpuFormat::Color8) || is(p.Source,GpuFormat::Rgba16Float)) ||
                        p.Color == p.Source ||
                        p.Depth || p.SampleDepth || p.ColorLoad != AttachmentLoad::Clear) return false;
                    usedShaders.insert(p.Shader);
                    node.Reads.push_back(p.Source);
                    break;
                case GpuOperation::FullscreenGraph:
                case GpuOperation::MeshGraph:
                case GpuOperation::Compute:
                case GpuOperation::NativeRender:
                case GpuOperation::NativeCompute:
                    if (p.Source || (!compute && !native && !color(p.Color)) ||
                        (p.SampleDepth && (!routedMesh || !is(p.SampleDepth,GpuFormat::Depth32) ||
                                           p.SampleDepth == p.Depth))) return false;
                    if (p.SampleDepth) node.Reads.push_back(p.SampleDepth);
                    if (compute && (!ordered || !p.WorkItems || !p.BufferWriteMask || p.Color || p.Depth))
                        return false;
                    if (nativeCompute && (!p.BufferWriteMask || p.Color || p.Depth)) return false;
                    if (nativeRender && ((!p.Color && !p.Depth) || (p.Color && !color(p.Color)) ||
                                        (p.Depth && !is(p.Depth,GpuFormat::Depth32)))) return false;
                    if (mesh) {
                        if (!ordered || !is(p.Depth,GpuFormat::Depth32)) return false;
                        switch (p.MeshBlend) {
                            case GpuMeshBlend::Opaque: break;
                            case GpuMeshBlend::PremultipliedAlpha:
                            case GpuMeshBlend::Additive:
                                if (p.ColorLoad != AttachmentLoad::Load ||
                                    p.DepthLoad != AttachmentLoad::Load ||
                                    p.DepthStore != AttachmentStore::Store) return false;
                                break;
                            default: return false;
                        }
                    } else if (!compute && !native && (p.Depth || p.ColorLoad != AttachmentLoad::Clear)) {
                        return false;
                    }
                    for (std::uint32_t slot = 0; slot < p.TextureInputCount; ++slot) {
                        const auto id = p.TextureInputs[slot];
                        const bool previous = (p.PreviousTextureInputsMask & (1u << slot)) != 0;
                        if (!resources.contains(id) || is(id,GpuFormat::TargetColor) ||
                            (previous && resources.at(id).Storage != GpuStorage::History) ||
                            (!previous && (id == p.Color || id == p.Depth)))
                            return false;
                        if (!previous) node.Reads.push_back(id);
                    }
                    if (programmable) usedShaders.insert(p.Shader);
                    break;
                case GpuOperation::Output:
                    if (++outputs>1 || !is(p.Color,GpuFormat::TargetColor) || p.Depth || p.SampleDepth || p.Source) return false;
                    node.Reads.push_back(p.Color); break;
                default: return false;
            }
            if (p.Color && resources.at(p.Color).Storage == GpuStorage::History &&
                (p.Operation != GpuOperation::FullscreenGraph || p.ColorStore != AttachmentStore::Store ||
                    !historyWriters.insert(p.Color).second)) return false;
            if (p.Operation!=GpuOperation::Copy && p.Operation!=GpuOperation::Output) {
                if(p.Color && p.Depth && !sameExtent(p.Color,p.Depth))return false;
                if (p.Color) {
                    node.Writes.push_back(p.Color);
                    if (p.ColorLoad==AttachmentLoad::Load) node.Reads.push_back(p.Color);
                }
                if (p.Depth) {
                    if (!mesh || p.MeshBlend == GpuMeshBlend::Opaque)
                        node.Writes.push_back(p.Depth);
                    if (p.DepthLoad==AttachmentLoad::Load) node.Reads.push_back(p.Depth);
                }
            }
            if (p.Trigger == GpuPassTrigger::OnInputs &&
                (p.Operation != GpuOperation::FullscreenGraph || p.PreviousTextureInputsMask || node.Reads.empty()))
                return false;
            if (p.Trigger != GpuPassTrigger::EveryFrame &&
                (!ordered || node.Writes.empty() ||
                 (p.Trigger != GpuPassTrigger::OnChange && p.Trigger != GpuPassTrigger::Manual && p.Trigger != GpuPassTrigger::OnInputs) ||
                 std::any_of(node.Writes.begin(),node.Writes.end(),
                     [&](auto id){ return !retained.contains(id); }))) return false;
            for (const auto id : node.Writes) {
                if (!retained.contains(id)) continue;
                if (!retainedWriters.insert(id).second ||
                    (id == p.Color && p.Operation != GpuOperation::Copy &&
                     (p.ColorLoad != AttachmentLoad::Clear || p.ColorStore != AttachmentStore::Store)) ||
                    (id == p.Depth &&
                     (p.DepthLoad != AttachmentLoad::Clear || p.DepthStore != AttachmentStore::Store))) return false;
            }
            resourceUses.emplace(p.Id,node);
            if (!graph.Add(std::move(node))) return false;
        }
        std::vector<PassId> order;
        if (outputs!=1 || historyWriters.size()!=historyCount || retainedWriters.size()!=retained.size() ||
            usedShaders.size()!=candidate.Shaders.size() ||
            !graph.Compile(order) || passes.at(order.back()).Operation!=GpuOperation::Output) return false;
        for (auto id:exports) if (!written.contains(id)) return false;
        std::unordered_map<unsigned,bool> defined;
        for (auto id:imports) defined[id]=true;
        static_assert(MaxGpuPasses<=64);
        std::unordered_map<ResourceId,std::uint64_t> latestProducer;
        unsigned shadowResource=0;
        for (unsigned id:order) {
            const auto& p=passes.at(id);
            const auto read=[&](unsigned r) {return !r || defined[r];};
            if (p.Operation==GpuOperation::Copy || p.Operation==GpuOperation::Output) {
                if (!read(p.Operation==GpuOperation::Copy?p.Source:p.Color)) return false;
                if (p.Operation==GpuOperation::Copy) defined[p.Color]=true;
            } else {
                for (std::uint32_t slot = 0; slot < p.BufferCount; ++slot)
                    if (!(p.BufferWriteMask & (1u << slot)) && !read(p.Buffers[slot])) return false;
                for (std::uint32_t slot = 0; slot < p.TextureInputCount; ++slot)
                    if (!(p.PreviousTextureInputsMask & (1u << slot)) && !read(p.TextureInputs[slot]))
                        return false;
                if ((p.Operation==GpuOperation::Fullscreen && !read(p.Source)) ||
                    (p.ColorLoad==AttachmentLoad::Load && !read(p.Color)) ||
                    (p.DepthLoad==AttachmentLoad::Load && !read(p.Depth)) || !read(p.SampleDepth)) return false;
                if (p.Color) defined[p.Color]=p.ColorStore==AttachmentStore::Store;
                if (p.Depth) defined[p.Depth]=p.DepthStore==AttachmentStore::Store;
                for (std::uint32_t slot = 0; slot < p.BufferCount; ++slot)
                    if (p.BufferWriteMask & (1u << slot)) defined[p.Buffers[slot]] = true;
                if (p.Operation==GpuOperation::DirectionalShadow) shadowResource=p.Depth;
                if (p.SampleDepth && p.SampleDepth!=shadowResource) return false;
            }
            std::uint64_t inputProducers = 0;
            const auto& uses = resourceUses.at(id);
            for (auto resource : uses.Reads) {
                const auto writer = latestProducer.find(resource);
                if (writer != latestProducer.end()) inputProducers |= writer->second;
            }
            for (auto resource : uses.Writes)
                latestProducer[resource] = std::uint64_t{1} << candidate.Passes.size();
            candidate.InputProducers.push_back(inputProducers);
            candidate.Passes.push_back(p);
        }
        struct Lifetime { unsigned First=MaxGpuPasses, Last=0; bool Mirror=false; };
        std::unordered_map<unsigned,Lifetime> lifetimes;
        for (unsigned i=0;i<candidate.Passes.size();++i) {
            const auto& pass=candidate.Passes[i];
            const auto& uses=resourceUses.at(pass.Id);
            for (const auto* ids:{&uses.Reads,&uses.Writes}) for (auto resource:*ids) {
                auto& life=lifetimes[resource];
                life.First=std::min(life.First,i);
                life.Last=i;
            }
            if (pass.Operation==GpuOperation::PlanarReflection) lifetimes[pass.Color].Mirror=true;
        }
        std::vector<std::uint64_t> occupied;
        for (unsigned i=0;i<candidate.Resources.size();++i) {
            auto r=candidate.Resources[i];
            const auto life=lifetimes[r.Id];
            unsigned owner=i;
            occupied.push_back(0);
            if (ordered && r.Storage==GpuStorage::Frame && r.Format!=GpuFormat::TargetColor &&
                !life.Mirror && life.First<=life.Last) {
                const auto mask=(~0ULL<<life.First) & (~0ULL>>(63-life.Last));
                for (unsigned j=0;j<i;++j) {
                    if (!occupied[j] || (occupied[j]&mask)) continue;
                    r.Id=candidate.Resources[j].Id;
                    if (r==candidate.Resources[j]) { owner=j; break; }
                }
                occupied[owner]|=mask;
            }
            candidate.TextureOwners.push_back(owner);
        }
        candidate.UsesRetainedOutputs = !retained.empty();
        output=std::move(candidate); return true;
    } catch (...) { return false; }
}
namespace {

bool Contains(const std::vector<ResourceId>& values, ResourceId id) {
    return std::find(values.begin(), values.end(), id) != values.end();
}

} // namespace

bool PassGraph::Add(Pass pass) {
    if (!pass.Id || std::any_of(_passes.begin(), _passes.end(),
                               [&](const Pass& existing) { return existing.Id == pass.Id; }))
        return false;
    _passes.push_back(std::move(pass));
    return true;
}

bool PassGraph::Compile(std::vector<PassId>& order) const {
    order.clear();
    std::unordered_map<PassId, std::size_t> positions;
    for (std::size_t i = 0; i < _passes.size(); ++i) positions.emplace(_passes[i].Id, i);
    std::vector<std::uint8_t> marks(_passes.size(), 0);
    std::vector<std::unordered_set<std::size_t>> ancestors(_passes.size());
    const auto visit = [&](const auto& self, std::size_t i) -> bool {
        if (marks[i] == 1) return false;
        if (marks[i] == 2) return true;
        marks[i] = 1;
        for (const auto dependency : _passes[i].DependsOn) {
            const auto found = positions.find(dependency);
            if (found == positions.end() || found->second == i ||
                !self(self, found->second)) return false;
            ancestors[i].insert(found->second);
            ancestors[i].insert(ancestors[found->second].begin(),
                                ancestors[found->second].end());
        }
        marks[i] = 2;
        order.push_back(_passes[i].Id);
        return true;
    };
    for (std::size_t i = 0; i < _passes.size(); ++i)
        if (!visit(visit, i)) { order.clear(); return false; }

    // Every read needs an ordered prior writer, and every conflicting access
    // pair needs a declared path. A coincidental topological order is not one.
    for (std::size_t i = 0; i < _passes.size(); ++i) {
        for (const auto resource : _passes[i].Reads) {
            bool writer = false;
            for (const auto ancestor : ancestors[i])
                writer |= Contains(_passes[ancestor].Writes, resource);
            if (!writer) { order.clear(); return false; }
        }
        for (std::size_t j = i + 1; j < _passes.size(); ++j) {
            bool conflict = false;
            for (const auto resource : _passes[i].Writes)
                conflict |= Contains(_passes[j].Reads, resource) ||
                            Contains(_passes[j].Writes, resource);
            for (const auto resource : _passes[j].Writes)
                conflict |= Contains(_passes[i].Reads, resource);
            if (conflict && !ancestors[i].contains(j) &&
                !ancestors[j].contains(i)) { order.clear(); return false; }
        }
    }
    return true;
}

} // namespace tye::render::metal

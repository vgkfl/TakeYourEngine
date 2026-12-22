#pragma once
#include <Render/include/Interface/tye/render/UiDrawData.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace tye::render {
inline bool ValidUiDrawData(const UiDrawData& d) noexcept {
    if(d.StructSize!=sizeof(d) || d.VertexCount>MaxUiVertices || d.IndexCount>MaxUiIndices ||
       d.BatchCount>MaxUiBatches || d.TextureCount>MaxUiTextures || d.PixelBytes>MaxUiPixelBytes ||
       (d.VertexCount && !d.Vertices) || (d.IndexCount && !d.Indices) ||
       (d.BatchCount && !d.Batches) || (d.TextureCount && !d.Textures) || (d.PixelBytes && !d.Pixels))return false;
    if(!d.Width || !d.Height)return !d.Width && !d.Height && !d.VertexCount && !d.IndexCount && !d.BatchCount && !d.TextureCount && !d.PixelBytes;
    if(d.Width>8192 || d.Height>8192)return false;
    for(std::uint32_t i=0;i<d.VertexCount;++i) {
        const auto& v=d.Vertices[i];
        if(!std::isfinite(v.X) || !std::isfinite(v.Y) || !std::isfinite(v.U) || !std::isfinite(v.V) ||
           std::abs(v.X)>1e6f || std::abs(v.Y)>1e6f || v.R>v.A || v.G>v.A || v.B>v.A)return false;
    }
    for(std::uint32_t i=0;i<d.IndexCount;++i)if(d.Indices[i]>=d.VertexCount)return false;
    for(std::uint32_t i=0;i<d.TextureCount;++i) {
        const auto& t=d.Textures[i];
        if(!t.Width || !t.Height || t.Width>4096 || t.Height>4096 ||
           std::uint64_t{t.PixelOffset}+std::uint64_t{t.Width}*t.Height*4>d.PixelBytes)return false;
    }
    for(std::uint32_t i=0;i<d.BatchCount;++i) {
        const auto& b=d.Batches[i];
        if(std::uint64_t{b.FirstIndex}+b.IndexCount>d.IndexCount || b.IndexCount%3 ||
           (b.Texture!=UiNoTexture && b.Texture>=d.TextureCount) || b.ClipX<0 || b.ClipY<0 ||
           std::uint64_t{static_cast<std::uint32_t>(b.ClipX)}+b.ClipWidth>d.Width ||
           std::uint64_t{static_cast<std::uint32_t>(b.ClipY)}+b.ClipHeight>d.Height)return false;
    }
    return true;
}
struct UiDrawStorage final {
    struct TextureSet final {
        std::vector<UiTexture> Textures;
        std::unique_ptr<std::uint8_t[]> Pixels;
        std::uint32_t PixelBytes=0;
        std::uint64_t Revision=0;

        TextureSet(const UiDrawData& d, std::uint64_t revision)
            : Textures(d.Textures,d.Textures+d.TextureCount),
              Pixels(std::make_unique_for_overwrite<std::uint8_t[]>(d.PixelBytes)),
              PixelBytes(d.PixelBytes),Revision(revision) {
            std::memcpy(Pixels.get(),d.Pixels,d.PixelBytes);
        }
        bool Matches(const UiDrawData& d) const noexcept {
            return TextureCount()==d.TextureCount && PixelBytes==d.PixelBytes &&
                   std::equal(Textures.begin(),Textures.end(),d.Textures) &&
                   std::memcmp(Pixels.get(),d.Pixels,PixelBytes)==0;
        }
        auto TextureCount() const noexcept -> std::uint32_t {
            return static_cast<std::uint32_t>(Textures.size());
        }
    };
    std::uint32_t Width=0,Height=0;
    std::vector<UiVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<UiBatch> Batches;
    std::shared_ptr<const TextureSet> Images;
    UiDrawStorage(const UiDrawData& d, const UiDrawStorage* previous, std::uint64_t textureRevision)
        :Width(d.Width),Height(d.Height) {
        if(d.VertexCount)Vertices.assign(d.Vertices,d.Vertices+d.VertexCount);
        if(d.IndexCount)Indices.assign(d.Indices,d.Indices+d.IndexCount);
        if(d.BatchCount)Batches.assign(d.Batches,d.Batches+d.BatchCount);
        if(d.TextureCount) {
            if(previous && previous->Images && previous->Images->Matches(d))
                Images=previous->Images;
            else
                Images=std::make_shared<TextureSet>(d,textureRevision);
        }
    }
    UiDrawData View() const noexcept {
        return {sizeof(UiDrawData),Width,Height,Vertices.data(),static_cast<std::uint32_t>(Vertices.size()),
            Indices.data(),static_cast<std::uint32_t>(Indices.size()),Batches.data(),static_cast<std::uint32_t>(Batches.size()),
            Images?Images->Textures.data():nullptr,Images?Images->TextureCount():0,
            Images?Images->Pixels.get():nullptr,Images?Images->PixelBytes:0};
    }
};
} // namespace tye::render

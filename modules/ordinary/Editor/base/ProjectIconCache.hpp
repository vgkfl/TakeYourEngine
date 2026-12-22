#ifndef TYE_EDITOR_PROJECT_ICON_CACHE_HPP
#define TYE_EDITOR_PROJECT_ICON_CACHE_HPP

#include "ProjectIconTypes.hpp"

#include <cstddef>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>

#include <array>

namespace tye::editor {

class ProjectIconCache final {
public:
    struct PreviewImage final {
        SDL_GPUTexture* Texture = nullptr;
        Uint32 Width = 0, Height = 0;
        // Current-frame validation, independent of cache/capture readiness.
        render::Status SourceStatus = render::Status::Busy;
        bool SourceChecked = false;
    };
    ProjectIconCache() = default;
    ProjectIconCache(const ProjectIconCache&) = delete;
    ProjectIconCache& operator=(const ProjectIconCache&) = delete;

    bool Initialize(SDL_GPUDevice* device, SDL_Window* window) noexcept;
    void Reset(SDL_GPUDevice* device) noexcept;
    SDL_GPUTexture* Logo() const noexcept { return _logo; }
    const std::array<SDL_GPUTexture*, ProjectIconCount>& Textures() const noexcept {
        return _textures;
    }
    PreviewImage Preview(SDL_GPUDevice* device, std::string_view path) noexcept;
    PreviewImage RenderedPreview(SDL_GPUDevice*, const render::RenderDispatchApi*, void*,
                                 const render::SourcePreviewRequest&) noexcept;
    SDL_GPUTexture* IconImage(SDL_GPUDevice* device,
                              std::string_view path) noexcept;
    void FinishIconFrame(SDL_GPUDevice* device) noexcept;

private:
    std::array<SDL_GPUTexture*, ProjectIconCount> _textures{};
    struct ImageFileStamp final {
        bool Valid = false;
        std::uint64_t Device = 0, Inode = 0, Bytes = 0;
        std::int64_t ModifiedSeconds = 0, ModifiedNanos = 0, ChangedSeconds = 0, ChangedNanos = 0;
        friend bool operator==(const ImageFileStamp&,const ImageFileStamp&) = default;
    };
    static ImageFileStamp ObserveImage(const std::filesystem::path&) noexcept;
    struct PreviewEntry final {
        std::string Path;
        ImageFileStamp Stamp{};
        std::uint64_t ContentHash = 0;
        std::chrono::steady_clock::time_point ContentCheckedAt{};
        SDL_GPUTexture* Texture = nullptr;
        bool Used = false;
        Uint32 Width = 0, Height = 0;
        std::uint64_t LastUsed = 0;
    };
    SDL_GPUTexture* LoadImage(SDL_GPUDevice* device, std::string_view path,
                             std::vector<PreviewEntry>& cache,
                             std::size_t maxDimension,
                             std::size_t maxEntries, bool frameTracked) noexcept;
    std::vector<PreviewEntry> _previews;
    std::vector<PreviewEntry> _iconImages;
    std::vector<SDL_GPUTexture*> _retiredIcons;
    struct RenderedEntry final {
        render::SourcePreviewRequest Request{};
        SDL_GPUTexture* Texture = nullptr;
        std::uint64_t LastUsed = 0;
    };
    std::vector<RenderedEntry> _rendered;
    std::uint64_t _previewFrame = 0;
    bool _renderedThisFrame = false;
    bool _fileAuditedThisFrame = false;
    SDL_GPUTexture* _logo = nullptr;
};

}  // namespace tye::editor

#endif

#include "ProjectIconCache.hpp"

#include <EditorIconData.hpp>

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <utility>
#include <sys/stat.h>

namespace tye::editor {
namespace {

std::span<const unsigned char> IconBytes(ProjectIconKind kind) noexcept {
    using namespace project_icon_data;
    switch (kind) {
    case ProjectIconKind::Folder: return folder;
    case ProjectIconKind::File: return file;
    case ProjectIconKind::Texture: return texture;
    case ProjectIconKind::Model: return model;
    case ProjectIconKind::Text: return text;
    case ProjectIconKind::Readme: return readme;
    case ProjectIconKind::Audio: return audio;
    case ProjectIconKind::Font: return font;
    case ProjectIconKind::Script: return script;
    case ProjectIconKind::Material: return material;
    case ProjectIconKind::CppSource: return cpp_source;
    case ProjectIconKind::CppHeader: return cpp_header;
    case ProjectIconKind::CSource: return c_source;
    case ProjectIconKind::CHeader: return c_header;
    case ProjectIconKind::World: return world;
    default: return {};
    }
}

struct DecodedIcon final {
    void* Pixels = nullptr;
    Uint32 Width = 0;
    Uint32 Height = 0;
    Uint32 Bytes = 0;
};

bool Decode(std::span<const unsigned char> png, DecodedIcon& result,
            std::size_t maxDimension = 1024) noexcept {
    if (png.empty()) return false;
    auto* data = CFDataCreate(kCFAllocatorDefault, png.data(),
                              static_cast<CFIndex>(png.size()));
    if (!data) return false;
    auto* source = CGImageSourceCreateWithData(data, nullptr);
    CFRelease(data);
    if (!source) return false;
    auto* image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
    CFRelease(source);
    if (!image) return false;
    const auto width = CGImageGetWidth(image);
    const auto height = CGImageGetHeight(image);
    if (!width || !height || width > maxDimension || height > maxDimension) {
        CGImageRelease(image);
        return false;
    }
    result.Width = static_cast<Uint32>(width);
    result.Height = static_cast<Uint32>(height);
    result.Bytes = result.Width * result.Height * 4;
    result.Pixels = SDL_malloc(result.Bytes);
    auto* space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    auto* bitmap = result.Pixels && space
        ? CGBitmapContextCreate(result.Pixels, width, height, 8, width * 4,
            space, static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) |
                static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big))
        : nullptr;
    if (space) CGColorSpaceRelease(space);
    if (bitmap) {
        CGContextClearRect(bitmap, CGRectMake(0, 0, width, height));
        CGContextDrawImage(bitmap, CGRectMake(0, 0, width, height), image);
        CGContextRelease(bitmap);
        auto* pixels = static_cast<unsigned char*>(result.Pixels);
        for (std::size_t offset = 0; offset < result.Bytes; offset += 4) {
            const unsigned alpha = pixels[offset + 3];
            for (unsigned channel = 0; channel < 3; ++channel)
                pixels[offset + channel] = alpha
                    ? static_cast<unsigned char>(std::min(255u,
                        (static_cast<unsigned>(pixels[offset + channel]) * 255u +
                         alpha / 2u) / alpha))
                    : 0;
        }
    } else {
        SDL_free(result.Pixels);
        result.Pixels = nullptr;
    }
    CGImageRelease(image);
    return result.Pixels != nullptr;
}

}  // namespace

ProjectIconCache::PreviewImage ProjectIconCache::Preview(SDL_GPUDevice* device,
                                                        std::string_view path) noexcept {
    auto* texture = LoadImage(device, path, _previews, 2048, 32, false);
    if (texture)
        for (const auto& entry : _previews)
            if (entry.Texture == texture) return {texture, entry.Width, entry.Height};
    return {};
}

ProjectIconCache::PreviewImage ProjectIconCache::RenderedPreview(SDL_GPUDevice* device,
    const render::RenderDispatchApi* api, void* instance,
    const render::SourcePreviewRequest& request) noexcept {
    const auto traceStatus=[&](const char* stage, unsigned status) {
        if(const auto* path=SDL_getenv("TYE_TEST_EDITOR_SOURCE_PREVIEW_TRACE"))
            if(auto* trace=std::fopen(path,"a")){
                std::fprintf(trace,"%s %llu %u %u status=%u\n",stage,
                    static_cast<unsigned long long>(request.Source.Value),
                    static_cast<unsigned>(request.Kind),request.MaterialIndex,status);std::fclose(trace);
            }
    };
    PreviewImage result{};
    if (!device || !api || !api->ValidateSourcePreview || !api->CaptureSourcePreview) {traceStatus("unavailable",0);return result;}
    try {
        auto found = std::find_if(_rendered.begin(), _rendered.end(),
            [&](const auto& entry) { return entry.Request == request; });
        const auto valid=api->ValidateSourcePreview(instance, &request);
        result.SourceChecked=true;result.SourceStatus=valid;
        if (valid != render::Status::Ok) {
            traceStatus("invalid",static_cast<unsigned>(valid));
            if (found != _rendered.end() && _retiredIcons.size() < 256) {
                _retiredIcons.reserve(_retiredIcons.size()+1);
                _retiredIcons.push_back(found->Texture);
                _rendered.erase(found);
            }
            return result;
        }
        if (found != _rendered.end()) {
            found->LastUsed = _previewFrame;
            return {found->Texture, 128, 128,valid,true};
        }
        // One small synchronous Render readback per UI frame. No borrowed API,
        // module pointer or deferred callback survives the frame's live lease.
        if (_renderedThisFrame) return result;
        _rendered.reserve(32);
        auto replacement = _rendered.end();
        if (_rendered.size() == 32) {
            replacement = std::min_element(_rendered.begin(), _rendered.end(),
                [](const auto& a, const auto& b) { return a.LastUsed < b.LastUsed; });
            if (replacement->LastUsed == _previewFrame) return result;
            if (_retiredIcons.size() >= 256) return result;
            _retiredIcons.reserve(_retiredIcons.size()+1);
        }
        _renderedThisFrame = true;
        std::array<std::uint8_t, 128*128*4> pixels{};
        render::ImageReadback output{sizeof(output), 128, 128, 128*4, pixels.data(), pixels.size()};
        const auto status = api->CaptureSourcePreview(instance, &request, &output);
        if (status != render::Status::Ok) {
            traceStatus("failed",static_cast<unsigned>(status));
            result.SourceStatus=api->ValidateSourcePreview(instance,&request);return result;
        }
        SDL_GPUTextureCreateInfo info{};
        info.type=SDL_GPU_TEXTURETYPE_2D; info.format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage=SDL_GPU_TEXTUREUSAGE_SAMPLER; info.width=info.height=128;
        info.layer_count_or_depth=info.num_levels=1; info.sample_count=SDL_GPU_SAMPLECOUNT_1;
        auto* texture=SDL_CreateGPUTexture(device,&info);
        SDL_GPUTransferBufferCreateInfo transferInfo{};
        transferInfo.usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; transferInfo.size=pixels.size();
        auto* transfer=texture?SDL_CreateGPUTransferBuffer(device,&transferInfo):nullptr;
        auto* mapped=transfer?SDL_MapGPUTransferBuffer(device,transfer,false):nullptr;
        bool uploaded=false;
        if(mapped){
            std::memcpy(mapped,pixels.data(),pixels.size()); SDL_UnmapGPUTransferBuffer(device,transfer);
            auto* command=SDL_AcquireGPUCommandBuffer(device);
            auto* pass=command?SDL_BeginGPUCopyPass(command):nullptr;
            if(pass){
                SDL_GPUTextureTransferInfo source{};source.transfer_buffer=transfer;
                SDL_GPUTextureRegion destination{};destination.texture=texture;destination.w=destination.h=128;destination.d=1;
                SDL_UploadToGPUTexture(pass,&source,&destination,false);SDL_EndGPUCopyPass(pass);
                // SDL orders uploads before subsequent draw submissions and
                // defers transfer-buffer disposal until GPU use has completed.
                uploaded=SDL_SubmitGPUCommandBuffer(command);
            }else if(command)SDL_CancelGPUCommandBuffer(command);
        }
        if(transfer)SDL_ReleaseGPUTransferBuffer(device,transfer);
        if(!uploaded){if(texture)SDL_ReleaseGPUTexture(device,texture);return result;}
        // Publish only the complete uploaded replacement. Capture/allocation/
        // upload refusal leaves the accepted LRU entry and its texture intact.
        if (replacement != _rendered.end()) {
            _retiredIcons.push_back(replacement->Texture);
            *replacement = {request,texture,_previewFrame};
        } else _rendered.push_back({request,texture,_previewFrame});
        if(const auto* path=SDL_getenv("TYE_TEST_EDITOR_SOURCE_PREVIEW_TRACE"))
            if(auto* trace=std::fopen(path,"a")){
                std::fprintf(trace,"capture %llu %u %u %u %u\n",
                    static_cast<unsigned long long>(request.Source.Value),
                    static_cast<unsigned>(request.Kind),request.MaterialIndex,128u,128u);
                std::fclose(trace);
            }
        return {texture,128,128,valid,true};
    } catch (...) { return result; }
}

SDL_GPUTexture* ProjectIconCache::IconImage(SDL_GPUDevice* device,
                                            std::string_view path) noexcept {
    return LoadImage(device, path, _iconImages, 128, 256, true);
}

ProjectIconCache::ImageFileStamp ProjectIconCache::ObserveImage(const std::filesystem::path& path) noexcept {
    ImageFileStamp stamp;
    struct stat info{};
    if (::stat(path.c_str(),&info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return stamp;
    stamp.Valid=true;stamp.Device=info.st_dev;stamp.Inode=info.st_ino;stamp.Bytes=info.st_size;
#if defined(__APPLE__)
    stamp.ModifiedSeconds=info.st_mtimespec.tv_sec;stamp.ModifiedNanos=info.st_mtimespec.tv_nsec;
    stamp.ChangedSeconds=info.st_ctimespec.tv_sec;stamp.ChangedNanos=info.st_ctimespec.tv_nsec;
#else
    stamp.ModifiedSeconds=info.st_mtim.tv_sec;stamp.ModifiedNanos=info.st_mtim.tv_nsec;
    stamp.ChangedSeconds=info.st_ctim.tv_sec;stamp.ChangedNanos=info.st_ctim.tv_nsec;
#endif
    return stamp;
}

SDL_GPUTexture* ProjectIconCache::LoadImage(SDL_GPUDevice* device,
    std::string_view path, std::vector<PreviewEntry>& cache,
    std::size_t maxDimension, std::size_t maxEntries,
    bool frameTracked) noexcept {
    if (!device || path.empty() || path.size() > 4096) return nullptr;
    try {
        const std::filesystem::path source(path);
        const auto stamp = ObserveImage(source);
        if (!stamp.Valid || !stamp.Bytes || stamp.Bytes > 8 * 1024 * 1024) return nullptr;
        cache.reserve(maxEntries);
        const auto found = std::find_if(cache.begin(), cache.end(),
            [&](const auto& item) { return item.Path == path; });
        const auto checkedAt = std::chrono::steady_clock::now();
        if (found != cache.end()) {
            found->Used = true;
            found->LastUsed = _previewFrame;
            if (found->Stamp == stamp &&
                (checkedAt-found->ContentCheckedAt < std::chrono::seconds(2) || _fileAuditedThisFrame))
                return found->Texture;
        }
        auto replacement = found;
        if (found == cache.end() && cache.size() >= maxEntries) {
            if (frameTracked) return nullptr;
            replacement = std::min_element(cache.begin(), cache.end(),
                [](const auto& a, const auto& b) { return a.LastUsed < b.LastUsed; });
            // A texture may already be in this frame's native viewport draw
            // lists. Defer if every cache entry is still used by this frame.
            if (replacement->LastUsed == _previewFrame) return nullptr;
        }
        PreviewEntry entry;
        entry.Path=path;entry.Stamp=stamp;entry.Used=true;entry.ContentCheckedAt=checkedAt;
        entry.LastUsed = _previewFrame;
        if (replacement != cache.end()) {
            // Keep retirement bounded even if the GPU cannot complete a frame.
            if (_retiredIcons.size() >= 256) return nullptr;
            _retiredIcons.reserve(_retiredIcons.size() + 1);
        }

        // Bound one opened file before allocating and reject a changed read.
        // Content audits are staggered to at most one unchanged file per UI frame.
        std::ifstream file(source,std::ios::binary|std::ios::ate);
        if (!file || file.tellg()!=static_cast<std::streamoff>(stamp.Bytes)) return nullptr;
        std::vector<unsigned char> bytes(static_cast<std::size_t>(stamp.Bytes));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()),bytes.size()) ||
            file.peek()!=std::char_traits<char>::eof() || file.bad() || ObserveImage(source)!=stamp) return nullptr;
        auto hash=14695981039346656037ull;
        for (const auto byte:bytes) hash=(hash^byte)*1099511628211ull;
        entry.ContentHash=hash;
        _fileAuditedThisFrame=true;
        if (found!=cache.end() && found->ContentHash==hash) {
            found->Stamp=stamp;found->ContentCheckedAt=checkedAt;
            return found->Texture;
        }
        DecodedIcon decoded;
        const bool valid = Decode(bytes, decoded, maxDimension);
        if (!valid) return nullptr;
        SDL_GPUTextureCreateInfo textureInfo{};
        textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
        textureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        textureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        textureInfo.width = decoded.Width;
        textureInfo.height = decoded.Height;
        textureInfo.layer_count_or_depth = 1;
        textureInfo.num_levels = 1;
        textureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device, &textureInfo);
        SDL_GPUTransferBufferCreateInfo transferInfo{};
        transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transferInfo.size = decoded.Bytes;
        auto* transfer = texture
            ? SDL_CreateGPUTransferBuffer(device, &transferInfo) : nullptr;
        void* mapped = transfer
            ? SDL_MapGPUTransferBuffer(device, transfer, false) : nullptr;
        if (mapped) {
            std::memcpy(mapped, decoded.Pixels, decoded.Bytes);
            SDL_UnmapGPUTransferBuffer(device, transfer);
        }
        SDL_free(decoded.Pixels);
        bool uploaded = false;
        if (mapped) {
            auto* command = SDL_AcquireGPUCommandBuffer(device);
            auto* pass = command ? SDL_BeginGPUCopyPass(command) : nullptr;
            if (pass) {
                SDL_GPUTextureTransferInfo sourceInfo{};
                sourceInfo.transfer_buffer = transfer;
                SDL_GPUTextureRegion destination{};
                destination.texture = texture;
                destination.w = textureInfo.width;
                destination.h = textureInfo.height;
                destination.d = 1;
                SDL_UploadToGPUTexture(pass, &sourceInfo, &destination, false);
                SDL_EndGPUCopyPass(pass);
                uploaded = SDL_SubmitGPUCommandBuffer(command);
            } else if (command) SDL_CancelGPUCommandBuffer(command);
        }
        if (transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
        if (!uploaded) {
            if (texture) SDL_ReleaseGPUTexture(device, texture);
            return nullptr;
        }
        entry.Texture = texture;
        entry.Width = textureInfo.width;
        entry.Height = textureInfo.height;
        if (replacement != cache.end()) {
            if (replacement->Texture) _retiredIcons.push_back(replacement->Texture);
            *replacement = std::move(entry);
        } else cache.push_back(std::move(entry));
        if (const auto* tracePath=SDL_getenv("TYE_TEST_EDITOR_SOURCE_PREVIEW_TRACE"))
            if (auto* trace=std::fopen(tracePath,"a")) {
                std::fprintf(trace,"file %llu %u %u %s\n",static_cast<unsigned long long>(_previewFrame),
                    textureInfo.width,textureInfo.height,source.c_str());std::fclose(trace);
            }
        return texture;
    } catch (...) { return nullptr; }
}

void ProjectIconCache::FinishIconFrame(SDL_GPUDevice* device) noexcept {
    if (!device) return;
    const bool unused = std::any_of(_iconImages.begin(), _iconImages.end(),
        [](const auto& entry) { return !entry.Used; });
    // Every native viewport has submitted its draw commands at this point.
    // SDL defers actual texture destruction until those GPU references retire.
    if (unused || !_retiredIcons.empty()) {
        for (auto* texture : _retiredIcons)
            SDL_ReleaseGPUTexture(device, texture);
        _retiredIcons.clear();
        std::erase_if(_iconImages, [&](const auto& entry) {
            if (entry.Used) return false;
            if (entry.Texture) SDL_ReleaseGPUTexture(device, entry.Texture);
            return true;
        });
    }
    for (auto& entry : _iconImages) entry.Used = false;
    ++_previewFrame;
    _renderedThisFrame = false;
    _fileAuditedThisFrame = false;
}

bool ProjectIconCache::Initialize(SDL_GPUDevice* device,
                                  SDL_Window* window) noexcept {
    if (!device || !window || _logo) return false;
    for (const auto* texture : _textures)
        if (texture) return false;

    constexpr std::size_t logoSlot = ProjectIconCount;
    std::array<SDL_GPUTransferBuffer*, ProjectIconCount + 1> transfers{};
    std::array<Uint32, ProjectIconCount + 1> widths{};
    std::array<Uint32, ProjectIconCount + 1> heights{};
    bool prepared = true;
    for (std::size_t i = 0; i <= logoSlot; ++i) {
        DecodedIcon decoded;
        const auto bytes = i == logoSlot
            ? std::span<const unsigned char>(project_icon_data::tye_logo)
            : IconBytes(static_cast<ProjectIconKind>(i));
        if (!Decode(bytes, decoded, i == logoSlot ? 2048 : 1024)) {
            prepared = false;
            break;
        }
        widths[i] = decoded.Width;
        heights[i] = decoded.Height;
        SDL_GPUTextureCreateInfo textureInfo{};
        textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
        textureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        textureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        textureInfo.width = decoded.Width;
        textureInfo.height = decoded.Height;
        textureInfo.layer_count_or_depth = 1;
        textureInfo.num_levels = 1;
        textureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto& texture = i == logoSlot ? _logo : _textures[i];
        texture = SDL_CreateGPUTexture(device, &textureInfo);
        if (!texture) {
            SDL_free(decoded.Pixels);
            prepared = false;
            break;
        }
        SDL_GPUTransferBufferCreateInfo transferInfo{};
        transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transferInfo.size = decoded.Bytes;
        transfers[i] = SDL_CreateGPUTransferBuffer(device, &transferInfo);
        void* mapped = transfers[i]
            ? SDL_MapGPUTransferBuffer(device, transfers[i], false) : nullptr;
        if (mapped) {
            std::memcpy(mapped, decoded.Pixels, decoded.Bytes);
            SDL_UnmapGPUTransferBuffer(device, transfers[i]);
        } else prepared = false;
        SDL_free(decoded.Pixels);
        if (!prepared) break;
    }

    if (prepared) {
        auto* command = SDL_AcquireGPUCommandBuffer(device);
        auto* pass = command ? SDL_BeginGPUCopyPass(command) : nullptr;
        if (pass) {
            for (std::size_t i = 0; i <= logoSlot; ++i) {
                SDL_GPUTextureTransferInfo source{};
                source.transfer_buffer = transfers[i];
                SDL_GPUTextureRegion destination{};
                destination.texture = i == logoSlot ? _logo : _textures[i];
                destination.w = widths[i];
                destination.h = heights[i];
                destination.d = 1;
                SDL_UploadToGPUTexture(pass, &source, &destination, false);
            }
            SDL_EndGPUCopyPass(pass);
            prepared = SDL_SubmitGPUCommandBuffer(command) &&
                SDL_WaitForGPUIdle(device);
        } else {
            if (command) SDL_CancelGPUCommandBuffer(command);
            prepared = false;
        }
    }
    for (auto* transfer : transfers)
        if (transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
    if (prepared) {
        DecodedIcon decoded;
        if (Decode(project_icon_data::tye_app_icon, decoded)) {
            if (auto* icon = SDL_CreateSurfaceFrom(decoded.Width,
                    decoded.Height, SDL_PIXELFORMAT_RGBA32, decoded.Pixels,
                    decoded.Width * 4)) {
                SDL_SetWindowIcon(window, icon);
                SDL_DestroySurface(icon);
            }
            SDL_free(decoded.Pixels);
        }
    }
    if (!prepared) Reset(device);
    return prepared;
}

void ProjectIconCache::Reset(SDL_GPUDevice* device) noexcept {
    if (!device) return;
    SDL_WaitForGPUIdle(device);
    for (auto& preview : _previews)
        if (preview.Texture) SDL_ReleaseGPUTexture(device, preview.Texture);
    _previews.clear();
    for (auto& entry : _rendered)
        if (entry.Texture) SDL_ReleaseGPUTexture(device, entry.Texture);
    _rendered.clear();
    _previewFrame = 0;
    _renderedThisFrame = false;
    _fileAuditedThisFrame = false;
    for (auto& icon : _iconImages)
        if (icon.Texture) SDL_ReleaseGPUTexture(device, icon.Texture);
    _iconImages.clear();
    for (auto* texture : _retiredIcons)
        SDL_ReleaseGPUTexture(device, texture);
    _retiredIcons.clear();
    for (auto*& texture : _textures) {
        if (texture) SDL_ReleaseGPUTexture(device, texture);
        texture = nullptr;
    }
    if (_logo) SDL_ReleaseGPUTexture(device, _logo);
    _logo = nullptr;
}

}  // namespace tye::editor

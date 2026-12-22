#include "LiveImGuiHost.hpp"
#include "EditorProjectPreview.hpp"
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdlgpu3.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace tye::editor {

void LiveImGuiHost::SaveWorldPreview(const render::RenderDispatchApi& api,
                                    void* instance, WorldHandle world) noexcept {
    if (_projectPreviewSaved || _worldPreviewAttempted || !ProjectPreviewEnabled(_layoutPath) ||
        !instance || !api.CapturePreparedWorld) return;
    try {
        for (auto view : {LiveView::Game, LiveView::World}) {
            const auto panel = _views.Panel(view);
            if (!panel || !panel->Visible) continue;
            const auto& bounds = panel->Bounds;
            if (bounds.Width <= 0 || bounds.Height <= 0) continue;
            const float scale = std::min(1024.f / bounds.Width, 576.f / bounds.Height);
            const auto width = static_cast<std::uint32_t>(std::clamp(std::round(bounds.Width * scale), 1.f, 1024.f));
            const auto height = static_cast<std::uint32_t>(std::clamp(std::round(bounds.Height * scale), 1.f, 576.f));
            std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4u);
            const auto identity = panel->ViewIdentity;
            const render::ImageReadback image{sizeof(image), width, height,
                width * 4u, pixels.data(), pixels.size()};
            const auto status = api.CapturePreparedWorld(instance, world, identity, &image);
            if (status == render::Status::NotFound) continue;
            _worldPreviewAttempted = true;
            if (status != render::Status::Ok) {
                SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "Project preview render failed (%u)",
                    static_cast<unsigned>(status));
                return;
            }
            _projectPreviewSaved = SaveProjectPreview(_layoutPath, pixels.data(),
                width, height, width * 4u);
            if (!_projectPreviewSaved)
                SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "Project preview could not be saved; previous image retained");
            return;
        }
    } catch (...) {
        _worldPreviewAttempted = true;
        SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "Project preview could not be prepared");
    }
}

void LiveImGuiHost::SaveUiPreview() noexcept {
    if (!ProjectPreviewEnabled(_layoutPath) || !_device || !_context || !_frameCount) return;
    auto* device = static_cast<SDL_GPUDevice*>(_device);
    auto* window = SDL_GetWindowFromID(static_cast<SDL_WindowID>(_windowId));
    auto* draw = ImGui::GetDrawData();
    if (!window || !draw || !draw->Valid || draw->DisplaySize.x <= 0 ||
        draw->DisplaySize.y <= 0) return;
    const auto format = SDL_GetGPUSwapchainTextureFormat(device, window);
    const bool bgra = format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ||
        format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
    if (!bgra && format != SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM &&
        format != SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB) return;
    const float scale = 1024.f / std::max(draw->DisplaySize.x, draw->DisplaySize.y);
    const auto width = static_cast<Uint32>(std::clamp(std::round(draw->DisplaySize.x * scale), 1.f, 1024.f));
    const auto height = static_cast<Uint32>(std::clamp(std::round(draw->DisplaySize.y * scale), 1.f, 1024.f));
    const Uint32 rowPixels = (width + 63u) & ~63u;
    const Uint32 rowBytes = rowPixels * 4u;
    SDL_GPUTextureCreateInfo textureInfo{};
    textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
    textureInfo.format = format;
    textureInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    textureInfo.width = width;
    textureInfo.height = height;
    textureInfo.layer_count_or_depth = 1;
    textureInfo.num_levels = 1;
    textureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    auto* texture = SDL_CreateGPUTexture(device, &textureInfo);
    const SDL_GPUTransferBufferCreateInfo transferInfo{
        SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, rowBytes * height, 0};
    auto* transfer = texture ? SDL_CreateGPUTransferBuffer(device, &transferInfo) : nullptr;
    auto* command = transfer ? SDL_AcquireGPUCommandBuffer(device) : nullptr;
    SDL_GPUFence* fence = nullptr;
    if (command) {
        const auto oldScale = draw->FramebufferScale;
        draw->FramebufferScale = {width / draw->DisplaySize.x, height / draw->DisplaySize.y};
        ImGui_ImplSDLGPU3_PrepareDrawData(draw, command);
        SDL_GPUColorTargetInfo target{};
        target.texture = texture;
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.clear_color = SDL_FColor{0, 0, 0, 1};
        auto* pass = SDL_BeginGPURenderPass(command, &target, 1, nullptr);
        if (pass) {
            ImGui_ImplSDLGPU3_RenderDrawData(draw, command, pass);
            SDL_EndGPURenderPass(pass);
        }
        draw->FramebufferScale = oldScale;
        auto* copy = pass ? SDL_BeginGPUCopyPass(command) : nullptr;
        if (copy) {
            SDL_GPUTextureRegion source{};
            source.texture = texture;
            source.w = width;
            source.h = height;
            source.d = 1;
            const SDL_GPUTextureTransferInfo destination{transfer, 0, rowPixels, height};
            SDL_DownloadFromGPUTexture(copy, &source, &destination);
            SDL_EndGPUCopyPass(copy);
            fence = SDL_SubmitGPUCommandBufferAndAcquireFence(command);
        } else SDL_CancelGPUCommandBuffer(command);
    }
    if (fence && SDL_WaitForGPUFences(device, true, &fence, 1)) {
        auto* pixels = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device, transfer, false));
        if (pixels) {
            if (bgra)
                for (Uint32 y = 0; y < height; ++y)
                    for (Uint32 x = 0; x < width; ++x)
                        std::swap(pixels[y * rowBytes + x * 4], pixels[y * rowBytes + x * 4 + 2]);
            _projectPreviewSaved = SaveProjectPreview(_layoutPath, pixels, width, height, rowBytes);
            SDL_UnmapGPUTransferBuffer(device, transfer);
        }
    }
    if (fence) SDL_ReleaseGPUFence(device, fence);
    if (transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
    if (texture) SDL_ReleaseGPUTexture(device, texture);
}

} // namespace tye::editor

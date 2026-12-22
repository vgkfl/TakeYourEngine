#ifndef TYE_RENDER_DISPATCH_SERVICE_HPP
#define TYE_RENDER_DISPATCH_SERVICE_HPP

#include "SceneRenderer.hpp"

#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace tye::render {

class RenderDispatchService final {
public:
    explicit RenderDispatchService(ModuleGenerationOwner owner)
        : _owner(owner),
          _instance(NextServiceInstance.fetch_add(1, std::memory_order_relaxed)) {
        if (!_owner.IsValid() || _instance == 0)
            throw std::runtime_error("Render Static dispatch identity is unavailable.");
    }

    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept { return _owner; }
    [[nodiscard]] std::shared_ptr<metal::SharedDevice> Device() const noexcept { return _device; }

    Status Register(ModuleGenerationOwner owner, WorldHandle world,
                    const std::shared_ptr<SceneRenderer>& scene,
                    RenderDispatchToken& output) noexcept {
        output = {};
        if (owner != _owner || !scene || !scene->MatchesScope(owner, world))
            return Status::Invalid;
        std::lock_guard lock(_mutex);
        if (!_active) return Status::NotFound;
        for (auto it = _scenes.begin(); it != _scenes.end();) {
            if (it->second.Scene.expired()) { it = _scenes.erase(it); continue; }
            if (it->second.Token.Id.World == world) {
                if (it->second.Scene.lock() != scene) return Status::Busy;
                output = it->second.Token;
                return Status::Ok;
            }
            ++it;
        }
        const auto id = NextRegistration.fetch_add(1, std::memory_order_relaxed);
        if (id == 0) return Status::Busy;
        const RenderDispatchToken token{{_instance, id, owner, world}, 0};
        try {
            _scenes.emplace(id, Entry{token, scene});
        } catch (...) {
            return Status::DeviceFailed;
        }
        output = token;
        return Status::Ok;
    }

    void Unregister(RenderDispatchToken token) noexcept {
        std::lock_guard lock(_mutex);
        const auto found = _scenes.find(token.Id.Registration);
        if (found != _scenes.end() && SameRegistration(found->second.Token, token))
            _scenes.erase(found);
    }

    [[nodiscard]] bool Contains(RenderDispatchToken token) const noexcept {
        std::lock_guard lock(_mutex);
        const auto found = _scenes.find(token.Id.Registration);
        return _active && found != _scenes.end() &&
               token.Id.IsValid() && SameRegistration(found->second.Token, token) &&
               !found->second.Scene.expired();
    }

    Status Present(RenderDispatchToken token, const Surface& surface,
                   std::uint64_t view, Presentation& output) noexcept {
        const bool deferIfFull = surface.StructSize == sizeof(DeferredPresentationSurface);
        auto target = surface;
        if (deferIfFull) {
            const auto& request = reinterpret_cast<const DeferredPresentationSurface&>(surface);
            if (request.Reserved || surface.Kind != TargetKind::MacOSLayer)
                return Status::Invalid;
            target.StructSize = sizeof(Surface);
        }
        std::lock_guard lock(_mutex);
        auto scene = token.IsValid() ? Resolve(token) : std::shared_ptr<SceneRenderer>{};
        return scene ? scene->Present(target, view, output, token.Snapshot, deferIfFull)
                     : Status::NotFound;
    }

    Status Drain(RenderDispatchToken token) noexcept {
        std::lock_guard lock(_mutex);
        auto scene = Resolve(token);
        return scene ? scene->Drain() : Status::NotFound;
    }

    Status Capture(WorldHandle world, std::uint64_t view,
                   const ImageReadback& image) noexcept {
        std::lock_guard lock(_mutex);
        if (!_active || !world.IsValid()) return Status::NotFound;
        std::shared_ptr<SceneRenderer> matched;
        for (const auto& [id, entry] : _scenes) {
            (void)id;
            if (entry.Token.Id.World != world) continue;
            auto scene = entry.Scene.lock();
            if (!scene) continue;
            if (matched) return Status::Busy;
            matched = std::move(scene);
        }
        return matched ? matched->Capture(view, image) : Status::NotFound;
    }

    Status SourcePreview(const SourcePreviewRequest& request, const ImageReadback* image) noexcept {
        std::lock_guard lock(_mutex);
        if (!_active) return Status::NotFound;
        std::shared_ptr<SceneRenderer> matched;
        const WorldHandle world{request.Source.WorldIndex,request.Source.WorldGeneration};
        const ModuleGenerationOwner owner{{request.Source.ModuleIndex,request.Source.ModuleGeneration},request.Source.CodeGeneration};
        for (const auto& [id, entry] : _scenes) {
            (void)id;
            if (entry.Token.Id.World!=world || entry.Token.Id.Owner!=owner) continue;
            auto scene=entry.Scene.lock();if (!scene) continue;
            if (matched) return Status::Busy;
            matched=std::move(scene);
        }
        return !matched ? Status::NotFound : image ? matched->CaptureSourcePreview(request,*image) : matched->ValidateSourcePreview(request);
    }

    void Retire() noexcept {
        std::lock_guard lock(_mutex);
        _active = false;
        _scenes.clear();
    }

private:
    struct Entry final {
        RenderDispatchToken Token;
        std::weak_ptr<SceneRenderer> Scene;
    };

    static bool SameRegistration(RenderDispatchToken left,
                                 RenderDispatchToken right) noexcept {
        return left.Id.ServiceInstance == right.Id.ServiceInstance &&
               left.Id.Registration == right.Id.Registration &&
               left.Id.Owner == right.Id.Owner && left.Id.World == right.Id.World;
    }

    // Keep the route locked through admission so unregister cannot race it.
    [[nodiscard]] std::shared_ptr<SceneRenderer> Resolve(
        RenderDispatchToken token) const noexcept {
        if (!_active || !token.Id.IsValid() || token.Id.ServiceInstance != _instance ||
            token.Id.Owner != _owner) return {};
        const auto found = _scenes.find(token.Id.Registration);
        return found != _scenes.end() &&
               SameRegistration(found->second.Token, token)
            ? found->second.Scene.lock() : std::shared_ptr<SceneRenderer>{};
    }

    inline static std::atomic<std::uint64_t> NextServiceInstance{1};
    inline static std::atomic<std::uint64_t> NextRegistration{1};
    std::shared_ptr<metal::SharedDevice> _device = std::make_shared<metal::SharedDevice>();
    ModuleGenerationOwner _owner;
    std::uint64_t _instance = 0;
    mutable std::mutex _mutex;
    bool _active = true;
    std::unordered_map<std::uint64_t, Entry> _scenes;
};

} // namespace tye::render

#endif

#pragma once

#include "RenderDispatchService.hpp"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace tye::render {
namespace abi = tye::abi;

inline std::mutex DispatchRegistryMutex;
inline std::vector<std::weak_ptr<RenderDispatchService>> DispatchRegistry;

inline std::shared_ptr<RenderDispatchService> FindDispatch(
    tye::ModuleGenerationOwner owner) {
    std::lock_guard lock(DispatchRegistryMutex);
    std::shared_ptr<RenderDispatchService> matched;
    for (auto it = DispatchRegistry.begin(); it != DispatchRegistry.end();) {
        auto service = it->lock();
        if (!service) {
            it = DispatchRegistry.erase(it);
            continue;
        }
        if (service->Owner() == owner) {
            if (matched) return {};
            matched = std::move(service);
        }
        ++it;
    }
    return matched;
}

class RenderDispatchControl final {
public:
    explicit RenderDispatchControl(const abi::ObjectHostContext& context)
        : _service(std::make_shared<RenderDispatchService>(
              tye::ModuleGenerationOwner{context.Owner, context.CodeGeneration})) {
        if (context.World.IsValid())
            throw std::invalid_argument("Render dispatch requires Static scope.");
        std::lock_guard lock(DispatchRegistryMutex);
        DispatchRegistry.emplace_back(_service);
    }

    ~RenderDispatchControl() { _service->Retire(); }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::Static &&
               !context.World.IsValid();
    }

    Status Present(RenderDispatchToken token, const tye::render::Surface& surface,
                   std::uint64_t view, tye::render::Presentation& output) noexcept {
        return _service->Present(token, surface, view, output);
    }
    Status Drain(RenderDispatchToken token) noexcept {
        return _service->Drain(token);
    }
    Status Capture(tye::WorldHandle world, std::uint64_t view,
                   const tye::render::ImageReadback& image) noexcept {
        return _service->Capture(world, view, image);
    }
    Status SourcePreview(const SourcePreviewRequest& request, const ImageReadback* image) noexcept {
        return _service->SourcePreview(request,image);
    }

private:
    std::shared_ptr<RenderDispatchService> _service;
};

class RenderControl final {
public:
    explicit RenderControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _owner(context.Owner, context.CodeGeneration),
          _capabilities(context.Capabilities),
          _service(FindDispatch(_owner)) {
        if (!_world.IsValid() || !_service)
            throw std::runtime_error("World Render requires its live Static device service.");
        _scene = std::make_shared<SceneRenderer>(context, _service->Device());
        if (_service->Register(_owner, _world, _scene, _dispatchToken) != Status::Ok)
            throw std::runtime_error("World Render registration failed.");
    }

    ~RenderControl() {
        _service->Unregister(_dispatchToken);
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
               context.World == _world && _world.IsValid();
    }

    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                 abi::ModuleError* error) noexcept {
        if (_scene->PrepareQuiesce(context.Transaction)) return 1;
        abi::SetModuleError(error, "render.gpu_in_flight",
            "Render cannot retire before the submitted GPU frame completes.");
        return 0;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle transaction,
                                abi::ModuleError* error) noexcept {
        if(_scene->CommitQuiesce(transaction))return 1u;
        abi::SetModuleError(error,"render.retirement_not_ready","The original Render gate, GPU work or source author candidates are not ready to retire.");return 0u;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle transaction,
                               abi::ModuleError*) noexcept {
        return _scene->AbortQuiesce(transaction) ? 1u : 0u;
    }

    Status ReadDispatchToken(RenderDispatchToken& output) noexcept {
        output = {};
        if (!_service->Contains(_dispatchToken)) return Status::NotFound;
        output = _dispatchToken;
        output.Snapshot = _scene->SnapshotVersion();
        if (output.Snapshot == 0) {
            output = {};
            return Status::NotFound;
        }
        return Status::Ok;
    }

    Status ReadRenderId(tye::render::WorldRenderId& output) noexcept {
        output = {};
        if (!_service->Contains(_dispatchToken)) return Status::NotFound;
        output = _dispatchToken.Id;
        return Status::Ok;
    }

    tye::render::SceneRenderer& Scene() noexcept { return *_scene; }
    Status PublishViewGraph(std::uint64_t view,const GpuGraphView& graph) noexcept {
        return _scene->PublishViewGpuGraph(view,graph,_capabilities);
    }
    template <typename Callback>
    tye::render::Status Diagnostic(Callback&& callback) noexcept {
        return _scene->Diagnostic(std::forward<Callback>(callback));
    }

private:
    tye::WorldHandle _world;
    tye::ModuleGenerationOwner _owner;
    const tye::CapabilityContext* _capabilities = nullptr;
    std::shared_ptr<RenderDispatchService> _service;
    std::shared_ptr<SceneRenderer> _scene;
    RenderDispatchToken _dispatchToken{};
};

} // namespace tye::render

#pragma once

#include <RenderEcs/include/Support/tye/render_ecs/ComponentTraits.hpp>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <cmath>

namespace tye::render_ecs {

class CameraPreparation final {
public:
    struct CameraView final {
        TyeEcsEntityV1 Entity{};
        Camera Component{};
        render::View View{};
    };

    Result<void> Bind(CommandBindContext& context) {
        auto ecs = context.Read(context.Get<WorldContext>().Get<ecs::EcsControlApi>());
        if (!ecs) return Result<void>::Failure(ecs.GetError());
        auto transform = _transform.Bind(context);
        if (!transform) return transform;
        _ecs = std::move(ecs).Value();
        return ecs::Job("Render.Camera").Read<Camera>().Build(context, _cameras);
    }

    template<class Visit>
    Result<void> Read(CommandRunContext& context, Visit&& visit) {
        auto ecs = context.Read(_ecs);
        if (!ecs) return Result<void>::Failure(ecs.GetError());
        auto transform = _transform.Borrow(context);
        if (!transform) return Result<void>::Failure(transform.GetError());
        auto result = Result<void>::Success();
        auto read = _cameras.Each(context, [&](TyeEcsEntityV1 entity, const Camera& camera) {
            if (!result) return;
            if (!camera.Enabled && !camera.View) return;
            CameraView packet{entity,camera,{}};
            packet.View.Identity = camera.View;
            if (!camera.View || camera.Enabled > 1) {
                result = Result<void>::Failure("render.camera_invalid", "Invalid camera view or enable flag.");
                return;
            }
            if (camera.Enabled) {
                TyeTransformTrsV3 trs{};
                if (transform.Value().GetWorld(ecs.Value(),entity,trs) != TYE_TRANSFORM_OK_V3 ||
                    !BuildView(camera, trs, packet.View)) {
                    result = Result<void>::Failure("render.camera_pose", "Invalid camera Transform or lens.");
                    return;
                }
            }
            result = visit(packet);
        });
        return read ? result : read;
    }

private:
    static bool BuildView(const Camera& camera, const TyeTransformTrsV3& trs, render::View& view) noexcept {
        const auto& q = trs.Rotation;
        const float norm = q.X*q.X + q.Y*q.Y + q.Z*q.Z + q.W*q.W;
        if (!std::isfinite(norm) || norm <= 1e-12f ||
            !std::isfinite(camera.OrthographicHeight) || camera.OrthographicHeight < 0)
            return false;
        const float scale = 2.f / norm;
        view.Projection = render::ViewProjection::Camera;
        view.Pose.Eye = {trs.Position.X,trs.Position.Y,trs.Position.Z};
        view.Pose.Forward = {-scale*(q.X*q.Z + q.W*q.Y),-scale*(q.Y*q.Z - q.W*q.X),
                            scale*(q.X*q.X + q.Y*q.Y) - 1.f};
        view.Pose.Up = {scale*(q.X*q.Y - q.W*q.Z),1.f - scale*(q.X*q.X + q.Z*q.Z),
                        scale*(q.Y*q.Z + q.W*q.X)};
        view.Lens.Kind = camera.OrthographicHeight > 0
            ? render::ProjectionKind::Orthographic : render::ProjectionKind::Perspective;
        view.Lens.VerticalFovRadians = camera.VerticalFov;
        view.Lens.Near = camera.Near;
        view.Lens.Far = camera.Far;
        if (camera.OrthographicHeight > 0) view.Lens.OrthographicHeight = camera.OrthographicHeight;
        std::array<float,16> matrix{};
        return render::BuildClipFromWorld(view.Pose,view.Lens,matrix);
    }

    using Job = decltype(ecs::Job("Render.Camera").Read<Camera>());
    Job::Binding _cameras;
    ControlBinding<ecs::EcsControlApi> _ecs;
    transform::TransformDataBinding _transform;
};

} // namespace tye::render_ecs

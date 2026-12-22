#include "WorldWindows.hpp"
#include "WorldEditor.hpp"
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <WorldManager/include/Interface/tye/world/WorldInstanceContext.hpp>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>

namespace workspace {
using namespace tye;
namespace {
struct PanelState final {
    EntityPanelModel Entities;
    editor::EditorWindowRegistry Windows;
    bool Traced = false;
    PanelState() {
        if (RegisterWorldWindows(Windows, Entities) != editor::Ok)
            throw std::runtime_error("Project World window registration failed.");
    }
};

// Apply input before owner propagation; publish only committed, read-only data.
// Both commands share project state and are explicitly ordered in their Host.
template <bool ApplyEdits>
struct PanelCommand final {
    explicit PanelCommand(std::shared_ptr<PanelState> state) : State(std::move(state)) {}
    std::shared_ptr<PanelState> State;
    ControlBinding<editor::EditorAuthorControlApi> Author;
    ControlBinding<ecs::EcsControlApi> Ecs;
    ControlBinding<transform::TransformControlApi> Transform;
    ControlBinding<render::RenderControlApi> Render;
    ControlBinding<scene_content::SceneContentControlApi> Content;
    ControlBinding<editor::EditorSimulationRequestApi> Simulation;
    Result<void> Bind(CommandBindContext& context) {
        if constexpr(ApplyEdits){
            const auto* instance=static_cast<const WorldInstanceContextV1*>(context.Resolve(StableTypeIdOf<WorldInstanceContextV1>()));
            State->Entities.RuntimeDebug=instance && instance->StructSize>=sizeof(*instance) && instance->Version==1 && instance->ContractHash==WorldInstanceContextV1::Contract && instance->Transient && instance->World==context.Get<WorldContext>().GetWorld();
            auto simulation=context.Write(context.Get<WorldContext>().Get<editor::EditorSimulationRequestApi>());
            if(simulation)Simulation=std::move(simulation).Value();else if(simulation.GetError().Code()!="control.provider_unavailable")return Result<void>::Failure(simulation.GetError());
        }
        auto content=ApplyEdits?context.Write(context.Get<WorldContext>().Get<scene_content::SceneContentControlApi>()):context.Read(context.Get<WorldContext>().Get<scene_content::SceneContentControlApi>());
        if(content)Content=std::move(content).Value();else if(content.GetError().Code()!="control.provider_unavailable")return Result<void>::Failure(content.GetError());
        auto author = context.Write(context.Get<WorldContext>().Get<editor::EditorAuthorControlApi>());
        if (!author) return Result<void>::Failure(author.GetError());
        Author = std::move(author).Value();
        auto ecs = ApplyEdits ? context.Write(context.Get<WorldContext>().Get<ecs::EcsControlApi>())
                              : context.Read(context.Get<WorldContext>().Get<ecs::EcsControlApi>());
        if (ecs) {
            Ecs = std::move(ecs).Value();
            if constexpr (!ApplyEdits) {
                auto* capabilities = static_cast<CapabilityContext*>(
                    context.Resolve(StableTypeIdOf<CapabilityContext>()));
                if (!capabilities) return Result<void>::Failure("project.editor_catalog_missing", "ECS catalog context is missing.");
                const CapabilityRequirement requirement{ecs::EcsCatalogApi::TyeCapabilityId,
                    ecs::EcsCatalogApi::TyeCapabilityVersion, sizeof(ecs::EcsCatalogApi),
                    ecs::EcsCatalogApi::TyeCapabilityContractHash};
                auto lease = capabilities->AcquireDataForOwner(requirement, Ecs.Owner());
                if (!lease) return Result<void>::Failure(lease.GetError());
                const auto& proof = lease.Value();
                if (proof.Owner != Ecs.Owner() || !proof.Lifetime || !proof.Interface ||
                    proof.InterfaceSize < sizeof(ecs::EcsCatalogApi) ||
                    proof.Version < ecs::EcsCatalogApi::TyeCapabilityVersion ||
                    proof.ContractHash != ecs::EcsCatalogApi::TyeCapabilityContractHash)
                    return Result<void>::Failure("project.editor_catalog_invalid", "ECS catalog provider does not match its World.");
                const auto& catalog = *static_cast<const ecs::EcsCatalogApi*>(proof.Interface);
                if (catalog.StructSize < sizeof(catalog) || !catalog.Count || !catalog.ReadEntry)
                    return Result<void>::Failure("project.editor_catalog_invalid", "ECS catalog is unavailable.");
                const auto count = catalog.Count();
                if (count > 4096)
                    return Result<void>::Failure("project.editor_catalog_invalid", "ECS catalog is unavailable or too large.");
                std::vector<ecs::EcsCatalogEntry> entries;
                entries.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    ecs::EcsCatalogEntry entry;
                    if (catalog.ReadEntry(i, &entry) != TYE_ECS_OK_V1 ||
                        !EntityPanelModel::NormalizeCatalogEntry(entry))
                        return Result<void>::Failure("project.editor_catalog_invalid", "ECS catalog metadata is invalid.");
                    entries.push_back(entry);
                }
                State->Entities.Catalog = std::move(entries);
            }
        } else if (ecs.GetError().Code() != "control.provider_unavailable")
            return Result<void>::Failure(ecs.GetError());
        auto transform = ApplyEdits ? context.Write(context.Get<WorldContext>().Get<transform::TransformControlApi>())
                                    : context.Read(context.Get<WorldContext>().Get<transform::TransformControlApi>());
        if (transform) Transform = std::move(transform).Value();
        else if (transform.GetError().Code() != "control.provider_unavailable")
            return Result<void>::Failure(transform.GetError());
        if constexpr (!ApplyEdits) {
            auto render = context.Read(context.Get<WorldContext>().Get<render::RenderControlApi>());
            if (render) Render = std::move(render).Value();
            else if (render.GetError().Code() != "control.provider_unavailable")
                return Result<void>::Failure(render.GetError());
        }
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            auto author = context.Write(Author);
            if (!author) return CommandResult::Fatal(author.GetError().Code(), author.GetError().Message());
            auto borrowed = std::move(author).Value();
            std::optional<ControlLease<ecs::EcsControlApi>> ecs;
            std::optional<ControlLease<transform::TransformControlApi>> transform;
            if (Ecs.IsValid()) {
                auto acquired = ApplyEdits ? context.Write(Ecs) : context.Read(Ecs);
                if (!acquired) return CommandResult::Fatal(acquired.GetError().Code(), acquired.GetError().Message());
                ecs.emplace(std::move(acquired).Value());
                if (!ecs->Api().GetWorld || !ecs->Api().GetWorld(ecs->Instance()))
                    return CommandResult::Fatal("project.editor_ecs_invalid", "ECS World is unavailable.");
            }
            if (Transform.IsValid()) {
                auto acquired = ApplyEdits ? context.Write(Transform) : context.Read(Transform);
                if (!acquired) return CommandResult::Fatal(acquired.GetError().Code(), acquired.GetError().Message());
                transform.emplace(std::move(acquired).Value());
                if (!transform->Api().GetWorld || !transform->Api().GetWorld(transform->Instance()))
                    return CommandResult::Fatal("project.editor_transform_invalid", "Transform World is unavailable.");
            }
            auto* ew = ecs ? ecs->Api().GetWorld(ecs->Instance()) : nullptr;
            auto* tw = transform ? transform->Api().GetWorld(transform->Instance()) : nullptr;
            auto& Entities = State->Entities;
            auto& Windows = State->Windows;
            if constexpr (ApplyEdits) {
                if(Simulation.IsValid()){
                    auto acquired=context.Write(Simulation);if(!acquired)return CommandResult::Fatal(acquired.GetError().Code(),acquired.GetError().Message());
                    auto simulation=std::move(acquired).Value();editor::SimulationState state;
                    if(!simulation.Api().ReadState || !simulation.Api().ReadState(simulation.Instance(),&state))return CommandResult::Fatal("project.editor_simulation_missing","The current editor simulation state is unavailable.");
                    Entities.CanEditValues=!state.StepPending && (Entities.RuntimeDebug?state.Mode==editor::SimulationMode::Paused:!state.AuthoringBlocked && state.Mode!=editor::SimulationMode::Running);
                }
                if (!borrowed.Api().PopEvent)
                    return CommandResult::Fatal("project.editor_events_invalid", "Project editor events are unavailable.");
                editor::ButtonEvent event{};
                for (std::uint32_t count = 0; count <= editor::MaxEvents; ++count) {
                    const auto result = borrowed.Api().PopEvent(borrowed.Instance(), &event);
                    if (result == editor::Missing) break;
                    if (result != editor::Ok || count == editor::MaxEvents)
                        return CommandResult::Fatal("project.editor_events_failed", "Project editor event drain failed.");
                    if (Entities.MaterialInspector.SelectProjectFile(event)) continue;
                    if (event.Kind==editor::ButtonEvent::Action::Undo ||
                        event.Kind==editor::ButtonEvent::Action::Redo ||
                        event.Kind==editor::ButtonEvent::Action::EndEdit)
                        Entities.Edits.push_back(event);
                    else Windows.Dispatch(std::span(&event, 1));
                }
                std::optional<ControlLease<scene_content::SceneContentControlApi>> content;
                if(Content.IsValid()){auto acquired=context.Write(Content);if(!acquired)return CommandResult::Fatal(acquired.GetError().Code(),acquired.GetError().Message());content.emplace(std::move(acquired).Value());}
                if (ecs) Entities.Apply(ecs->Api(), ew, transform ? &transform->Api() : nullptr, tw,content?&content->Api():nullptr,content?content->Instance():nullptr);
                else Entities.Edits.clear();
                return CommandResult::Success();
            } else {
                const auto result = Windows.Publish(borrowed.Api(), borrowed.Instance(), [&] {
                    Entities.Capture(ecs ? &ecs->Api() : nullptr, ew, transform ? &transform->Api() : nullptr, tw);
                    std::optional<ControlLease<scene_content::SceneContentControlApi>> content;
                    if(Content.IsValid()){auto acquired=context.Read(Content);if(!acquired)return editor::Invalid;content.emplace(std::move(acquired).Value());}
                    CaptureContentOwners(Entities,content?&content->Api():nullptr,content?content->Instance():nullptr);
                    std::optional<ControlLease<render::RenderControlApi>> renderer;
                    if (Render.IsValid()) {
                        auto acquired = context.Read(Render);
                        if (!acquired) return editor::Invalid;
                        renderer.emplace(std::move(acquired).Value());
                    }
                    CaptureRenderers(Entities, ecs ? &ecs->Api() : nullptr, ew,
                        renderer ? &renderer->Api() : nullptr, renderer ? renderer->Instance() : nullptr);
                    return editor::Ok;
                });
                if(result==editor::Ok){editor::AuthorState author;author.Unsaved=Entities.ContentInstances.Snapshot.WorldDirty || bool(Entities.PendingAssociation);
                    author.Pending=Entities.ContentInstances.Snapshot.AuthorPending || bool(Entities.ContentInstances.Intent) || bool(Entities.ContentInstances.Waiting) || bool(Entities.ContentInstances.AssociationIntent);
                    if(!borrowed.Api().SetAuthorState || borrowed.Api().SetAuthorState(borrowed.Instance(),&author)!=editor::Ok)return CommandResult::Fatal("project.author_state_unavailable","World author status could not be published.");}
                if (result == editor::Ok && !State->Traced) {
                    State->Traced = true;
                    if (const auto* path = std::getenv("TYE_TEST_PROJECT_EDITOR_PANELS_TRACE"))
                        if (auto* trace = std::fopen(path, "a")) {
                            std::fprintf(trace, "Hierarchy=1 Inspector=2 World=3 Game=4 ecs=%u transform=%u\n",
                                unsigned(Entities.EcsInstalled), unsigned(Entities.TransformInstalled));
                            std::fclose(trace);
                        }
                }
                return result == editor::Ok
                    ? CommandResult::Success()
                    : CommandResult::Fatal("project.editor_publish_failed", "Project World window update failed.");
            }
        } catch (...) {
            return CommandResult::Fatal("project.editor_publish_failed", "Project World window raised an exception.");
        }
    }
};
}
void RegisterWorldEditorCommands(WorldCommandSystemHost& host) {
    auto state = std::make_shared<PanelState>();
    state->Windows.SetRevealOwner(host.OwnerGeneration());
    auto update = host.BeginUpdate();
    auto edit = update.Bind<PanelCommand<true>>(CommandSpec{.Name = "Project.Editor.ApplyEdits"}, state);
    auto publish = update.Bind<PanelCommand<false>>(CommandSpec{.Name = "Project.Editor.Publish"}, state);
    if (!edit || !publish || !update.DependsOn(publish.Value(), edit.Value()) ||
        !update.Export(EditorApplyEditsCommandPort, edit.Value()) ||
        !update.Export(EditorPublishCommandPort, publish.Value()) || !update.Commit())
        throw std::runtime_error("Project World editor command publication failed.");
}
}

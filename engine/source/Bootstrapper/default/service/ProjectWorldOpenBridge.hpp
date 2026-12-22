#pragma once

#include "ProjectSession.hpp"
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::service {

// One UI intent owns only its newly staged World. The existing RuntimeControl
// owns installation/activation/retirement; the Profile is never rewritten.
class ProjectWorldOpenBridge final {
public:
    void Update(ProjectSession& session, ModuleManager& modules,
                RuntimeControl& runtime, WorldManager& worlds) noexcept {
        try {
            if (_pending && _pending->Outcome == OpenOutcome::Abandoned) {
                Cancel(runtime, worlds);
                return;
            }
            auto provider = modules.AcquireCapability<editor::EditorDirectoryPanelApi>();
            if (!provider || !provider.Value()->TakeOpen || !provider.Value()->PublishOpen) {
                Cancel(runtime, worlds);
                return;
            }
            auto& api = *provider.Value().Get();
            if (!_pending) {
                editor::ProjectFileOpenRequest request;
                if (!api.TakeOpen(api.Context, &request)) return;
                Pending pending;
                pending.Request = request;
                pending.Owner = provider.Value().Owner();
                pending.Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                _pending = std::move(pending);
                if (request.StructSize < sizeof(request) || !request.RequestId ||
                    !request.PathSize || request.PathSize > editor::MaxDirectoryPanelPathBytes ||
                    std::memchr(request.Path, 0, request.PathSize) || request.Path[request.PathSize] != 0) {
                    Fail("The World open request is invalid.");
                } else {
                    auto resolved = session.ResolveWorldFile({request.Path, request.PathSize});
                    if (!resolved) Fail(resolved.GetError().Message());
                    else {
                        auto& item = *_pending;
                        item.Key = resolved.Value().Key;
                        const auto& definitions = session.Current().Assembly.Worlds;
                        const auto definition = std::find_if(definitions.begin(), definitions.end(),
                            [&](const auto& world) { return world.Key == item.Key; });
                        if (definition == definitions.end()) Fail("The World is absent from the active project plan.");
                        else {
                            // Install dependencies before consumers; registration already happened at project startup.
                            auto remaining = definition->Install;
                            while (!remaining.empty() && item.Outcome == OpenOutcome::Opening) {
                                auto ready = std::find_if(remaining.begin(), remaining.end(), [&](const auto& id) {
                                    const auto* descriptor = modules.GetDescriptor(modules.FindById(id));
                                    return descriptor && std::none_of(descriptor->Dependencies.begin(),
                                        descriptor->Dependencies.end(), [&](const auto& dependency) {
                                            return std::find(remaining.begin(), remaining.end(), dependency.Id) != remaining.end();
                                        });
                                });
                                if (ready == remaining.end()) Fail("World modules have missing packages or cyclic dependencies.");
                                else { item.Modules.push_back(*ready); remaining.erase(ready); }
                            }
                            if (item.Outcome == OpenOutcome::Opening) {
                                item.World = runtime.FindWorldByKey(item.Key);
                                if (item.World.IsValid() && worlds.IsActive(item.World)) {
                                    if (!worlds.IsRunnable(item.World)) Fail("The World is still changing; try again after it settles.");
                                    else item.Outcome = OpenOutcome::Ready;
                                } else {
                                    auto staged = runtime.StageWorld(item.Key);
                                    if (!staged) Fail(staged.GetError().Message());
                                    else { item.World = staged.Value(); item.Owned = true; }
                                }
                            }
                        }
                    }
                }
            }
            auto& item = *_pending;
            if (provider.Value().Owner() != item.Owner) {
                Cancel(runtime, worlds);
                return;
            }
            if (std::chrono::steady_clock::now() >= item.Deadline && item.Outcome == OpenOutcome::Opening)
                Fail("Opening the World timed out. See Console for the failed stage.");
            if (item.Outcome == OpenOutcome::Opening) {
                if (item.Ticket.IsValid()) {
                    const auto status = runtime.Query(item.Ticket);
                    if (status.State == RuntimeChangeState::Failed || status.State == RuntimeChangeState::Cancelled) {
                        Fail(status.Failure ? status.Failure->Message() : "World preparation was cancelled.");
                    } else if (status.State == RuntimeChangeState::Published) {
                        item.Ticket = {};
                        if (item.Activating) { item.Outcome = OpenOutcome::Ready; item.Owned = false; }
                    } else return;
                }
                if (item.Outcome == OpenOutcome::Opening && !item.Ticket.IsValid()) {
                    if (item.NextModule < item.Modules.size()) {
                        auto installed = runtime.Install(item.World, modules.FindById(item.Modules[item.NextModule]));
                        if (!installed) Fail(installed.GetError().Message());
                        else { item.Ticket = installed.Value(); ++item.NextModule; }
                    } else {
                        // Revalidate the content and committed Profile before graph publication.
                        auto resolved = session.ResolveWorldFile({item.Request.Path, item.Request.PathSize});
                        if (!resolved || item.Key != resolved.Value().Key)
                            Fail(resolved ? "The World binding changed while opening." : resolved.GetError().Message());
                        else {
                            auto activated = runtime.ActivateWorld(item.World);
                            if (!activated) Fail(activated.GetError().Message());
                            else { item.Ticket = activated.Value(); item.Activating = true; }
                        }
                    }
                }
            }
            if (item.Outcome == OpenOutcome::Failed) {
                if (!FinishCleanup(runtime, worlds)) return;
            }
            if (item.Outcome == OpenOutcome::Ready || item.Outcome == OpenOutcome::Failed) {
                const auto message = item.Failure.Message();
                const editor::ProjectFileOpenOutcome outcome{
                    sizeof(outcome), item.Request.RequestId,
                    item.Outcome == OpenOutcome::Ready ? 1u : 0u, item.World,
                    {message.data(), std::min<std::size_t>(message.size(), 1024)}};
                if (api.PublishOpen(api.Context, &outcome)) {
                    if (const auto* path = std::getenv("TYE_TEST_WORLD_OPEN_TRACE"))
                        if (auto* trace = std::fopen(path, "a")) {
                            std::fprintf(trace, "open %llu %s %u %u %u %s\n",
                                static_cast<unsigned long long>(item.Request.RequestId), item.Key.c_str(),
                                item.World.Index, item.World.Generation, outcome.Opened, item.Failure.Message().data());
                            std::fclose(trace);
                        }
                    _pending.reset();
                }
            }
        } catch (...) { Fail("The project World open operation failed."); }
    }

    void Cancel(RuntimeControl& runtime, WorldManager& worlds) noexcept {
        if (!_pending) return;
        _pending->Outcome = OpenOutcome::Abandoned;
        try {
            if (FinishCleanup(runtime, worlds)) _pending.reset();
        } catch (...) {} // Keep the original intent and its cleanup responsibility.
    }

private:
    enum class OpenOutcome { Opening, Ready, Failed, Abandoned };
    struct Pending final {
        editor::ProjectFileOpenRequest Request;
        ModuleGenerationOwner Owner;
        WorldHandle World;
        RuntimeChangeTicket Ticket, Cleanup;
        std::vector<std::string> Modules;
        std::string Key;
        Error Failure;
        std::size_t NextModule = 0;
        std::chrono::steady_clock::time_point Deadline;
        OpenOutcome Outcome = OpenOutcome::Opening;
        bool Owned = false, Activating = false;
    };
    bool FinishCleanup(RuntimeControl& runtime, WorldManager& worlds) {
        auto& item = *_pending;
        const auto terminal = [](RuntimeChangeState state) {
            return state == RuntimeChangeState::Published ||
                state == RuntimeChangeState::Failed || state == RuntimeChangeState::Cancelled;
        };
        // Cancellation is only a request. Preserve the ticket until its original
        // transaction settles, including a publication that won the race.
        if (item.Ticket.IsValid()) {
            auto status = runtime.Query(item.Ticket);
            if (!terminal(status.State)) {
                static_cast<void>(runtime.Cancel(item.Ticket));
                status = runtime.Query(item.Ticket);
                if (!terminal(status.State)) return false;
            }
            if (item.Activating && status.State == RuntimeChangeState::Published)
                item.Owned = false;
            item.Ticket = {};
        }
        if (item.Cleanup.IsValid()) {
            const auto status = runtime.Query(item.Cleanup);
            if (!terminal(status.State)) return false;
            item.Cleanup = {};
            // A failed/cancelled destroy has not transferred the World owner.
            // Reconcile the actual World below and retry the same responsibility.
        }
        if (!item.Owned) return true;
        const auto* world = worlds.Get(item.World);
        if (!world || !world->ActivationStaged) {
            // An adopted World stays adopted even if it has since been paused.
            item.Owned = false;
            return true;
        }
        auto cleanup = runtime.DestroyWorld(item.World);
        if (cleanup) item.Cleanup = cleanup.Value();
        return false; // Admission alone does not prove successful removal.
    }
    void Fail(std::string_view message) noexcept {
        if (!_pending) return;
        _pending->Outcome = OpenOutcome::Failed;
        _pending->Failure = Error("project.world_open_failed", message);
    }
    std::optional<Pending> _pending;
};
} // namespace tye::service

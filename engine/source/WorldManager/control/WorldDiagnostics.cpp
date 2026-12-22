#include "WorldManagerPrivate.hpp"

namespace tye {
bool WorldManager::HasLocal(
    WorldHandle world,
    TypeId type) const noexcept {
    const auto* record = _worlds.Get(world);
    return record != nullptr && record->Locals.contains(type);
}

bool WorldManager::HasStatic(TypeId type) const noexcept {
    return _statics.contains(type);
}

bool WorldManager::HasStaticSystem(TypeId type) const noexcept {
    return _staticSystems.contains(type);
}

WorldSystemHost* WorldManager::GetWorldSystemHost(
    WorldHandle world) noexcept {
    auto* record = _worlds.Get(world);
    return record == nullptr ? nullptr : record->RootSystemHost.get();
}

const WorldSystemHost* WorldManager::GetWorldSystemHost(
    WorldHandle world) const noexcept {
    const auto* record = _worlds.Get(world);
    return record == nullptr ? nullptr : record->RootSystemHost.get();
}

std::vector<WorldHandle> WorldManager::GetActiveWorlds() const {
    std::vector<WorldHandle> result;
    _worlds.ForEach([&](WorldHandle handle, const World& world) {
        if (_projectedDestroyedWorld.IsValid() &&
            handle == _projectedDestroyedWorld) {
            return;
        }
        if (world.ActivationStaged && handle != _projectedActivatedWorld) {
            return;
        }
        result.push_back(handle);
    });
    return result;
}

WorldManagerDiagnosticSnapshot WorldManager::DiagnosticSnapshot() const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    WorldManagerDiagnosticSnapshot result;
    result.PublicationFingerprint = PublicationFingerprint();
    try {
        _worlds.ForEach([&](WorldHandle handle, const World& world) {
            WorldDiagnosticRecord record;
            record.Handle = handle;
            record.Name = world.Name;
            record.State = world.State;
            record.Validation = world.Validation;
            record.ModuleMode = world.ModuleMode;
            record.BindingRevision = world.BindingRevision;
            record.CodeRevision = world.CodeRevision;
            record.RootSystemHost =
                world.RootSystemHost == nullptr
                    ? 0
                    : world.RootSystemHost->Id();
            record.Controls.reserve(world.Locals.size());
            record.ControlInstances.reserve(world.Locals.size());
            for (const auto& [type, entry] : world.Locals) {
                record.Controls.push_back(type);
                const auto* host = EntrySystemHost(entry);
                record.ControlInstances.push_back({type,
                    entry.Lifecycle ? entry.Lifecycle->Name : std::string{},
                    entry.Owner, host ? host->Id() : 0});
            }
            record.Systems.reserve(world.Systems.size());
            for (const auto& [type, entry] : world.Systems) {
                static_cast<void>(entry);
                record.Systems.push_back(type);
            }
            record.Bindings.reserve(world.InstalledModules.size());
            for (const auto& [module, owner] : world.InstalledModules) {
                static_cast<void>(module);
                record.Bindings.push_back(
                    WorldModuleBindingDiagnostic{owner, false});
            }
            for (const auto& [identity, binding] :
                 _launcherState->Bindings) {
                static_cast<void>(identity);
                if (binding.View.World == handle) {
                    record.LauncherBindings.push_back(
                        WorldLauncherBindingDiagnostic{
                            binding.View,
                            binding.LauncherUnit,
                            binding.WorldUnit,
                        });
                }
            }
            std::sort(record.Controls.begin(), record.Controls.end());
            std::sort(record.ControlInstances.begin(), record.ControlInstances.end(),
                [](const auto& a, const auto& b) { return a.Type < b.Type; });
            std::sort(record.Systems.begin(), record.Systems.end());
            std::sort(
                record.Bindings.begin(), record.Bindings.end(),
                [](const auto& left, const auto& right) {
                    if (left.Owner.Module.Index != right.Owner.Module.Index) {
                        return left.Owner.Module.Index < right.Owner.Module.Index;
                    }
                    if (left.Owner.Module.Generation !=
                        right.Owner.Module.Generation) {
                        return left.Owner.Module.Generation <
                               right.Owner.Module.Generation;
                    }
                    return left.Owner.CodeGeneration <
                           right.Owner.CodeGeneration;
                });
            std::sort(
                record.LauncherBindings.begin(),
                record.LauncherBindings.end(),
                [](const auto& left, const auto& right) {
                    if (left.View.Binding.Index !=
                        right.View.Binding.Index) {
                        return left.View.Binding.Index <
                               right.View.Binding.Index;
                    }
                    return left.View.Binding.Generation <
                           right.View.Binding.Generation;
                });
            result.Worlds.push_back(std::move(record));
        });
        for (const auto& [module, owner] : _staticModuleBindings) {
            static_cast<void>(module);
            result.StaticBindings.push_back(
                WorldModuleBindingDiagnostic{owner, true});
        }
        result.LauncherInstanceCount = _launcherState->Instances.size();
        result.LauncherBindings.reserve(_launcherState->Bindings.size());
        for (const auto& [identity, binding] : _launcherState->Bindings) {
            static_cast<void>(identity);
            result.LauncherBindings.push_back(
                WorldLauncherBindingDiagnostic{
                    binding.View,
                    binding.LauncherUnit,
                    binding.WorldUnit,
                });
        }
        std::sort(
            result.Worlds.begin(), result.Worlds.end(),
            [](const auto& left, const auto& right) {
                if (left.Handle.Index != right.Handle.Index) {
                    return left.Handle.Index < right.Handle.Index;
                }
                return left.Handle.Generation < right.Handle.Generation;
            });
        std::sort(
            result.StaticBindings.begin(), result.StaticBindings.end(),
            [](const auto& left, const auto& right) {
                if (left.Owner.Module.Index != right.Owner.Module.Index) {
                    return left.Owner.Module.Index < right.Owner.Module.Index;
                }
                if (left.Owner.Module.Generation !=
                    right.Owner.Module.Generation) {
                    return left.Owner.Module.Generation <
                           right.Owner.Module.Generation;
                }
                    return left.Owner.CodeGeneration <
                       right.Owner.CodeGeneration;
            });
        std::sort(
            result.LauncherBindings.begin(),
            result.LauncherBindings.end(),
            [](const auto& left, const auto& right) {
                if (left.View.Binding.Index != right.View.Binding.Index) {
                    return left.View.Binding.Index < right.View.Binding.Index;
                }
                return left.View.Binding.Generation <
                       right.View.Binding.Generation;
            });
    } catch (...) {
        result.Complete = false;
        result.Worlds.clear();
        result.StaticBindings.clear();
        result.LauncherInstanceCount = 0;
        result.LauncherBindings.clear();
    }
    if (PublicationFingerprint() != result.PublicationFingerprint) {
        result.Complete = false;
    }
    return result;
}
} // namespace tye

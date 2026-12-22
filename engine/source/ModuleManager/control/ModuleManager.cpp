#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <set>
#include <string_view>
#include <utility>


namespace tye {
bool module_manager_test::SeedCapabilityRevisionForTest(ModuleManager& manager, std::uint64_t revision) {
    const auto current = std::atomic_load_explicit(&manager._capabilitySnapshot, std::memory_order_acquire);
    if (!current || revision < current->Revision || current->Revision == UINT64_MAX) return false;
    auto next = std::make_shared<ModuleManager::CapabilityRegistrySnapshot>(*current);
    next->Revision = revision;
    manager.PublishCapabilitySnapshot(std::move(next));
    return true;
}
namespace {

template <typename Collection, typename IdGetter>
bool HasRegistrationId(
    const Collection& collection,
    TypeId id,
    IdGetter&& getId) {
    return std::any_of(
        collection.begin(),
        collection.end(),
        [&](const auto& registration) { return getId(registration) == id; });
}

bool DependsOn(
    const ModuleDescriptorSnapshot& dependent,
    const ModuleDescriptorSnapshot& dependency) {
    return std::any_of(
        dependent.Dependencies.begin(),
        dependent.Dependencies.end(),
        [&](const auto& candidate) {
            return candidate.Id == dependency.Id;
        });
}

std::optional<std::array<std::uint32_t, 3>> ParseVersion(
    std::string_view text) {
    std::array<std::uint32_t, 3> result{};
    std::size_t begin = 0;
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto separator = text.find('.', begin);
        const auto end = separator == std::string_view::npos
                             ? text.size()
                             : separator;
        if (begin == end || (index + 1 < result.size() &&
                             separator == std::string_view::npos) ||
            (index + 1 == result.size() &&
             separator != std::string_view::npos)) {
            return std::nullopt;
        }
        const auto converted = std::from_chars(
            text.data() + begin, text.data() + end, result[index]);
        if (converted.ec != std::errc{} ||
            converted.ptr != text.data() + end) {
            return std::nullopt;
        }
        begin = end + 1;
    }
    return result;
}

bool Satisfies(
    std::string_view version,
    const ModuleDependencySnapshot& requirement) {
    const auto candidate = ParseVersion(version);
    const auto minimum = ParseVersion(requirement.MinInclusive);
    const auto maximum = ParseVersion(requirement.MaxExclusive);
    return candidate && minimum && maximum &&
           *candidate >= *minimum && *candidate < *maximum;
}

}  // namespace

Result<ModuleHandle> ModuleManager::RegisterModule(
    std::string name,
    std::uint64_t codeGeneration) {
    return RegisterCodeOwner(
        std::move(name),
        CodeOwnerKind::RuntimeModule,
        codeGeneration);
}

ModuleManagerDiagnosticSnapshot ModuleManager::DiagnosticSnapshot() const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    ModuleManagerDiagnosticSnapshot result;
    result.CapabilityRevision = CapabilityRevision();
    try {
        result.ProcessCleanup = ProcessCleanupDiagnosticSnapshot();
        _modules.ForEach([&](ModuleHandle handle, const Module& module) {
            ModuleDiagnosticRecord record;
            record.Handle = handle;
            record.Name = module.Name;
            record.OwnerKind = module.OwnerKind;
            record.State = module.State;
            record.Preferred = GetPreferredGeneration(handle);
            if (module.Descriptor.has_value()) {
                record.DescriptorId = module.Descriptor->Id;
                record.DescriptorVersion = module.Descriptor->Version;
                record.Kind = module.Descriptor->Kind;
                record.GenerationPolicy =
                    module.Descriptor->GenerationPolicy;
            }
            record.Residents = SnapshotResidentGenerations(handle);
            result.Modules.push_back(std::move(record));
        });
        std::sort(
            result.Modules.begin(), result.Modules.end(),
            [](const auto& left, const auto& right) {
                if (left.Handle.Index != right.Handle.Index) {
                    return left.Handle.Index < right.Handle.Index;
                }
                return left.Handle.Generation < right.Handle.Generation;
            });
    } catch (...) {
        result.Complete = false;
        result.Modules.clear();
        result.ProcessCleanup = {};
    }
    if (CapabilityRevision() != result.CapabilityRevision) {
        result.Complete = false;
    }
    return result;
}

Result<ModuleHandle> ModuleManager::RegisterHostGeneration(
    std::string name,
    std::uint64_t codeGeneration) {
    return RegisterCodeOwner(
        std::move(name), CodeOwnerKind::Host, codeGeneration);
}

Result<ModuleHandle> ModuleManager::RegisterProjectRuntimeGeneration(
    std::string projectId,
    std::uint64_t codeGeneration) {
    if (projectId.empty()) {
        return Result<ModuleHandle>::Failure(
            "project_runtime.empty_id",
            "A ProjectRuntime code generation requires a project id.");
    }
    return RegisterCodeOwner(
        "ProjectRuntime/" + std::move(projectId),
        CodeOwnerKind::ProjectRuntime,
        codeGeneration);
}

Result<ModuleHandle> ModuleManager::RegisterCodeOwner(
    std::string name,
    CodeOwnerKind kind,
    std::uint64_t codeGeneration) {
    if (name.empty()) {
        return Result<ModuleHandle>::Failure(
            "code_owner.empty_name",
            "A code owner must have a non-empty name.");
    }

    if (codeGeneration == 0) {
        return Result<ModuleHandle>::Failure(
            "code_owner.invalid_generation",
            "A code owner generation must be greater than zero.");
    }

    const auto handle = _modules.Emplace(Module{
        std::move(name),
        kind,
        ModuleState::Active,
        codeGeneration,
        std::nullopt,
        std::make_shared<CodeGenerationLifetime>(),
    });
    const ModuleGenerationOwner owner{handle, codeGeneration};
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Construct,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            kind == CodeOwnerKind::RuntimeModule
                ? "module.registered"
                : "code_owner.registered",
            kind == CodeOwnerKind::RuntimeModule
                ? "Runtime module generation registered."
                : "Non-module code generation registered.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<ModuleHandle>::Success(handle);
}

bool ModuleManager::IsActive(ModuleHandle handle) const noexcept {
    const auto* module = _modules.Get(handle);
    return module != nullptr && module->State == ModuleState::Active;
}

const Module* ModuleManager::Get(ModuleHandle handle) const noexcept {
    return _modules.Get(handle);
}

Module* ModuleManager::Get(ModuleHandle handle) noexcept {
    return _modules.Get(handle);
}

Result<void> ModuleManager::ApplyHostAsyncSupport(ModuleDescriptorSnapshot& descriptor) const {
    return service::ApplyHostAsyncSupport(descriptor, _hostInterfaces);
}

Result<void> service::ApplyHostAsyncSupport(ModuleDescriptorSnapshot& descriptor,
    std::span<const HostInterfaceContract> hostInterfaces) {
    auto& async = descriptor.Async;
    if (!abi::NormalizeHostRequests(async.HostRequests, async.RequiredFeatures, async.OptionalFeatures, descriptor.AsyncPresent))
        return Result<void>::Failure("module.host_requests_invalid", "The explicit Host request directory is invalid.");
    if (!descriptor.AsyncPresent) return Result<void>::Success();
    auto grant = async.Grant;
    std::uint64_t missing = 0;
    const auto checkFeature = [&](const std::string& feature, std::uint32_t flags) -> bool {
        TyeHostRequestV1 expected[7];
        const auto count = TyeKnownFeatureContractRequirementsV1(
            {feature.data(), feature.size()}, flags, expected, 7);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& e = expected[i];
            const auto found = std::find_if(async.HostRequests.begin(), async.HostRequests.end(), [&](const auto& r) {
                return r.Feature == feature && r.InterfaceId == e.InterfaceId && r.Scope == e.Scope;
            });
            if (found == async.HostRequests.end()) return false;
            // A short prefix cannot claim a feature with missing operations.
            if (found->MinimumPrefixSize < e.MinimumPrefixSize) return false;
        }
        return true;
    };
    for (const auto& f : async.RequiredFeatures)
        if (!checkFeature(f, TYE_PROTOCOL_REQUIRED))
            return Result<void>::Failure("module.host_request_chain_incomplete", "A required operation tuple is missing.");
    for (const auto& f : async.OptionalFeatures)
        if (!checkFeature(f, TYE_PROTOCOL_OPTIONAL))
            return Result<void>::Failure("module.host_request_chain_incomplete", "An optional declaration omits its operation chain.");
    const auto match = [&](const abi::HostRequest& r) -> const HostInterfaceContract* {
        const auto bit = service::AsyncFeatureBit(r.Feature);
        for (const auto& h : hostInterfaces)
            if (h.Id == r.InterfaceId && h.Hash == r.ContractHash && h.Version == r.InterfaceVersion &&
                h.Scope == r.Scope && h.Lifetime == r.Lifetime && h.AcceptsPrefix(r.MinimumPrefixSize) &&
                bit && (h.Operations & bit) == bit) return &h;
        return nullptr;
    };
    for (const auto& r : async.HostRequests) {
        const auto bit = service::AsyncFeatureBit(r.Feature);
        if (!match(r)) {
            if (r.Flags == TYE_PROTOCOL_REQUIRED)
                return Result<void>::Failure("runtime_module.required_host_extension_unavailable", "The exact required Host contract is unavailable.");
            missing |= bit;
            if (!async.SynchronousFallback)
                return Result<void>::Failure("runtime_module.optional_async_fallback_missing", "Unavailable optional contract requires synchronous fallback.");
            grant.SynchronousFallbackSelected = true;
        }
    }
    grant.GrantedFeatures &= ~missing;
    if ((grant.GrantedFeatures & AsyncWorkCompletionFeatureMask) != AsyncWorkCompletionFeatureMask)
        grant.GrantedFeatures &= ~(AsyncWorkCompletionFeatureMask |
            TYE_ABI_ASYNC_FEATURE_RESULT_BORROW | TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE);
    if ((grant.GrantedFeatures & grant.RequiredFeatures) != grant.RequiredFeatures)
        return Result<void>::Failure("runtime_module.required_host_extension_unavailable", "Required dependencies are unavailable.");
    if ((grant.OptionalFeatures & ~grant.GrantedFeatures) != 0) {
        if (!async.SynchronousFallback)
            return Result<void>::Failure("runtime_module.optional_async_fallback_missing", "Incomplete optional operation chain requires fallback.");
        grant.SynchronousFallbackSelected = true;
    }
    auto selected = std::make_shared<HostContractSelection>();
    selected->MetadataBudgetLifetime = descriptor.MetadataBudgetLifetime;
    selected->Contracts.reserve(async.HostRequests.size());
    for (const auto& r : async.HostRequests) {
        const auto bit = service::AsyncFeatureBit(r.Feature);
        if ((grant.GrantedFeatures & bit) == 0) continue;
        const auto* actual = match(r);
        if (!actual) return Result<void>::Failure("module.host_selection_invalid", "Granted contract lost its support evidence.");
        selected->Contracts.push_back({bit, service::HashAsyncText(r.Feature), *actual, r.MinimumPrefixSize});
    }
    grant.SelectionFingerprint = selected->Fingerprint();
    grant.Selection = std::move(selected);
    grant.PolicyRevision = AsyncHostPolicyRevision;
    async.Grant = std::move(grant);
    return Result<void>::Success();
}

Result<void> ModuleManager::InstallDescriptor(
    ModuleHandle handle,
    ModuleDescriptorSnapshot descriptor) {
    auto supported = ApplyHostAsyncSupport(descriptor);
    if (!supported) return supported;
    auto* module = _modules.Get(handle);
    if (module == nullptr ||
        (module->State != ModuleState::Active &&
         module->State != ModuleState::Loading)) {
        return Result<void>::Failure(
            "module.invalid_handle",
            "Cannot install a descriptor on an inactive module.");
    }
    if (module->OwnerKind != CodeOwnerKind::RuntimeModule) {
        return Result<void>::Failure(
            "module.descriptor_for_non_module",
            "Only a RuntimeModule code owner can install module descriptors.");
    }
    if (module->Descriptor.has_value()) {
        return Result<void>::Failure(
            "module.descriptor_already_installed",
            "The module generation already has a runtime descriptor.");
    }
    if (descriptor.Id.empty() || descriptor.Id != module->Name) {
        return Result<void>::Failure(
            "module.descriptor_identity_mismatch",
            "The runtime descriptor id must match the registered module name.");
    }

    for (const auto& dependency : descriptor.Dependencies) {
        const auto dependencyHandle = FindById(dependency.Id);
        const auto* dependencyDescriptor = GetDescriptor(dependencyHandle);
        if (dependencyDescriptor == nullptr ||
            !Satisfies(dependencyDescriptor->Version, dependency)) {
            return Result<void>::Failure(
                "module.dependency_unavailable",
                "A declared module dependency is missing or outside its version range.");
        }
    }

    Error collision;
    _modules.ForEach([&](ModuleHandle otherHandle, const Module& other) {
        if (!collision.Code().empty() || otherHandle == handle ||
            other.State != ModuleState::Active ||
            !other.Descriptor.has_value()) {
            return;
        }
        const auto& existing = *other.Descriptor;
        if (existing.Id == descriptor.Id) {
            collision = Error{
                "module.duplicate_id",
                "Another active module generation already uses this module id.",
            };
            return;
        }
        for (const auto& type : descriptor.DataTypes) {
            if (HasRegistrationId(
                    existing.DataTypes,
                    type.Type,
                    [](const auto& value) { return value.Type; })) {
                collision = Error{
                    "module.data_type_collision",
                    "A Data TypeId is already registered by another module.",
                };
                return;
            }
        }
        for (const auto& control : descriptor.Controls) {
            if (HasRegistrationId(
                    existing.Controls,
                    control.Type,
                    [](const auto& value) { return value.Type; })) {
                collision = Error{
                    "module.control_collision",
                    "A Control TypeId is already registered by another module.",
                };
                return;
            }
        }
        for (const auto& system : descriptor.Systems) {
            if (HasRegistrationId(
                    existing.Systems,
                    system.Type,
                    [](const auto& value) { return value.Type; })) {
                collision = Error{
                    "module.system_collision",
                    "A System TypeId is already registered by another module.",
                };
                return;
            }
        }
        for (const auto& launcher : descriptor.Launchers) {
            if (HasRegistrationId(
                    existing.Launchers,
                    launcher.Launcher,
                    [](const auto& value) { return value.Launcher; })) {
                collision = Error{
                    "module.launcher_collision",
                    "A Launcher TypeId is already registered by another module.",
                };
                return;
            }
        }
        for (const auto& loader : descriptor.ResourceLoaders) {
            if (HasRegistrationId(
                    existing.ResourceLoaders,
                    loader.Loader,
                    [](const auto& value) { return value.Loader; })) {
                collision = Error{
                    "module.resource_loader_collision",
                    "A ResourceLoader TypeId is already registered by another module.",
                };
                return;
            }
        }
        for (const auto& capability : descriptor.Capabilities) {
            if (HasRegistrationId(
                    existing.Capabilities,
                    capability.Capability,
                    [](const auto& value) { return value.Capability; })) {
                collision = Error{
                    "module.capability_collision",
                    "A Capability TypeId is already registered by another module.",
                };
                return;
            }
        }
    });
    if (!collision.Code().empty()) {
        return Result<void>::Failure(std::move(collision));
    }

    auto capabilities = BuildCapabilitySnapshot(
        handle, module->CodeGeneration, descriptor);
    if (!capabilities) {
        return Result<void>::Failure(capabilities.GetError());
    }
    module->Descriptor = std::move(descriptor);
    PublishCapabilitySnapshot(std::move(capabilities).Value());
    const ModuleGenerationOwner owner{handle, module->CodeGeneration};
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Load,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            "module.descriptor_installed",
            "The runtime copied and installed a module.cpp registration descriptor.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<void>::Success();
}

Result<void> ModuleManager::ReplaceDescriptorAtEpochBoundary(
    ModuleHandle handle,
    ModuleDescriptorSnapshot descriptor,
    std::uint64_t codeGeneration) {
    auto supported = ApplyHostAsyncSupport(descriptor);
    if (!supported) return supported;
    auto* module = _modules.Get(handle);
    if (module == nullptr || module->State != ModuleState::Active ||
        module->OwnerKind != CodeOwnerKind::RuntimeModule ||
        !module->Descriptor.has_value()) {
        return Result<void>::Failure(
            "module.reload_invalid_handle",
            "Only an active runtime module descriptor can be replaced.");
    }
    if (descriptor.Id != module->Descriptor->Id ||
        descriptor.Kind != module->Descriptor->Kind) {
        return Result<void>::Failure(
            "module.reload_identity_mismatch",
            "A replacement descriptor must preserve module id and kind.");
    }
    if (codeGeneration <= module->CodeGeneration) {
        return Result<void>::Failure(
            "module.reload_generation_not_newer",
            "A replacement code generation must be newer than the active one.");
    }
    auto validated = ValidateReplacementDescriptor(handle, descriptor);
    if (!validated) {
        return validated;
    }

    auto capabilities = BuildCapabilitySnapshot(
        handle, codeGeneration, descriptor);
    if (!capabilities) {
        return Result<void>::Failure(capabilities.GetError());
    }
    PublishReplacementDescriptorAtEpochBoundary(
        handle,
        std::move(descriptor),
        codeGeneration,
        std::move(capabilities).Value());
    const ModuleGenerationOwner owner{handle, codeGeneration};
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::EpochBoundary,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            "module.descriptor_replaced",
            "ModuleManager atomically published a replacement descriptor generation.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<void>::Success();
}

void ModuleManager::PublishReplacementDescriptorAtEpochBoundary(
    ModuleHandle handle,
    ModuleDescriptorSnapshot descriptor,
    std::uint64_t codeGeneration,
    std::shared_ptr<const CapabilityRegistrySnapshot> capabilities) noexcept {
    auto* module = _modules.Get(handle);
    if (module == nullptr) {
        return;
    }
    module->Descriptor = std::move(descriptor);
    module->CodeGeneration = codeGeneration;
    PublishCapabilitySnapshot(std::move(capabilities));
}

Result<void> ModuleManager::ValidateReplacementDescriptor(
    ModuleHandle handle,
    const ModuleDescriptorSnapshot& descriptor) const {
    const auto* module = _modules.Get(handle);
    if (module == nullptr || !module->Descriptor ||
        descriptor.Id != module->Descriptor->Id ||
        descriptor.Kind != module->Descriptor->Kind) {
        return Result<void>::Failure(
            "module.reload_identity_mismatch",
            "A replacement descriptor must preserve module id and kind.");
    }
    for (const auto& dependency : descriptor.Dependencies) {
        const auto dependencyHandle = FindById(dependency.Id);
        const auto* dependencyDescriptor = GetDescriptor(dependencyHandle);
        if (dependencyDescriptor == nullptr ||
            !Satisfies(dependencyDescriptor->Version, dependency)) {
            return Result<void>::Failure(
                "module.dependency_unavailable",
                "A replacement dependency is missing or outside its version range.");
        }
    }

    // Validate the projected graph, including contracts held by existing
    // consumers. Checking just the replacement's outgoing edges misses both
    // reverse version constraints and a new path back to the replacement.
    std::uint64_t count = 0;
    _modules.ForEach([&](ModuleHandle, const Module&) { ++count; });
    if (count > (UINT64_MAX - 256) / 256) return Result<void>::Failure(
        "module.dependency_graph_capacity", "Dependency validation scratch extent overflowed.");
    // Includes both hash indexes, their buckets/nodes and the iterative stack.
    auto scratch = ReserveLifecycleScratch(256 + count * 256);
    if (!scratch) return Result<void>::Failure(scratch.GetError());
    std::unordered_map<std::string_view, const ModuleDescriptorSnapshot*> graph;
    bool incompatibleConsumer = false;
    _modules.ForEach([&](ModuleHandle otherHandle, const Module& other) {
        if ((other.State != ModuleState::Active && other.State != ModuleState::Draining) || !other.Descriptor) return;
        const auto& installed = otherHandle == handle ? descriptor : *other.Descriptor;
        graph.emplace(installed.Id, &installed);
        if (otherHandle != handle) for (const auto& dependency : installed.Dependencies)
            if (dependency.Id == descriptor.Id && !Satisfies(descriptor.Version, dependency))
                incompatibleConsumer = true;
    });
    if (incompatibleConsumer) return Result<void>::Failure(
        "module.dependent_version_mismatch", "The replacement version is outside an existing consumer's dependency range.");
    std::unordered_map<const ModuleDescriptorSnapshot*, std::uint8_t> colors;
    std::vector<std::pair<const ModuleDescriptorSnapshot*, std::size_t>> stack;
    colors.reserve(graph.size()); stack.reserve(graph.size());
    for (const auto& [id, root] : graph) {
        static_cast<void>(id);
        if (colors[root] == 2) continue;
        colors[root] = 1;
        stack.emplace_back(root, 0);
        while (!stack.empty()) {
            auto& [node, next] = stack.back();
            if (next == node->Dependencies.size()) {
                colors[node] = 2; stack.pop_back(); continue;
            }
            const auto found = graph.find(node->Dependencies[next++].Id);
            if (found == graph.end()) continue; // Other owners validate their own missing inputs.
            auto& color = colors[found->second];
            if (color == 1) return Result<void>::Failure(
                "module.dependency_cycle", "The replacement introduces a cycle in the loaded module dependency graph.");
            if (color == 2) continue;
            color = 1;
            stack.emplace_back(found->second, 0);
        }
    }

    Error collision;
    _modules.ForEach([&](ModuleHandle otherHandle, const Module& other) {
        if (!collision.Code().empty() || otherHandle == handle ||
            other.State != ModuleState::Active || !other.Descriptor) {
            return;
        }
        const auto& existing = *other.Descriptor;
        const auto collides = [&](const auto& replacements,
                                  const auto& installed,
                                  auto replacementId,
                                  auto installedId) {
            return std::any_of(
                replacements.begin(),
                replacements.end(),
                [&](const auto& replacement) {
                    return HasRegistrationId(
                        installed,
                        replacementId(replacement),
                        installedId);
                });
        };
        if (collides(
                descriptor.DataTypes,
                existing.DataTypes,
                [](const auto& value) { return value.Type; },
                [](const auto& value) { return value.Type; })) {
            collision = {"module.data_type_collision",
                         "A replacement Data TypeId is already registered."};
        } else if (collides(
                       descriptor.Controls,
                       existing.Controls,
                       [](const auto& value) { return value.Type; },
                       [](const auto& value) { return value.Type; })) {
            collision = {"module.control_collision",
                         "A replacement Control TypeId is already registered."};
        } else if (collides(
                       descriptor.Systems,
                       existing.Systems,
                       [](const auto& value) { return value.Type; },
                       [](const auto& value) { return value.Type; })) {
            collision = {"module.system_collision",
                         "A replacement System TypeId is already registered."};
        } else if (collides(
                       descriptor.Launchers,
                       existing.Launchers,
                       [](const auto& value) { return value.Launcher; },
                       [](const auto& value) { return value.Launcher; })) {
            collision = {"module.launcher_collision",
                         "A replacement Launcher TypeId is already registered."};
        } else if (collides(
                       descriptor.ResourceLoaders,
                       existing.ResourceLoaders,
                       [](const auto& value) { return value.Loader; },
                       [](const auto& value) { return value.Loader; })) {
            collision = {"module.resource_loader_collision",
                         "A replacement ResourceLoader TypeId is already registered."};
        } else if (collides(
                       descriptor.Capabilities,
                       existing.Capabilities,
                       [](const auto& value) { return value.Capability; },
                       [](const auto& value) { return value.Capability; })) {
            collision = {"module.capability_collision",
                         "A replacement Capability TypeId is already registered."};
        }
    });
    if (!collision.Code().empty()) {
        return Result<void>::Failure(std::move(collision));
    }
    return Result<void>::Success();
}

const ModuleDescriptorSnapshot* ModuleManager::GetDescriptor(
    ModuleHandle handle) const noexcept {
    const auto* module = _modules.Get(handle);
    return module == nullptr || !module->Descriptor.has_value()
               ? nullptr
               : &*module->Descriptor;
}

ModuleHandle ModuleManager::FindById(
    const std::string& moduleId) const noexcept {
    ModuleHandle result;
    _modules.ForEach([&](ModuleHandle handle, const Module& module) {
        if (!result.IsValid() && module.State == ModuleState::Active &&
            module.Descriptor.has_value() &&
            module.Descriptor->Id == moduleId) {
            result = handle;
        }
    });
    return result;
}

std::vector<ModuleHandle> ModuleManager::GetDependents(
    ModuleHandle handle) const {
    std::vector<ModuleHandle> result;
    const auto* dependency = GetDescriptor(handle);
    if (dependency == nullptr) {
        return result;
    }
    _modules.ForEach([&](ModuleHandle otherHandle, const Module& other) {
        if (otherHandle == handle || other.State != ModuleState::Active ||
            !other.Descriptor.has_value()) {
            return;
        }
        if (DependsOn(*other.Descriptor, *dependency)) {
            result.push_back(otherHandle);
        }
    });
    return result;
}

Result<void> ModuleManager::BeginUnload(ModuleHandle handle) {
    auto* module = _modules.Get(handle);
    if (module == nullptr) {
        return Result<void>::Failure(
            "module.invalid_handle", "Cannot unload an inactive module.");
    }
    if (module->State != ModuleState::Active) {
        return Result<void>::Failure(
            "module.invalid_state", "Module is already leaving Active state.");
    }
    const auto externalLeases = module->Lifetime == nullptr
                                    ? 0
                                    : module->Lifetime->ExternalLeases.load(
                                          std::memory_order_acquire);
    if (externalLeases != 0) {
        return Result<void>::Failure(
            "module.check_point_busy",
            "The code generation still has " +
                std::to_string(externalLeases) + " active lease(s).");
    }
    if (!GetDependents(handle).empty()) {
        return Result<void>::Failure(
            "module.has_dependents",
            "A module cannot unload while active modules depend on its public contract.");
    }

    module->State = ModuleState::Draining;
    const ModuleGenerationOwner owner{handle, module->CodeGeneration};
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Quiesce,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            "module.draining",
            "Module stopped accepting new commands.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<void>::Success();
}

Result<void> ModuleManager::CancelUnload(ModuleHandle handle) {
    auto* module = _modules.Get(handle);
    if (module == nullptr) {
        return Result<void>::Failure(
            "module.invalid_handle", "Cannot reactivate an inactive module.");
    }
    if (module->State != ModuleState::Draining) {
        return Result<void>::Failure(
            "module.not_draining",
            "Only a Draining module can return to Active state.");
    }

    module->State = ModuleState::Active;
    const ModuleGenerationOwner owner{handle, module->CodeGeneration};
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            "module.unload_cancelled",
            "Module unload was cancelled and the generation is Active again.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<void>::Success();
}

Result<void> ModuleManager::InvalidateAtEpochBoundary(ModuleHandle handle) {
    auto* module = _modules.Get(handle);
    if (module == nullptr) {
        return Result<void>::Failure(
            "module.invalid_handle", "Cannot invalidate an inactive module.");
    }
    if (module->State != ModuleState::Draining) {
        return Result<void>::Failure(
            "module.not_draining",
            "A module must drain before CheckPoint invalidation.");
    }
    const auto externalLeases = module->Lifetime == nullptr
                                    ? 0
                                    : module->Lifetime->ExternalLeases.load(
                                          std::memory_order_acquire);
    if (externalLeases != 0) {
        return Result<void>::Failure(
            "module.check_point_busy",
            "The code generation still has active leases and cannot be invalidated.");
    }
    auto capabilities = BuildCapabilityRemovalSnapshot(handle);
    if (!capabilities) {
        return Result<void>::Failure(capabilities.GetError());
    }

    const ModuleGenerationOwner owner{handle, module->CodeGeneration};
    module->State = ModuleState::Quarantined;
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::EpochBoundary,
            KernelDiagnosticProducer(
                MakeTypeId("tye.module.manager"), owner),
            "module.invalidated",
            "Module generation invalidated at a CheckPoint.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    _modules.Erase(handle);
    PublishCapabilitySnapshot(std::move(capabilities).Value());
    return Result<void>::Success();
}

std::uint64_t ModuleManager::CapabilityRevision() const noexcept {
    const auto snapshot = std::atomic_load_explicit(
        &_capabilitySnapshot, std::memory_order_acquire);
    return snapshot == nullptr ? 0 : snapshot->Revision;
}

Result<std::shared_ptr<const ModuleManager::CapabilityRegistrySnapshot>>
ModuleManager::BuildCapabilitySnapshot(
    ModuleHandle owner,
    std::uint64_t codeGeneration,
    const ModuleDescriptorSnapshot& descriptor) const {
    try {
        const auto current = std::atomic_load_explicit(
            &_capabilitySnapshot, std::memory_order_acquire);
        auto candidate = std::make_shared<CapabilityRegistrySnapshot>();
        if (current != nullptr) {
            if (!CanAddRevision(current->Revision, 1))
                return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Failure(
                    "module.capability_revision_exhausted", "The capability registry revision space is exhausted.");
            candidate->Revision = NextRevision(current->Revision);
            candidate->Slots = current->Slots;
        } else {
            candidate->Revision = 1;
        }
        std::erase_if(
            candidate->Slots,
            [&](const auto& entry) { return entry.second.Owner == owner; });
        for (const auto& capability : descriptor.Capabilities) {
            candidate->Slots.insert_or_assign(
                capability.Capability,
                CapabilitySlot{
                    owner,
                    codeGeneration,
                    capability.Version,
                    capability.InterfaceSize,
                    capability.ContractHash,
                    capability.Interface,
                    MakeCapabilityContractRevision(CapabilityRequirement{
                        capability.Capability,
                        capability.Version,
                        capability.InterfaceSize,
                        capability.ContractHash,
                    }),
                });
        }
        return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Success(
            std::move(candidate));
    } catch (...) {
        return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Failure(
            "module.capability_snapshot_allocation_failed",
            "ModuleManager could not prepare an immutable capability registry snapshot.");
    }
}

void ModuleManager::PublishCapabilitySnapshot(
    std::shared_ptr<const CapabilityRegistrySnapshot> snapshot) noexcept {
    std::atomic_store_explicit(
        &_capabilitySnapshot, std::move(snapshot), std::memory_order_release);
}

std::shared_ptr<const ModuleManager::CapabilityRegistrySnapshot>
ModuleManager::ExchangeCapabilitySnapshot(
    std::shared_ptr<const CapabilityRegistrySnapshot> snapshot) noexcept {
    return std::atomic_exchange_explicit(
        &_capabilitySnapshot, std::move(snapshot), std::memory_order_acq_rel);
}

Result<std::shared_ptr<const ModuleManager::CapabilityRegistrySnapshot>>
ModuleManager::BuildCapabilityRemovalSnapshot(ModuleHandle owner) const {
    try {
        const auto current = std::atomic_load_explicit(
            &_capabilitySnapshot, std::memory_order_acquire);
        if (current == nullptr) {
            return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Failure(
                "module.capability_snapshot_missing",
                "ModuleManager has no active capability registry snapshot.");
        }
        auto candidate = std::make_shared<CapabilityRegistrySnapshot>(*current);
        if (!CanAddRevision(candidate->Revision, 1))
            return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Failure(
                "module.capability_revision_exhausted", "The capability registry revision space is exhausted.");
        candidate->Revision = NextRevision(candidate->Revision);
        std::erase_if(
            candidate->Slots,
            [&](const auto& entry) { return entry.second.Owner == owner; });
        return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Success(
            std::move(candidate));
    } catch (...) {
        return Result<std::shared_ptr<const CapabilityRegistrySnapshot>>::Failure(
            "module.capability_snapshot_allocation_failed",
            "ModuleManager could not prepare capability removal.");
    }
}

}  // namespace tye

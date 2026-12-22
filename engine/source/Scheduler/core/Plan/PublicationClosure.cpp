#include <Scheduler/include/coreOnly/tye/scheduler/PublicationClosure.hpp>

#include <algorithm>
#include <exception>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace tye {
namespace {

bool LessUnit(PlanUnitId left, PlanUnitId right) noexcept {
    if (left.Domain != right.Domain) return left.Domain < right.Domain;
    if (left.Provider != right.Provider) return left.Provider < right.Provider;
    return left.Object < right.Object;
}

bool LessRelation(const RuntimePlanRelation& left,
                  const RuntimePlanRelation& right) noexcept {
    if (left.From != right.From) return LessUnit(left.From, right.From);
    if (left.To != right.To) return LessUnit(left.To, right.To);
    return left.Kind < right.Kind;
}

bool LessOwner(const PublicationOwner& left,
               const PublicationOwner& right) noexcept {
    if (left.Kind != right.Kind) return left.Kind < right.Kind;
    if (left.Value0 != right.Value0) return left.Value0 < right.Value0;
    if (left.Value1 != right.Value1) return left.Value1 < right.Value1;
    if (left.Value2 != right.Value2) return left.Value2 < right.Value2;
    return left.Value3 < right.Value3;
}

void AppendHash(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}

PublicationUnitState StateOf(
    PlanUnitId id,
    const RuntimePlanUnit* unit) noexcept {
    return PublicationUnitState{
        id,
        unit != nullptr,
        unit == nullptr ? PlanUnitRevision{} : unit->Revision(),
        unit == nullptr ? PlanUnitFingerprint{} : unit->Fingerprint(),
        unit == nullptr ? ExecutionPlanVersion{} : unit->Version(),
    };
}

bool SameUnit(const RuntimePlanUnit* left,
              const RuntimePlanUnit* right) noexcept {
    if (left == nullptr || right == nullptr) return left == right;
    return left->Revision() == right->Revision() &&
           left->Fingerprint() == right->Fingerprint() &&
           left->Version() == right->Version();
}

bool ContainsUnit(std::span<const PlanUnitId> units, PlanUnitId unit) noexcept {
    return std::binary_search(units.begin(), units.end(), unit, LessUnit);
}

std::uint64_t EncodeModuleHandle(ModuleHandle handle) noexcept {
    return handle.IsValid()
               ? (static_cast<std::uint64_t>(handle.Generation) << 32u) |
                     handle.Index
               : 0;
}

bool PartitionTouches(
    const PublicationPartitionState& partition,
    std::span<const PlanUnitId> units) noexcept {
    return std::any_of(
        partition.Units.begin(), partition.Units.end(),
        [&](PlanUnitId unit) { return ContainsUnit(units, unit); });
}

bool PartitionContained(
    const PublicationPartitionState& partition,
    std::span<const PlanUnitId> units) noexcept {
    return std::all_of(
        partition.Units.begin(), partition.Units.end(),
        [&](PlanUnitId unit) { return ContainsUnit(units, unit); });
}

struct DisjointSet final {
    explicit DisjointSet(std::size_t size) : Parent(size), Rank(size, 0) {
        std::iota(Parent.begin(), Parent.end(), std::size_t{0});
    }

    std::size_t Find(std::size_t value) noexcept {
        while (Parent[value] != value) {
            Parent[value] = Parent[Parent[value]];
            value = Parent[value];
        }
        return value;
    }

    void Join(std::size_t left, std::size_t right) noexcept {
        left = Find(left);
        right = Find(right);
        if (left == right) return;
        if (Rank[left] < Rank[right]) std::swap(left, right);
        Parent[right] = left;
        if (Rank[left] == Rank[right]) ++Rank[left];
    }

    std::vector<std::size_t> Parent;
    std::vector<std::uint8_t> Rank;
};

std::vector<PublicationOwner> OwnersOf(const RuntimePlanUnit* unit) {
    std::vector<PublicationOwner> owners;
    if (unit == nullptr) return owners;
    if (unit->PrimaryScope()) {
        const auto scope = *unit->PrimaryScope();
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::World,
            scope.Domain,
            scope.Provider,
            scope.Object,
            0});
    }
    for (const auto& node : unit->Commands().Nodes) {
        if (!node.Command.Owner.IsValid()) continue;
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::Module,
            EncodeModuleHandle(node.Command.Owner.Module),
            node.Command.Owner.CodeGeneration,
            0,
            0});
    }
    for (const auto& access : unit->Commands().Accesses) {
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::Resource,
            access.Key.Domain,
            access.Key.Provider,
            access.Key.Object,
            access.Key.Type});
    }
    for (const auto& pin : unit->Publication().ModulePins) {
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::Module,
            EncodeModuleHandle(pin.Owner.Module),
            pin.Owner.CodeGeneration,
            static_cast<std::uint64_t>(pin.Policy),
            pin.SharedStatic ? 1ull : 0ull});
    }
    for (const auto& layout : unit->Publication().ResourceLayouts) {
        std::uint64_t identity = 1469598103934665603ull;
        AppendHash(identity, layout.Owner.Domain);
        AppendHash(identity, layout.Owner.Provider);
        AppendHash(identity, layout.Owner.Object);
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::ResourceLayout,
            identity,
            layout.Owner.Type,
            layout.LayoutRevision,
            0});
    }
    for (const auto& capability : unit->Publication().Capabilities) {
        owners.push_back(PublicationOwner{
            PublicationOwnerKind::Capability,
            capability.Capability,
            EncodeModuleHandle(capability.Provider.Module),
            capability.Provider.CodeGeneration,
            capability.Revision});
    }
    std::sort(owners.begin(), owners.end(), LessOwner);
    owners.erase(std::unique(owners.begin(), owners.end()), owners.end());
    return owners;
}

std::vector<RuntimePlanRelation> RelationsTouching(
    std::span<const RuntimePlanRelation> relations,
    std::span<const PlanUnitId> units) {
    std::vector<RuntimePlanRelation> result;
    for (const auto& relation : relations) {
        if (ContainsUnit(units, relation.From) ||
            ContainsUnit(units, relation.To)) {
            result.push_back(relation);
        }
    }
    std::sort(result.begin(), result.end(), LessRelation);
    return result;
}

}  // namespace

bool PublicationClosure::IsValid() const noexcept {
    return Id != 0 && !Units.empty() &&
           BaselineUnits.size() == Units.size();
}

bool PublicationClosure::Contains(PlanUnitId unit) const noexcept {
    return ContainsUnit(Units, unit);
}

bool PublicationClosure::Overlaps(
    const PublicationClosure& other) const noexcept {
    if (GlobalFallback || other.GlobalFallback) return true;
    std::size_t left = 0;
    std::size_t right = 0;
    while (left < Units.size() && right < other.Units.size()) {
        if (Units[left] == other.Units[right]) return true;
        if (LessUnit(Units[left], other.Units[right])) {
            ++left;
        } else {
            ++right;
        }
    }
    return false;
}

bool PublicationClosure::MatchesBaseline(
    PublicationPlanView active) const noexcept {
    std::unordered_map<PlanUnitId, const RuntimePlanUnit*, PlanUnitIdHash>
        activeUnits;
    try {
        activeUnits.reserve(active.Units.size());
        for (const auto& unit : active.Units) {
            if (unit == nullptr || !activeUnits.emplace(unit->Id(), unit.get()).second) {
                return false;
            }
        }
    } catch (...) {
        return false;
    }
    for (const auto& baseline : BaselineUnits) {
        const auto found = activeUnits.find(baseline.Id);
        const auto* unit = found == activeUnits.end() ? nullptr : found->second;
        if (StateOf(baseline.Id, unit) != baseline) return false;
    }
    for (const auto& partition : active.Partitions) {
        if (PartitionTouches(partition, Units) &&
            !PartitionContained(partition, Units)) {
            return false;
        }
    }
    std::vector<PublicationPartitionState> touching;
    try {
        for (const auto& partition : active.Partitions) {
            if (PartitionTouches(partition, Units)) touching.push_back(partition);
        }
        const auto partitionLess = [](const auto& left, const auto& right) {
            return left.Id.Value < right.Id.Value;
        };
        std::sort(touching.begin(), touching.end(), partitionLess);
        if (touching != ActivePartitions) return false;
        return RelationsTouching(active.Relations, Units) == BaselineRelations;
    } catch (...) {
        return false;
    }
}

std::vector<PublicationPartitionState>
PublicationClosureBuilder::DescribePartitions(
    std::span<const ExecutionPartitionPlan> partitions) {
    std::vector<PublicationPartitionState> result;
    result.reserve(partitions.size());
    for (const auto& partition : partitions) {
        PublicationPartitionState state;
        state.Id = partition.Id;
        state.Fingerprint = partition.Fingerprint;
        state.Units.reserve(partition.Units.size());
        for (const auto& unit : partition.Units) {
            if (unit != nullptr) state.Units.push_back(unit->Id());
        }
        std::sort(state.Units.begin(), state.Units.end(), LessUnit);
        result.push_back(std::move(state));
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.Id.Value < right.Id.Value;
    });
    return result;
}

Result<PublicationClosure> PublicationClosureBuilder::Build(
    PublicationPlanView active,
    const RuntimePlanSnapshot& candidate,
    std::span<const ExecutionPartitionPlan> candidatePartitions,
    std::span<const PublicationCoupling> coupling) {
    try {
        std::unordered_map<PlanUnitId, const RuntimePlanUnit*, PlanUnitIdHash>
            activeUnits;
        std::unordered_map<PlanUnitId, const RuntimePlanUnit*, PlanUnitIdHash>
            candidateUnits;
        activeUnits.reserve(active.Units.size());
        candidateUnits.reserve(candidate.Units().size());
        bool proofComplete = true;
        for (const auto& unit : active.Units) {
            if (unit == nullptr) {
                proofComplete = false;
                continue;
            }
            if (!activeUnits.emplace(unit->Id(), unit.get()).second) {
                proofComplete = false;
            }
        }
        for (const auto& unit : candidate.Units()) {
            if (unit == nullptr) {
                proofComplete = false;
                continue;
            }
            if (!candidateUnits.emplace(unit->Id(), unit.get()).second) {
                proofComplete = false;
            }
        }

        std::vector<PlanUnitId> allUnits;
        allUnits.reserve(activeUnits.size() + candidateUnits.size());
        for (const auto& [id, unit] : activeUnits) {
            static_cast<void>(unit);
            allUnits.push_back(id);
        }
        for (const auto& [id, unit] : candidateUnits) {
            static_cast<void>(unit);
            if (!activeUnits.contains(id)) allUnits.push_back(id);
        }
        std::sort(allUnits.begin(), allUnits.end(), LessUnit);
        if (allUnits.empty()) {
            return Result<PublicationClosure>::Failure(
                "scheduler.publication_closure_empty",
                "A publication closure requires at least one active or candidate plan unit.");
        }

        std::unordered_map<PlanUnitId, std::size_t, PlanUnitIdHash> indices;
        indices.reserve(allUnits.size());
        for (std::size_t index = 0; index < allUnits.size(); ++index) {
            indices.emplace(allUnits[index], index);
        }
        DisjointSet sets(allUnits.size());
        const auto candidateDescriptions = DescribePartitions(candidatePartitions);
        for (const auto& partition : candidatePartitions) {
            for (const auto& unit : partition.Units) {
                if (unit == nullptr) {
                    proofComplete = false;
                }
            }
        }
        const auto joinPartitions = [&](const auto& partitions) {
            for (const auto& partition : partitions) {
                if (partition.Units.empty()) {
                    proofComplete = false;
                    continue;
                }
                const auto first = indices.find(partition.Units.front());
                if (first == indices.end()) {
                    proofComplete = false;
                    continue;
                }
                for (const auto unit : partition.Units) {
                    const auto found = indices.find(unit);
                    if (found == indices.end()) {
                        proofComplete = false;
                        continue;
                    }
                    sets.Join(first->second, found->second);
                }
            }
        };
        joinPartitions(active.Partitions);
        joinPartitions(candidateDescriptions);
        for (const auto& edge : coupling) {
            const auto left = indices.find(edge.Left);
            const auto right = indices.find(edge.Right);
            if (left == indices.end() || right == indices.end()) {
                proofComplete = false;
                continue;
            }
            sets.Join(left->second, right->second);
        }

        struct ModuleComponent final {
            bool SingleGenerationOnly = false;
            bool SharedStatic = false;
            std::vector<std::size_t> Units;
        };
        struct ResourceComponent final {
            TypeId Domain = 0;
            std::uint64_t Provider = 0;
            std::uint64_t Object = 0;
            std::vector<std::size_t> Units;
        };
        struct CapabilityComponent final {
            TypeId Capability = 0;
            ModuleGenerationOwner Provider;
            std::uint64_t Revision = 0;
            std::vector<std::size_t> Units;
        };
        struct HostPortComponent final {
            std::uint64_t Connection = 0;
            std::vector<std::size_t> Units;
        };
        struct LauncherBindingComponent final {
            std::uint64_t Binding = 0;
            std::vector<std::size_t> Units;
        };
        std::unordered_map<std::uint64_t, ModuleComponent> moduleComponents;
        std::vector<ResourceComponent> resourceComponents;
        std::vector<CapabilityComponent> capabilityComponents;
        std::vector<HostPortComponent> hostPortComponents;
        std::vector<LauncherBindingComponent> launcherBindingComponents;
        std::unordered_map<std::uint64_t, std::vector<std::uint64_t>>
            candidateModuleGenerations;

        const auto appendUnit = [](auto& units, std::size_t index) {
            if (std::find(units.begin(), units.end(), index) == units.end()) {
                units.push_back(index);
            }
        };
        const auto collectMetadata = [&](
                                         const RuntimePlanUnit& unit,
                                         std::size_t index,
                                         bool candidateSide,
                                         bool collectCapabilities)
            -> Result<void> {
            const auto& publication = unit.Publication();
            if (!publication.ProofComplete) proofComplete = false;
            if (publication.Scope == RuntimePlanUnitScopeKind::Static &&
                publication.ModulePins.empty()) {
                proofComplete = false;
            }
            for (const auto& node : unit.Commands().Nodes) {
                if (!node.Command.Owner.IsValid()) continue;
                const auto found = std::find_if(
                    publication.ModulePins.begin(),
                    publication.ModulePins.end(),
                    [&](const auto& pin) {
                        return pin.Owner == node.Command.Owner;
                    });
                if (found == publication.ModulePins.end()) {
                    proofComplete = false;
                }
            }
            for (const auto& access : unit.Commands().Accesses) {
                if (access.Key.Domain != ResourceCommandAccessDomain) {
                    continue;
                }
                const auto found = std::find_if(
                    publication.ResourceLayouts.begin(),
                    publication.ResourceLayouts.end(),
                    [&](const auto& layout) {
                        return layout.Owner == access.Key;
                    });
                if (found == publication.ResourceLayouts.end()) {
                    proofComplete = false;
                }
            }
            for (const auto& pin : publication.ModulePins) {
                const auto module = EncodeModuleHandle(pin.Owner.Module);
                auto& component = moduleComponents[module];
                component.SingleGenerationOnly =
                    component.SingleGenerationOnly ||
                    pin.Policy == ModuleGenerationPolicy::SingleGenerationOnly;
                component.SharedStatic =
                    component.SharedStatic || pin.SharedStatic;
                appendUnit(component.Units, index);
                if (candidateSide) {
                    auto& generations = candidateModuleGenerations[module];
                    if (std::find(
                            generations.begin(), generations.end(),
                            pin.Owner.CodeGeneration) == generations.end()) {
                        generations.push_back(pin.Owner.CodeGeneration);
                    }
                }
            }
            for (const auto& layout : publication.ResourceLayouts) {
                auto found = std::find_if(
                    resourceComponents.begin(), resourceComponents.end(),
                    [&](const auto& component) {
                        return component.Domain == layout.Owner.Domain &&
                               component.Provider == layout.Owner.Provider &&
                               component.Object == layout.Owner.Object;
                    });
                if (found == resourceComponents.end()) {
                    resourceComponents.push_back(ResourceComponent{
                        layout.Owner.Domain,
                        layout.Owner.Provider,
                        layout.Owner.Object,
                        {index}});
                } else {
                    appendUnit(found->Units, index);
                }
            }
            if (collectCapabilities) {
                for (const auto& capability : publication.Capabilities) {
                    auto found = std::find_if(
                        capabilityComponents.begin(),
                        capabilityComponents.end(),
                        [&](const auto& component) {
                            return component.Capability ==
                                       capability.Capability &&
                                   component.Provider == capability.Provider &&
                                   component.Revision == capability.Revision;
                        });
                    if (found == capabilityComponents.end()) {
                        capabilityComponents.push_back(CapabilityComponent{
                            capability.Capability,
                            capability.Provider,
                            capability.Revision,
                            {index}});
                    } else {
                        appendUnit(found->Units, index);
                    }
                }
            }
            for (const auto& port : publication.HostPorts) {
                if (port.ConnectionIdentity == 0 ||
                    !port.ProviderUnit.IsValid() ||
                    !port.ConsumerUnit.IsValid()) {
                    proofComplete = false;
                    continue;
                }
                auto found = std::find_if(
                    hostPortComponents.begin(), hostPortComponents.end(),
                    [&](const auto& component) {
                        return component.Connection ==
                               port.ConnectionIdentity;
                    });
                HostPortComponent* component = nullptr;
                if (found == hostPortComponents.end()) {
                    hostPortComponents.push_back(HostPortComponent{
                        port.ConnectionIdentity, {index}});
                    component = &hostPortComponents.back();
                } else {
                    appendUnit(found->Units, index);
                    component = &*found;
                }
                const auto provider = indices.find(port.ProviderUnit);
                const auto consumer = indices.find(port.ConsumerUnit);
                if (provider == indices.end() || consumer == indices.end()) {
                    proofComplete = false;
                    continue;
                }
                appendUnit(component->Units, provider->second);
                appendUnit(component->Units, consumer->second);
            }
            for (const auto& binding : publication.LauncherBindings) {
                if (binding.BindingIdentity == 0 ||
                    !binding.LauncherUnit.IsValid() ||
                    !binding.WorldUnit.IsValid()) {
                    proofComplete = false;
                    continue;
                }
                auto found = std::find_if(
                    launcherBindingComponents.begin(),
                    launcherBindingComponents.end(),
                    [&](const auto& component) {
                        return component.Binding == binding.BindingIdentity;
                    });
                LauncherBindingComponent* component = nullptr;
                if (found == launcherBindingComponents.end()) {
                    launcherBindingComponents.push_back(
                        LauncherBindingComponent{
                            binding.BindingIdentity, {index}});
                    component = &launcherBindingComponents.back();
                } else {
                    appendUnit(found->Units, index);
                    component = &*found;
                }
                const auto launcher = indices.find(binding.LauncherUnit);
                const auto world = indices.find(binding.WorldUnit);
                if (launcher == indices.end() || world == indices.end()) {
                    proofComplete = false;
                    continue;
                }
                appendUnit(component->Units, launcher->second);
                appendUnit(component->Units, world->second);
            }
            return Result<void>::Success();
        };
        for (const auto id : allUnits) {
            const auto index = indices.at(id);
            if (const auto found = activeUnits.find(id);
                found != activeUnits.end()) {
                auto collected = collectMetadata(
                    *found->second,
                    index,
                    false,
                    !candidateUnits.contains(id));
                if (!collected) {
                    return Result<PublicationClosure>::Failure(collected.GetError());
                }
            }
            if (const auto found = candidateUnits.find(id);
                found != candidateUnits.end()) {
                auto collected =
                    collectMetadata(*found->second, index, true, true);
                if (!collected) {
                    return Result<PublicationClosure>::Failure(collected.GetError());
                }
            }
        }
        const auto joinComponent = [&](const auto& units) {
            if (units.empty()) return;
            for (std::size_t offset = 1; offset < units.size(); ++offset) {
                sets.Join(units.front(), units[offset]);
            }
        };
        for (const auto& [module, component] : moduleComponents) {
            const auto candidateGenerations =
                candidateModuleGenerations.find(module);
            if (component.SingleGenerationOnly &&
                candidateGenerations != candidateModuleGenerations.end() &&
                candidateGenerations->second.size() > 1) {
                return Result<PublicationClosure>::Failure(
                    "scheduler.publication_generation_policy_conflict",
                    "A candidate plan pins multiple active generations of a single-generation-only module.");
            }
            if (component.SingleGenerationOnly || component.SharedStatic) {
                joinComponent(component.Units);
            }
        }
        for (const auto& component : resourceComponents) {
            joinComponent(component.Units);
        }
        for (const auto& component : capabilityComponents) {
            joinComponent(component.Units);
        }
        for (const auto& component : hostPortComponents) {
            joinComponent(component.Units);
        }
        for (const auto& component : launcherBindingComponents) {
            joinComponent(component.Units);
        }

        std::unordered_set<std::size_t> changedComponents;
        for (const auto id : allUnits) {
            const auto activeUnit = activeUnits.find(id);
            const auto candidateUnit = candidateUnits.find(id);
            const auto* left = activeUnit == activeUnits.end()
                                   ? nullptr : activeUnit->second;
            const auto* right = candidateUnit == candidateUnits.end()
                                    ? nullptr : candidateUnit->second;
            if (!SameUnit(left, right)) {
                changedComponents.insert(sets.Find(indices.at(id)));
            }
        }
        PublicationClosure closure;
        closure.GlobalFallback = active.Generation == 0 || !proofComplete ||
                                 changedComponents.empty();
        if (closure.GlobalFallback) {
            closure.Units = allUnits;
        } else {
            for (const auto id : allUnits) {
                if (changedComponents.contains(sets.Find(indices.at(id)))) {
                    closure.Units.push_back(id);
                }
            }
        }

        for (const auto& partition : active.Partitions) {
            if (PartitionTouches(partition, closure.Units)) {
                closure.ActivePartitions.push_back(partition);
            }
        }
        for (const auto& partition : candidateDescriptions) {
            if (PartitionTouches(partition, closure.Units)) {
                closure.CandidatePartitions.push_back(partition);
            }
        }
        const auto partitionLess = [](const auto& left, const auto& right) {
            return left.Id.Value < right.Id.Value;
        };
        std::sort(
            closure.ActivePartitions.begin(),
            closure.ActivePartitions.end(), partitionLess);
        std::sort(
            closure.CandidatePartitions.begin(),
            closure.CandidatePartitions.end(), partitionLess);

        closure.BaselineUnits.reserve(closure.Units.size());
        for (const auto id : closure.Units) {
            const auto found = activeUnits.find(id);
            closure.BaselineUnits.push_back(StateOf(
                id, found == activeUnits.end() ? nullptr : found->second));
            const auto candidateFound = candidateUnits.find(id);
            const auto* unit = candidateFound == candidateUnits.end()
                                   ? nullptr : candidateFound->second;
            auto candidateOwners = OwnersOf(unit);
            closure.Owners.insert(
                closure.Owners.end(),
                candidateOwners.begin(),
                candidateOwners.end());
            auto activeOwners = OwnersOf(
                found == activeUnits.end() ? nullptr : found->second);
            closure.Owners.insert(
                closure.Owners.end(),
                activeOwners.begin(),
                activeOwners.end());
        }
        std::sort(closure.Owners.begin(), closure.Owners.end(), LessOwner);
        closure.Owners.erase(
            std::unique(closure.Owners.begin(), closure.Owners.end()),
            closure.Owners.end());
        closure.BaselineRelations = RelationsTouching(
            active.Relations, closure.Units);

        std::uint64_t id = 1469598103934665603ull;
        AppendHash(id, closure.GlobalFallback ? 1 : 0);
        for (const auto unit : closure.Units) {
            AppendHash(id, unit.Domain);
            AppendHash(id, unit.Provider);
            AppendHash(id, unit.Object);
        }
        for (const auto& partition : closure.ActivePartitions) {
            AppendHash(id, partition.Id.Value);
            AppendHash(id, partition.Fingerprint.Value);
        }
        for (const auto& partition : closure.CandidatePartitions) {
            AppendHash(id, partition.Id.Value);
            AppendHash(id, partition.Fingerprint.Value);
        }
        for (const auto& baseline : closure.BaselineUnits) {
            AppendHash(id, baseline.Id.Domain);
            AppendHash(id, baseline.Id.Provider);
            AppendHash(id, baseline.Id.Object);
            AppendHash(id, baseline.Present ? 1 : 0);
            AppendHash(id, baseline.Revision.Value);
            AppendHash(id, baseline.Fingerprint.Value);
            AppendHash(id, baseline.Version.TopologyRevision);
            AppendHash(id, baseline.Version.BindingRevision);
            AppendHash(id, baseline.Version.CodeRevision);
        }
        for (const auto& relation : closure.BaselineRelations) {
            AppendHash(id, relation.From.Domain);
            AppendHash(id, relation.From.Provider);
            AppendHash(id, relation.From.Object);
            AppendHash(id, relation.To.Domain);
            AppendHash(id, relation.To.Provider);
            AppendHash(id, relation.To.Object);
            AppendHash(id, static_cast<std::uint64_t>(relation.Kind));
        }
        for (const auto& owner : closure.Owners) {
            AppendHash(id, static_cast<std::uint64_t>(owner.Kind));
            AppendHash(id, owner.Value0);
            AppendHash(id, owner.Value1);
            AppendHash(id, owner.Value2);
            AppendHash(id, owner.Value3);
        }
        closure.Id = id == 0 ? 1 : id;
        return Result<PublicationClosure>::Success(std::move(closure));
    } catch (const std::exception& exception) {
        return Result<PublicationClosure>::Failure(
            "scheduler.publication_closure_allocation_failed",
            exception.what());
    } catch (...) {
        return Result<PublicationClosure>::Failure(
            "scheduler.publication_closure_build_failed",
            "Scheduler could not construct a publication closure.");
    }
}

}  // namespace tye

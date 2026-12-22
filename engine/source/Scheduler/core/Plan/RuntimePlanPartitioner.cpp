#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <utility>

namespace tye {
namespace {

void AppendHash(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}

bool Less(PlanUnitId left, PlanUnitId right) noexcept {
    if (left.Domain != right.Domain) {
        return left.Domain < right.Domain;
    }
    if (left.Provider != right.Provider) {
        return left.Provider < right.Provider;
    }
    return left.Object < right.Object;
}

struct DisjointSet final {
    explicit DisjointSet(std::size_t size) : Parent(size), Rank(size, 0) {
        std::iota(Parent.begin(), Parent.end(), std::size_t{0});
    }

    std::size_t Find(std::size_t value) {
        if (Parent[value] != value) {
            Parent[value] = Find(Parent[value]);
        }
        return Parent[value];
    }

    void Join(std::size_t left, std::size_t right) {
        left = Find(left);
        right = Find(right);
        if (left == right) {
            return;
        }
        if (Rank[left] < Rank[right]) {
            std::swap(left, right);
        }
        Parent[right] = left;
        if (Rank[left] == Rank[right]) {
            ++Rank[left];
        }
    }

    std::vector<std::size_t> Parent;
    std::vector<std::uint8_t> Rank;
};

struct ScopedCheckPointHash final {
    std::size_t operator()(ScopedCheckPoint value) const noexcept {
        return static_cast<std::size_t>(value.Host) ^
               (static_cast<std::size_t>(value.Point) << 1u);
    }
};

struct CommandAccessKeyHash final {
    std::size_t operator()(CommandAccessKey value) const noexcept {
        return static_cast<std::size_t>(value.Domain) ^
               (static_cast<std::size_t>(value.Provider) << 1u) ^
               (static_cast<std::size_t>(value.Object) << 7u) ^
               (static_cast<std::size_t>(value.Type) << 13u);
    }
};

}  // namespace

bool ExecutionPartitionPlan::Contains(PlanUnitId unit) const noexcept {
    return std::any_of(
        Units.begin(),
        Units.end(),
        [&](const auto& candidate) { return candidate->Id() == unit; });
}

Result<std::vector<ExecutionPartitionPlan>> RuntimePlanPartitioner::Build(
    const RuntimePlanSnapshot& snapshot,
    RuntimePlanPartitionerConfig config) {
    if (snapshot.Generation() == 0 || !snapshot.Version().IsValid() ||
        snapshot.Units().empty() || config.ExecutorContractVersion == 0) {
        return Result<std::vector<ExecutionPartitionPlan>>::Failure(
            "scheduler.invalid_partition_input",
            "Partition planning requires a valid immutable snapshot and Executor contract.");
    }
    if (config.AccessPolicy != AmbiguousAccessPolicy::Reject &&
        config.AccessPolicy != AmbiguousAccessPolicy::StableSerialize) {
        return Result<std::vector<ExecutionPartitionPlan>>::Failure(
            "scheduler.access_policy_invalid",
            "SchedulerConfig contains an unknown ambiguous-access policy.");
    }

    const auto& units = snapshot.Units();
    if (!IsValidExecutionMode(config.Mode)) {
        return Result<std::vector<ExecutionPartitionPlan>>::Failure(
            "scheduler.execution_mode_invalid", "Unknown execution mode.");
    }
    std::unordered_map<PlanUnitId, std::size_t, PlanUnitIdHash> unitById;
    unitById.reserve(units.size());
    for (std::size_t index = 0; index < units.size(); ++index) {
        if (units[index] == nullptr ||
            !unitById.emplace(units[index]->Id(), index).second) {
            return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                "scheduler.duplicate_partition_unit",
                "Partition planning requires unique non-null RuntimePlanUnits.");
        }
    }

    DisjointSet sets(units.size());
    for (const auto& relation : snapshot.Relations()) {
        const auto from = unitById.find(relation.From);
        const auto to = unitById.find(relation.To);
        if (from == unitById.end() || to == unitById.end()) {
            return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                "scheduler.partition_relation_unit_missing",
                "A partition relation references a unit outside its snapshot.");
        }
        sets.Join(from->second, to->second);
    }

    std::unordered_map<ExecutionNodeId, std::size_t, ExecutionNodeIdHash>
        nodeOwners;
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& node : units[unit]->Commands().Nodes) {
            if (!node.Id.IsValid()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_node_identity_invalid",
                    "A RuntimePlanUnit contains an invalid execution node identity.");
            }
            if (!nodeOwners.emplace(node.Id, unit).second) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_node_identity_conflict",
                    "Two RuntimePlanUnits contain the same execution node identity.");
            }
        }
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& edge : units[unit]->Commands().Edges) {
            const auto dependency = nodeOwners.find(edge.Dependency);
            const auto command = nodeOwners.find(edge.Command);
            if (dependency == nodeOwners.end() || command == nodeOwners.end()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_edge_node_missing",
                    "A RuntimePlanUnit edge references a node outside its snapshot.");
            }
            sets.Join(dependency->second, command->second);
        }
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& trigger : units[unit]->Publication().AsyncTriggers) {
            if (trigger.PlanGeneration != snapshot.Generation()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_async_trigger_generation_stale",
                    "An async Trigger binding belongs to another published plan generation.");
            }
            const auto producer = nodeOwners.find(trigger.Producer);
            if (producer == nodeOwners.end()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_async_trigger_producer_missing",
                    "An async Trigger producer is outside its plan snapshot.");
            }
            for (const auto& target : trigger.Targets) {
                const auto found = nodeOwners.find(target.Target);
                if (found == nodeOwners.end()) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_async_trigger_target_missing",
                        "An async Trigger target is outside its plan snapshot.");
                }
            }
        }
    }

    constexpr auto noIndex = std::numeric_limits<std::size_t>::max();
    struct PendingRead final {
        std::size_t Unit = 0;
        std::size_t Next = std::numeric_limits<std::size_t>::max();
    };
    struct AccessComponent final {
        std::size_t Writer = std::numeric_limits<std::size_t>::max();
        std::size_t First = std::numeric_limits<std::size_t>::max();
        std::size_t Last = std::numeric_limits<std::size_t>::max();
    };
    std::vector<PendingRead> pendingReads;
    std::unordered_map<CommandAccessKey, AccessComponent, CommandAccessKeyHash> accessesByKey;
    std::size_t accessCount = 0;
    for (const auto& unit : units) {
        const auto count = unit->Commands().Accesses.size();
        if (count > pendingReads.max_size() - accessCount ||
            count > accessesByKey.max_size() - accessCount) {
            return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                "scheduler.graph_budget_estimate_overflow", "Partition access scratch exceeded its size range.");
        }
        accessCount += count;
    }
    // Plan-build Graph owner estimates both the key table and these bounded
    // pending-reader links before Build. Direct callers retain no-ledger behavior.
    if (accessCount != 0) {
        pendingReads.reserve(accessCount);
        accessesByKey.reserve(accessCount);
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& access : units[unit]->Commands().Accesses) {
            if (!access.Key.IsValid() || !access.Boundary.IsValid()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_access_invalid",
                    "A RuntimePlanUnit contains an invalid access boundary.");
            }
            auto& existing = accessesByKey[access.Key];
            if (existing.Writer != noIndex) {
                sets.Join(existing.Writer, unit);
            } else if (access.Mode == CommandAccessMode::Write) {
                existing.Writer = unit;
                for (auto reader = existing.First; reader != noIndex; reader = pendingReads[reader].Next)
                    sets.Join(pendingReads[reader].Unit, unit);
            } else {
                const auto next = pendingReads.size();
                pendingReads.push_back({unit, noIndex});
                if (existing.First == noIndex) existing.First = next;
                else pendingReads[existing.Last].Next = next;
                existing.Last = next;
            }
        }
    }

    std::unordered_map<ScopedCheckPoint, std::size_t, ScopedCheckPointHash>
        checkPointIndices;
    const auto registerCheckPoint = [&](ScopedCheckPoint point) {
        const auto [iterator, inserted] = checkPointIndices.emplace(
            point, checkPointIndices.size());
        return iterator->second;
    };
    for (const auto& unit : units) {
        const auto& commands = unit->Commands();
        for (const auto& definition : commands.CheckPoints) {
            if (!definition.Point.IsValid()) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_check_point_invalid",
                    "A RuntimePlanUnit contains an invalid CheckPoint definition.");
            }
            registerCheckPoint(definition.Point);
            for (const auto point : definition.Before) {
                if (!point.IsValid()) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_check_point_invalid",
                        "A RuntimePlanUnit contains an invalid CheckPoint relation.");
                }
                registerCheckPoint(point);
            }
            for (const auto point : definition.After) {
                if (!point.IsValid()) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_check_point_invalid",
                        "A RuntimePlanUnit contains an invalid CheckPoint relation.");
                }
                registerCheckPoint(point);
            }
        }
        for (const auto& placement : commands.Placements) {
            for (const auto point : placement.Before) {
                if (!point.IsValid()) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_check_point_invalid",
                        "A RuntimePlanUnit contains an invalid CheckPoint placement.");
                }
                registerCheckPoint(point);
            }
            for (const auto point : placement.After) {
                if (!point.IsValid()) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_check_point_invalid",
                        "A RuntimePlanUnit contains an invalid CheckPoint placement.");
                }
                registerCheckPoint(point);
            }
        }
    }
    DisjointSet checkPointSets(checkPointIndices.size());
    for (const auto& unit : units) {
        for (const auto& definition : unit->Commands().CheckPoints) {
            const auto definitionIndex = checkPointIndices.at(definition.Point);
            for (const auto point : definition.Before) {
                checkPointSets.Join(
                    definitionIndex, checkPointIndices.at(point));
            }
            for (const auto point : definition.After) {
                checkPointSets.Join(
                    definitionIndex, checkPointIndices.at(point));
            }
        }
    }
    std::unordered_map<std::size_t, std::size_t> firstCheckPointUsers;
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& placement : units[unit]->Commands().Placements) {
            const auto joinUser = [&](ScopedCheckPoint point) {
                const auto component = checkPointSets.Find(
                    checkPointIndices.at(point));
                const auto [iterator, inserted] =
                    firstCheckPointUsers.emplace(component, unit);
                if (!inserted) {
                    sets.Join(iterator->second, unit);
                }
            };
            for (const auto point : placement.Before) {
                joinUser(point);
            }
            for (const auto point : placement.After) {
                joinUser(point);
            }
        }
    }

    std::unordered_map<std::size_t, std::vector<std::size_t>> grouped;
    for (std::size_t index = 0; index < units.size(); ++index) {
        grouped[sets.Find(index)].push_back(index);
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        for (const auto& trigger : units[unit]->Publication().AsyncTriggers) {
            const auto producer = nodeOwners.at(trigger.Producer);
            if (sets.Find(unit) != sets.Find(producer)) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                    "scheduler.partition_async_trigger_closure_mismatch",
                    "A Trigger producer is outside its declaring publication closure.");
            }
            for (const auto& target : trigger.Targets) {
                const auto targetUnit = nodeOwners.at(target.Target);
                if (sets.Find(unit) != sets.Find(targetUnit)) {
                    return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                        "scheduler.partition_async_trigger_closure_mismatch",
                        "A Trigger target is outside its declaring publication closure.");
                }
            }
        }
    }

    // Join operations are complete. Count then reserve each final-root bucket;
    // no relation means no bucket storage or extra unit traversal.
    std::vector<std::vector<const RuntimePlanRelation*>> relationsByRoot;
    if (!snapshot.Relations().empty()) {
        std::vector<std::size_t> counts;
        std::vector<const RuntimePlanRelation*> capacityProbe;
        if (units.size() > relationsByRoot.max_size() || units.size() > counts.max_size() ||
            snapshot.Relations().size() > capacityProbe.max_size()) {
            return Result<std::vector<ExecutionPartitionPlan>>::Failure(
                "scheduler.graph_budget_estimate_overflow", "Partition relation scratch exceeded its size range.");
        }
        counts.resize(units.size(), 0);
        for (const auto& relation : snapshot.Relations())
            ++counts[sets.Find(unitById.at(relation.From))];
        relationsByRoot.resize(units.size());
        for (std::size_t root = 0; root < counts.size(); ++root)
            relationsByRoot[root].reserve(counts[root]);
        for (const auto& relation : snapshot.Relations())
            relationsByRoot[sets.Find(unitById.at(relation.From))].push_back(&relation);
    }

    std::vector<ExecutionPartitionPlan> result;
    result.reserve(grouped.size());
    for (auto& [root, indices] : grouped) {
        static_cast<void>(root);
        std::sort(
            indices.begin(),
            indices.end(),
            [&](std::size_t left, std::size_t right) {
                return Less(units[left]->Id(), units[right]->Id());
            });

        std::uint64_t partitionId = 1469598103934665603ull;
        for (const auto index : indices) {
            const auto id = units[index]->Id();
            AppendHash(partitionId, id.Domain);
            AppendHash(partitionId, id.Provider);
            AppendHash(partitionId, id.Object);
        }
        if (partitionId == 0) {
            partitionId = 1;
        }

        auto accessPolicy = AmbiguousAccessPolicy::StableSerialize;
        const auto mergeAccessPolicy = [&](AmbiguousAccessPolicy policy) {
            if (policy == AmbiguousAccessPolicy::Reject) {
                accessPolicy = AmbiguousAccessPolicy::Reject;
            }
        };
        bool detailedConflictDiagnostics = false;
        for (const auto index : indices) {
            switch (units[index]->Validation()) {
                case RuntimePlanValidationMode::Inherit:
                    mergeAccessPolicy(config.AccessPolicy);
                    break;
                case RuntimePlanValidationMode::Release:
                    mergeAccessPolicy(
                        AmbiguousAccessPolicy::StableSerialize);
                    break;
                case RuntimePlanValidationMode::Debug:
                    mergeAccessPolicy(AmbiguousAccessPolicy::Reject);
                    break;
                case RuntimePlanValidationMode::Safe:
                    mergeAccessPolicy(AmbiguousAccessPolicy::Reject);
                    detailedConflictDiagnostics = true;
                    break;
            }
        }

        std::uint64_t fingerprint = 1469598103934665603ull;
        AppendHash(fingerprint, partitionId);
        AppendHash(
            fingerprint,
            static_cast<std::uint64_t>(accessPolicy));
        AppendHash(fingerprint, detailedConflictDiagnostics ? 1 : 0);
        AppendHash(fingerprint, config.ExecutorContractVersion);
        AppendHash(fingerprint, static_cast<std::uint64_t>(config.Mode));
        AppendHash(fingerprint, StrictOrderVersion);
        const auto format = CommandFormatOf<SchedulerCommand>();
        AppendHash(fingerprint, format.Type);
        AppendHash(fingerprint, format.Version);
        AppendHash(fingerprint, format.ContractHash);
        for (const auto index : indices) {
            AppendHash(fingerprint, units[index]->Fingerprint().Value);
        }
        std::vector<const RuntimePlanRelation*> partitionRelations;
        if (!relationsByRoot.empty()) partitionRelations = std::move(relationsByRoot[root]);
        std::sort(
            partitionRelations.begin(),
            partitionRelations.end(),
            [](const auto* left, const auto* right) {
                if (left->From != right->From) {
                    return Less(left->From, right->From);
                }
                if (left->To != right->To) {
                    return Less(left->To, right->To);
                }
                return left->Kind < right->Kind;
            });
        for (const auto* relation : partitionRelations) {
            AppendHash(fingerprint, relation->From.Domain);
            AppendHash(fingerprint, relation->From.Provider);
            AppendHash(fingerprint, relation->From.Object);
            AppendHash(fingerprint, relation->To.Domain);
            AppendHash(fingerprint, relation->To.Provider);
            AppendHash(fingerprint, relation->To.Object);
            AppendHash(
                fingerprint,
                static_cast<std::uint64_t>(relation->Kind));
        }
        if (fingerprint == 0) {
            fingerprint = 1;
        }

        CommandPackageBuilder<SchedulerCommand> commands(
            partitionId,
            fingerprint);
        std::vector<std::shared_ptr<const RuntimePlanUnit>> partitionUnits;
        std::vector<AsyncTriggerBindingSpec> asyncTriggers;
        partitionUnits.reserve(indices.size());
        for (const auto index : indices) {
            partitionUnits.push_back(units[index]);
            const auto& unitTriggers =
                units[index]->Publication().AsyncTriggers;
            asyncTriggers.insert(
                asyncTriggers.end(), unitTriggers.begin(), unitTriggers.end());
            auto merged = commands.Merge(units[index]->Commands());
            if (!merged) {
                return Result<std::vector<ExecutionPartitionPlan>>::Failure(merged.GetError());
            }
        }
        result.push_back(ExecutionPartitionPlan{
            ExecutionPartitionId{partitionId},
            ExecutionPartitionFingerprint{fingerprint},
            std::move(partitionUnits),
            std::move(commands).Finish(),
            std::move(asyncTriggers),
            accessPolicy,
            detailedConflictDiagnostics,
            config.Mode,
        });
    }

    std::sort(
        result.begin(),
        result.end(),
        [](const auto& left, const auto& right) {
            return left.Id.Value < right.Id.Value;
        });
    return Result<std::vector<ExecutionPartitionPlan>>::Success(
        std::move(result));
}

}  // namespace tye

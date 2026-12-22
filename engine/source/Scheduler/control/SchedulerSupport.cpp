#include "SchedulerPrivate.hpp"

namespace tye::scheduler_detail {
std::atomic<bool> FailBuildWorkerStart{false};

std::atomic<bool> FailBuildRecordAllocation{false};

std::atomic<bool> SaturateBuildAdmission{false};

std::atomic<void (*)() noexcept> BuildStartedHook{nullptr};

std::atomic<void (*)(scheduler_test::BuildWorkerPhase) noexcept> BuildWorkerPhaseHook{nullptr};

std::atomic<void (*)(scheduler_test::ColdStartupPreparePhase, const char*) noexcept> ColdStartupPrepareHook{nullptr};

std::atomic<void (*)() noexcept> PublicationStorageHookForTesting{nullptr};
std::atomic<bool> FailPublicationMergeAllocationForTesting{false};

std::atomic<scheduler_test::PublicationCancelDeliveryHook>
    PublicationCancelDeliveryHookForTesting{nullptr};

std::atomic<scheduler_test::BoundaryPhaseHook>
    BoundaryPhaseHookForTesting{nullptr};

std::atomic<scheduler_test::PublicationPreparingHook>
    PublicationPreparingHookForTesting{nullptr};

std::atomic<void (*)() noexcept> AfterQueueVisibleHookForTesting{nullptr};

std::atomic<scheduler_test::InitialPublicationEmptyObservedHook>
    InitialPublicationEmptyObservedHookForTesting{nullptr};

std::atomic<void (*)(scheduler_test::InitialBatchPreparePhase, bool, const char*) noexcept>
    InitialBatchPrepareHookForTesting{nullptr};

std::atomic<scheduler_test::ResourceLayoutClaimHook>
    ResourceLayoutClaimHookForTesting{nullptr};

std::atomic<scheduler_test::ResourceLayoutsClaimedHook>
    ResourceLayoutsClaimedHookForTesting{nullptr};

std::atomic<scheduler_test::PublicationOwnerClaimedHook>
    PublicationOwnerClaimedHookForTesting{nullptr};

std::atomic<void (*)() noexcept> PublicationAdmissionHookForTesting{nullptr};

std::atomic<scheduler_test::AccessPublicationHook> AccessPublicationHookForTesting{nullptr};

void NotifyBoundaryPhaseForTesting(
    scheduler_test::BoundaryPhase phase) noexcept {
    const auto hook = BoundaryPhaseHookForTesting.load(
        std::memory_order_acquire);
    if (hook != nullptr) hook(phase);
}

std::size_t BuildHistoryLimit() noexcept {
    constexpr std::size_t DefaultLimit = 64;
    const auto* requested =
        std::getenv("TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT");
    if (requested == nullptr || *requested == '\0') return DefaultLimit;
    std::size_t value = 0;
    for (auto* cursor = requested; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') return DefaultLimit;
        const auto digit = static_cast<std::size_t>(*cursor - '0');
        if (value > (DefaultLimit - digit) / 10) return DefaultLimit;
        value = value * 10 + digit;
    }
    return value >= 2 && value <= DefaultLimit ? value : DefaultLimit;
}

std::size_t PublicationSlotCapacity(std::size_t requested) noexcept {
    constexpr std::size_t DefaultCapacity = 16;
    constexpr std::size_t MaximumCapacity = 64;
    if (requested == 0) return DefaultCapacity;
    return std::min(requested, MaximumCapacity);
}

bool AddEstimatedBytes(
    std::uint64_t& total,
    std::size_t count,
    std::uint64_t bytesPerItem) noexcept {
    if (count > std::numeric_limits<std::uint64_t>::max() / bytesPerItem) {
        return false;
    }
    const auto bytes = static_cast<std::uint64_t>(count) * bytesPerItem;
    if (bytes > std::numeric_limits<std::uint64_t>::max() - total) {
        return false;
    }
    total += bytes;
    return true;
}

Result<std::uint64_t> EstimatePlanBuildBytes(
    const RuntimePlanSnapshot& plan) {
    std::uint64_t bytes = 4096;
    // The build owner also covers PrepareExecutionOrder's unit-dedup scratch.
    if (!AddEstimatedBytes(bytes, plan.Units().size(), 1024 + sizeof(PlanUnitId)) ||
        !AddEstimatedBytes(bytes, plan.Relations().size(), 128) ||
        (!plan.Relations().empty() &&
         (!AddEstimatedBytes(bytes, plan.Units().size(),
             sizeof(std::vector<const RuntimePlanRelation*>) + sizeof(std::size_t)) ||
          !AddEstimatedBytes(bytes, plan.Relations().size(), sizeof(const RuntimePlanRelation*))))) {
        return Result<std::uint64_t>::Failure(
            "scheduler.graph_budget_estimate_overflow",
            "Runtime plan build metadata exceeded the graph budget value range.");
    }
    for (const auto& unit : plan.Units()) {
        if (unit == nullptr) continue;
        const auto& commands = unit->Commands();
        const auto& publication = unit->Publication();
        if (!AddEstimatedBytes(bytes, commands.Nodes.size(), 512) ||
            !AddEstimatedBytes(bytes, commands.Edges.size(), 64) ||
            !AddEstimatedBytes(bytes, commands.CheckPoints.size(), 256) ||
            !AddEstimatedBytes(bytes, commands.Placements.size(), 192) ||
            !AddEstimatedBytes(bytes, commands.Triggers.size(), 256) ||
            !AddEstimatedBytes(bytes, commands.Accesses.size(), 256) ||
            // Partitioner key components (estimated node/bucket allowance) plus
            // one exact bounded pending-reader link per input Access.
            !AddEstimatedBytes(bytes, commands.Accesses.size(), 128 + 2 * sizeof(std::size_t)) ||
            !AddEstimatedBytes(bytes, commands.Capabilities.size(), 128) ||
            !AddEstimatedBytes(bytes, commands.Exports.size(), 192) ||
            !AddEstimatedBytes(bytes, commands.CodeLifetimes.size(), 32) ||
            !AddEstimatedBytes(bytes, commands.HostAccessGrants().size(), 32) ||
            !AddEstimatedBytes(bytes, commands.HostPlacements().size(), 2 * sizeof(CommandPlacementBinding)) ||
            !AddEstimatedBytes(bytes, publication.ModulePins.size(), 64) ||
            !AddEstimatedBytes(bytes, publication.ResourceLayouts.size(), 96) ||
            !AddEstimatedBytes(bytes, publication.Capabilities.size(), 96) ||
            !AddEstimatedBytes(bytes, publication.AsyncTriggers.size(), 256)) {
            return Result<std::uint64_t>::Failure(
                "scheduler.graph_budget_estimate_overflow",
            "Runtime plan unit metadata exceeded the graph budget value range.");
        }
        for (const auto& trigger : commands.Triggers) if (!AddEstimatedBytes(bytes, trigger.Targets.size(), 128))
            return Result<std::uint64_t>::Failure("scheduler.graph_budget_estimate_overflow", "Trigger Target metadata exceeded graph capacity.");
        for (const auto& trigger : publication.AsyncTriggers) if (!AddEstimatedBytes(bytes, trigger.Targets.size(), 128))
            return Result<std::uint64_t>::Failure("scheduler.graph_budget_estimate_overflow", "Trigger binding metadata exceeded graph capacity.");
    }
    if (bytes > std::numeric_limits<std::uint64_t>::max() / 2u) {
        return Result<std::uint64_t>::Failure(
            "scheduler.graph_budget_estimate_overflow",
            "Runtime plan and diagnostic mirror exceeded the graph budget value range.");
    }
    return Result<std::uint64_t>::Success(bytes * 2u);
}

Result<std::uint64_t> EstimateActivePublicationBytes(
    std::size_t units,
    std::size_t relations,
    std::size_t partitions,
    ExecutionMode mode) {
    std::uint64_t bytes = 4096;
    if (!AddEstimatedBytes(
            bytes, units, sizeof(std::shared_ptr<const RuntimePlanUnit>)) ||
        !AddEstimatedBytes(bytes, relations, sizeof(RuntimePlanRelation)) ||
        !AddEstimatedBytes(
            bytes, partitions, sizeof(PublicationPartitionState)) ||
        !AddEstimatedBytes(
            bytes,
            partitions,
            sizeof(std::shared_ptr<CompiledExecutionPartition>)) ||
        // StrictOrder + alternatives (moved into Directory) + conservative
        // reference scratch, choice/lookup tables and the reusable members.
        (mode == ExecutionMode::StrictStable && !AddEstimatedBytes(bytes, partitions,
            3 * sizeof(std::shared_ptr<CompiledExecutionPartition>) +
            sizeof(ActiveExecutionSet::StrictChoice) +
            sizeof(std::pair<const CompiledExecutionPartition*, std::size_t>) + sizeof(std::uint64_t)))) {
        return Result<std::uint64_t>::Failure(
            "scheduler.graph_budget_size_overflow",
            "The active publication view budget estimate overflowed.");
    }
    return Result<std::uint64_t>::Success(bytes);
}

Result<std::uint64_t> EstimateCompiledPartitionBytes(
    const ExecutionPartitionPlan& partition) {
    std::uint64_t bytes = 64u * 1024u;
    // Compile's sorted ownership lookup is temporary but coexists with the
    // compiled graph. Reserve before allocation, including duplicate unit nodes.
    for (const auto& unit : partition.Units) {
        if (unit != nullptr && !AddEstimatedBytes(bytes, unit->Commands().Nodes.size(),
                sizeof(std::pair<ExecutionNodeId, std::size_t>))) {
            return Result<std::uint64_t>::Failure(
                "scheduler.graph_budget_estimate_overflow",
                "Compiled partition ownership scratch exceeded the graph budget value range.");
        }
    }
    const auto& commands = partition.Commands;
    if (!AddEstimatedBytes(bytes, partition.Units.size(), 2048) ||
        (!commands.Accesses.empty() && !AddEstimatedBytes(bytes, commands.Nodes.size(),
            sizeof(std::pair<LogicalCommandId, std::size_t>))) ||
        !AddEstimatedBytes(bytes, commands.Nodes.size(), 4096 + sizeof(std::unique_ptr<HostNativeCommandInvocation>)) ||
        !AddEstimatedBytes(bytes, commands.Edges.size(), 256) ||
        !AddEstimatedBytes(bytes, commands.CheckPoints.size(), 1024) ||
        !AddEstimatedBytes(bytes, commands.Placements.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.Triggers.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.Accesses.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.Capabilities.size(), 256) ||
        !AddEstimatedBytes(bytes, commands.Exports.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.CodeLifetimes.size(), 64) ||
        !AddEstimatedBytes(bytes, commands.HostAccessGrants().size(), 32) ||
        !AddEstimatedBytes(bytes, commands.HostPlacements().size(), 2 * sizeof(CommandPlacementBinding)) ||
        !AddEstimatedBytes(bytes, partition.AsyncTriggers.size(), 512) ||
        (partition.Mode == ExecutionMode::StrictStable &&
         (!AddEstimatedBytes(bytes, commands.Nodes.size(), sizeof(std::size_t) + sizeof(ExecutionNodeId)) ||
          !AddEstimatedBytes(bytes, partition.Units.size(), sizeof(PlanUnitId)) ||
          !AddEstimatedBytes(bytes, 1, sizeof(std::shared_ptr<CompiledExecutionPartition>))))) {
        return Result<std::uint64_t>::Failure(
            "scheduler.graph_budget_estimate_overflow",
            "Compiled partition metadata exceeded the graph budget value range.");
    }
    for (const auto& trigger : partition.AsyncTriggers) if (!AddEstimatedBytes(bytes, trigger.Targets.size(), 512))
        return Result<std::uint64_t>::Failure("scheduler.graph_budget_estimate_overflow", "Compiled Trigger Targets exceeded graph capacity.");
    return Result<std::uint64_t>::Success(bytes);
}

Result<std::uint64_t> EstimateLegacyGraphBytes(
    const CommandPackage<SchedulerCommand>& commands,
    ExecutionMode mode) {
    std::uint64_t bytes = 64u * 1024u;
    if ((!commands.Accesses.empty() && !AddEstimatedBytes(bytes, commands.Nodes.size(),
            sizeof(std::pair<LogicalCommandId, std::size_t>))) ||
        !AddEstimatedBytes(bytes, commands.Nodes.size(), 4096 + sizeof(std::unique_ptr<HostNativeCommandInvocation>)) ||
        !AddEstimatedBytes(bytes, commands.Edges.size(), 256) ||
        !AddEstimatedBytes(bytes, commands.CheckPoints.size(), 1024) ||
        !AddEstimatedBytes(bytes, commands.Placements.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.Accesses.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.Capabilities.size(), 256) ||
        !AddEstimatedBytes(bytes, commands.Exports.size(), 512) ||
        !AddEstimatedBytes(bytes, commands.CodeLifetimes.size(), 64) ||
        !AddEstimatedBytes(bytes, commands.HostAccessGrants().size(), 32) ||
        !AddEstimatedBytes(bytes, commands.HostPlacements().size(), 2 * sizeof(CommandPlacementBinding)) ||
        (mode == ExecutionMode::StrictStable &&
         !AddEstimatedBytes(bytes, commands.Nodes.size(), sizeof(std::size_t) + sizeof(ExecutionNodeId)))) {
        return Result<std::uint64_t>::Failure(
            "scheduler.graph_budget_estimate_overflow",
            "Legacy compiled graph metadata exceeded the graph budget value range.");
    }
    return Result<std::uint64_t>::Success(bytes);
}

bool LessPlanUnit(PlanUnitId left, PlanUnitId right) noexcept {
    if (left.Domain != right.Domain) return left.Domain < right.Domain;
    if (left.Provider != right.Provider) return left.Provider < right.Provider;
    return left.Object < right.Object;
}

bool LessPlanRelation(
    const RuntimePlanRelation& left,
    const RuntimePlanRelation& right) noexcept {
    if (left.From != right.From) return LessPlanUnit(left.From, right.From);
    if (left.To != right.To) return LessPlanUnit(left.To, right.To);
    return left.Kind < right.Kind;
}

Result<void> ValidateResourceLayoutEvidence(
    const RuntimePlanSnapshot& plan) {
    for (const auto& unit : plan.Units()) {
        if (unit == nullptr) {
            return Result<void>::Failure(
                "scheduler.resource_layout_proof_invalid",
                "A runtime plan contains a null unit while validating Resource layout evidence.");
        }
        for (const auto& layout : unit->Publication().ResourceLayouts) {
            if (!layout.Owner.IsValid() || layout.Owner.Type == 0 ||
                layout.LayoutRevision == 0 ||
                layout.ValidationContext == nullptr ||
                layout.Validate == nullptr || layout.TryClaim == nullptr ||
                layout.ReleaseClaim == nullptr ||
                !layout.ValidationLifetime) {
                return Result<void>::Failure(
                    "scheduler.resource_layout_proof_invalid",
                    "A runtime plan contains incomplete Resource layout evidence.");
            }
            if (!layout.Validate(
                    layout.ValidationContext,
                    layout.Owner,
                    layout.LayoutRevision)) {
                return Result<void>::Failure(
                    "scheduler.resource_layout_stale",
                    "A Resource Handle generation or schema layout changed before publication claim.");
            }
        }
    }
    return Result<void>::Success();
}

// Called only while the original cross-subsystem visibility gate is held.
// This is publication admission, not an invocation/Task permission check.
bool ValidateAccessPublication(const RuntimePlanSnapshot& plan,
    const PublicationVisibilityGate* gate, const ExecutionBuildTicket& ticket,
    const ExecutionPublicationHooks& hooks, bool claimed) noexcept {
    if (const auto observe = AccessPublicationHookForTesting.load(std::memory_order_acquire))
        observe(ticket, plan, hooks, gate, claimed);
    HostAccessPublicationProjection projection;
    if (hooks.PrepareAccessPublication &&
        !hooks.PrepareAccessPublication(hooks.Context, ticket, plan, claimed, projection)) return false;
    for (const auto& unit : plan.Units()) {
        if (!unit) return false;
        for (const auto& set : unit->Commands().HostAccessGrants())
            if (!set || !set->PublicationValid(gate,
                hooks.PrepareAccessPublication ? &projection : nullptr)) return false;
    }
    return true;
}

void ReleaseResourceLayoutClaimsAtBoundary(
    const RuntimePlanSnapshot& plan,
    std::size_t maximum) noexcept {
    std::size_t released = 0;
    for (const auto& unit : plan.Units()) {
        if (unit == nullptr) continue;
        for (const auto& layout : unit->Publication().ResourceLayouts) {
            if (released == maximum) return;
            layout.ReleaseClaim(layout.ValidationContext);
            ++released;
        }
    }
}

bool ClaimResourceLayoutEvidenceAtBoundary(
    const RuntimePlanSnapshot& plan) noexcept {
    std::size_t claimed = 0;
    for (const auto& unit : plan.Units()) {
        if (unit == nullptr) {
            ReleaseResourceLayoutClaimsAtBoundary(plan, claimed);
            return false;
        }
        for (const auto& layout : unit->Publication().ResourceLayouts) {
            if (!layout.Owner.IsValid() || layout.Owner.Type == 0 ||
                layout.LayoutRevision == 0 ||
                layout.ValidationContext == nullptr ||
                layout.Validate == nullptr || layout.TryClaim == nullptr ||
                layout.ReleaseClaim == nullptr ||
                !layout.ValidationLifetime ||
                !layout.TryClaim(
                    layout.ValidationContext,
                    layout.Owner,
                    layout.LayoutRevision)) {
                ReleaseResourceLayoutClaimsAtBoundary(plan, claimed);
                return false;
            }
            ++claimed;
        }
    }
    return true;
}

bool HasCompiledPartition(
    const ActiveExecutionSet* execution,
    const ExecutionPartitionPlan& partition) noexcept {
    if (execution == nullptr) return false;
    return std::any_of(
        execution->Partitions.begin(),
        execution->Partitions.end(),
        [&](const auto& compiled) {
            return compiled != nullptr && compiled->Id() == partition.Id &&
                   compiled->Fingerprint() == partition.Fingerprint;
        });
}

Result<void> ProveMergedPublication(
    PublicationPlanView active,
    const ActiveExecutionSet* activeExecution,
    std::span<const PublicationCandidateView> candidates,
    RuntimePlanPartitionerConfig config,
    PublicationMergeClassification* classification) {
    if (classification != nullptr) *classification = {};
    std::vector<PublicationCandidateView> ordered;
    const auto fail = [&](PublicationMergeKind kind,
                          std::size_t staleCandidate,
                          std::string_view code, std::string_view message) {
        if (classification != nullptr) {
            classification->Kind = kind;
            classification->StaleCandidate = staleCandidate;
            classification->StaleClosure =
                staleCandidate < ordered.size()
                    ? ordered[staleCandidate].Closure
                    : nullptr;
        }
        return Result<void>::Failure(std::move(code), std::move(message));
    };
    try {
        if (FailPublicationMergeAllocationForTesting.exchange(false, std::memory_order_acq_rel))
            throw std::bad_alloc{};
        ordered.assign(candidates.begin(), candidates.end());
        if (std::any_of(
                ordered.begin(), ordered.end(), [](const auto& candidate) {
                    return candidate.Closure == nullptr ||
                           candidate.Plan == nullptr ||
                           candidate.Execution == nullptr ||
                           !candidate.Closure->IsValid();
                })) {
            return fail(
                PublicationMergeKind::ProofFailed,
                std::numeric_limits<std::size_t>::max(),
                "scheduler.publication_merge_invalid",
                "A publication merge requires a valid closure, logical plan, and compiled execution set.");
        }
        std::sort(
            ordered.begin(),
            ordered.end(),
            [](const auto& left, const auto& right) {
                return left.Closure->Id < right.Closure->Id;
            });

        std::vector<std::shared_ptr<const RuntimePlanUnit>> units(
            active.Units.begin(), active.Units.end());
        std::vector<RuntimePlanRelation> relations(
            active.Relations.begin(), active.Relations.end());
        auto generation = active.Generation;
        auto version = active.Version;
        for (const auto& candidate : ordered) {
            const auto& closure = *candidate.Closure;
            units.erase(
                std::remove_if(
                    units.begin(), units.end(), [&](const auto& unit) {
                        return unit == nullptr || closure.Contains(unit->Id());
                    }),
                units.end());
            for (const auto& unit : candidate.Plan->Units()) {
                if (unit != nullptr && closure.Contains(unit->Id())) {
                    units.push_back(unit);
                }
            }
            relations.erase(
                std::remove_if(
                    relations.begin(), relations.end(), [&](const auto& relation) {
                        return closure.Contains(relation.From) ||
                               closure.Contains(relation.To);
                    }),
                relations.end());
            for (const auto& relation : candidate.Plan->Relations()) {
                if (closure.Contains(relation.From) ||
                    closure.Contains(relation.To)) {
                    relations.push_back(relation);
                }
            }
            if (candidate.Plan->Generation() >= generation) {
                generation = candidate.Plan->Generation();
                version = candidate.Plan->Version();
            }
        }

        std::sort(
            units.begin(), units.end(), [](const auto& left, const auto& right) {
                return LessPlanUnit(left->Id(), right->Id());
            });
        std::sort(relations.begin(), relations.end(), LessPlanRelation);
        relations.erase(
            std::unique(relations.begin(), relations.end()), relations.end());

        RuntimePlanSnapshotBuilder builder;
        for (const auto& unit : units) {
            auto added = builder.AddUnit(unit);
            if (!added) return added;
        }
        for (const auto& relation : relations) {
            auto added = builder.AddRelation(relation);
            if (!added) return added;
        }
        auto merged = builder.Finish(generation, version);
        if (!merged) {
            return Result<void>::Failure(merged.GetError());
        }
        auto partitions = RuntimePlanPartitioner::Build(
            *merged.Value(), config);
        if (!partitions) {
            return fail(
                PublicationMergeKind::ProofFailed,
                std::numeric_limits<std::size_t>::max(),
                partitions.GetError().Code(), partitions.GetError().Message());
        }

        for (const auto& partition : partitions.Value()) {
            const PublicationCandidateView* owner = nullptr;
            for (const auto& candidate : ordered) {
                const auto touches = std::any_of(
                    partition.Units.begin(),
                    partition.Units.end(),
                    [&](const auto& unit) {
                        return candidate.Closure->Contains(unit->Id());
                    });
                if (!touches) continue;
                if (owner != nullptr) {
                    return fail(
                        PublicationMergeKind::ReservationBusy,
                        std::numeric_limits<std::size_t>::max(),
                        "scheduler.publication_closure_busy",
                        "The merged logical plan creates a dependency between separately reserved publication closures.");
                }
                owner = &candidate;
            }
            if (owner == nullptr) {
                if (!HasCompiledPartition(activeExecution, partition)) {
                    return fail(
                        PublicationMergeKind::PartitionUnproven,
                        std::numeric_limits<std::size_t>::max(),
                        "scheduler.publication_partition_unproven",
                        "An unchanged merged partition has no exact compiled active baseline.");
                }
                continue;
            }
            const auto contained = std::all_of(
                partition.Units.begin(),
                partition.Units.end(),
                [&](const auto& unit) {
                    return owner->Closure->Contains(unit->Id());
                });
            if (!contained) {
                return fail(
                    PublicationMergeKind::ClosureStale,
                    static_cast<std::size_t>(owner - ordered.data()),
                    "scheduler.publication_closure_stale",
                    "The merged logical plan expands a reserved publication beyond its proven closure.");
            }
            if (!HasCompiledPartition(owner->Execution, partition)) {
                return fail(
                    PublicationMergeKind::ClosureStale,
                    static_cast<std::size_t>(owner - ordered.data()),
                    "scheduler.publication_closure_stale",
                    "A merged publication partition does not match the candidate compiled outside EpochBoundary.");
            }
        }
        if (classification != nullptr) {
            classification->Kind = PublicationMergeKind::Valid;
            classification->StaleCandidate =
                std::numeric_limits<std::size_t>::max();
        }
        return Result<void>::Success();
    } catch (const std::exception& exception) {
        return fail(
            PublicationMergeKind::ProofFailed,
            std::numeric_limits<std::size_t>::max(),
            "scheduler.publication_merge_failed", exception.what());
    } catch (...) {
        return fail(
            PublicationMergeKind::ProofFailed,
            std::numeric_limits<std::size_t>::max(),
            "scheduler.publication_merge_failed",
            "Scheduler could not prove the merged publication plan.");
    }
}

std::vector<DiagnosticSubject> CommandDiagnosticSubjects(
    const CommandExecutionIssue& issue) {
    std::vector<DiagnosticSubject> subjects;
    subjects.reserve(issue.Owner.IsValid() ? 2 : 1);
    if (issue.Owner.IsValid()) {
        subjects.push_back(HostVerifiedDiagnosticSubject(
            abi::MakeModuleSubject(issue.Owner)));
    }
    subjects.push_back(HostVerifiedDiagnosticSubject(
        abi::MakeCommandSubject(issue.Node)));
    return subjects;
}
} // namespace tye::scheduler_detail
namespace tye::scheduler_test {
void SetPublicationStorageHook(void (*hook)() noexcept) noexcept {
    PublicationStorageHookForTesting.store(hook, std::memory_order_release);
}

void SetFailNextPublicationMergeAllocation(bool fail) noexcept {
    FailPublicationMergeAllocationForTesting.store(fail, std::memory_order_release);
}

void SetPublicationCancelDeliveryHook(
    PublicationCancelDeliveryHook hook) noexcept {
    PublicationCancelDeliveryHookForTesting.store(
        hook, std::memory_order_release);
}

void SetBoundaryPhaseHook(BoundaryPhaseHook hook) noexcept {
    BoundaryPhaseHookForTesting.store(hook, std::memory_order_release);
}

void SetPublicationPreparingHook(PublicationPreparingHook hook) noexcept {
    PublicationPreparingHookForTesting.store(hook, std::memory_order_release);
}

void SetAfterQueueVisibleHook(void (*hook)() noexcept) noexcept {
    AfterQueueVisibleHookForTesting.store(hook, std::memory_order_release);
}

void SetInitialPublicationEmptyObservedHook(
    InitialPublicationEmptyObservedHook hook) noexcept {
    InitialPublicationEmptyObservedHookForTesting.store(
        hook, std::memory_order_release);
}

void SetInitialBatchPrepareHook(void (*hook)(InitialBatchPreparePhase,
    bool, const char*) noexcept) noexcept {
    InitialBatchPrepareHookForTesting.store(hook, std::memory_order_release);
}

void SetResourceLayoutClaimHook(ResourceLayoutClaimHook hook) noexcept {
    ResourceLayoutClaimHookForTesting.store(hook, std::memory_order_release);
}

void SetResourceLayoutsClaimedHook(ResourceLayoutsClaimedHook hook) noexcept {
    ResourceLayoutsClaimedHookForTesting.store(hook, std::memory_order_release);
}

void SetPublicationOwnerClaimedHook(
    PublicationOwnerClaimedHook hook) noexcept {
    PublicationOwnerClaimedHookForTesting.store(
        hook, std::memory_order_release);
}

void SetPublicationAdmissionHook(void (*hook)() noexcept) noexcept {
    PublicationAdmissionHookForTesting.store(hook, std::memory_order_release);
}

void SetAccessPublicationHook(AccessPublicationHook hook) noexcept {
    AccessPublicationHookForTesting.store(hook, std::memory_order_release);
}
} // namespace tye::scheduler_test

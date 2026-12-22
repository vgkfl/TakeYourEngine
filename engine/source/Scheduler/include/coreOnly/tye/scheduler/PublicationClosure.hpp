#ifndef TYE_CORE_SCHEDULER_CORE_PLAN_PUBLICATION_CLOSURE_HPP
#define TYE_CORE_SCHEDULER_CORE_PLAN_PUBLICATION_CLOSURE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>

namespace tye {

struct PublicationPartitionState final {
    ExecutionPartitionId Id;
    ExecutionPartitionFingerprint Fingerprint;
    std::vector<PlanUnitId> Units;

    friend bool operator==(
        const PublicationPartitionState&,
        const PublicationPartitionState&) = default;
};

struct PublicationPlanView final {
    std::uint64_t Generation = 0;
    ExecutionPlanVersion Version;
    std::span<const std::shared_ptr<const RuntimePlanUnit>> Units;
    std::span<const RuntimePlanRelation> Relations;
    std::span<const PublicationPartitionState> Partitions;
};

enum class PublicationOwnerKind : std::uint8_t {
    World,
    Module,
    Resource,
    ResourceLayout,
    Capability,
};

struct PublicationOwner final {
    PublicationOwnerKind Kind = PublicationOwnerKind::World;
    std::uint64_t Value0 = 0;
    std::uint64_t Value1 = 0;
    std::uint64_t Value2 = 0;
    std::uint64_t Value3 = 0;

    friend constexpr bool operator==(
        const PublicationOwner&,
        const PublicationOwner&) = default;
};

struct PublicationUnitState final {
    PlanUnitId Id;
    bool Present = false;
    PlanUnitRevision Revision;
    PlanUnitFingerprint Fingerprint;
    ExecutionPlanVersion Version;

    friend constexpr bool operator==(
        const PublicationUnitState&,
        const PublicationUnitState&) = default;
};

struct PublicationCoupling final {
    PlanUnitId Left;
    PlanUnitId Right;
};

struct PublicationClosure final {
    std::uint64_t Id = 0;
    bool GlobalFallback = false;
    std::vector<PlanUnitId> Units;
    std::vector<PublicationPartitionState> ActivePartitions;
    std::vector<PublicationPartitionState> CandidatePartitions;
    std::vector<PublicationUnitState> BaselineUnits;
    std::vector<RuntimePlanRelation> BaselineRelations;
    std::vector<PublicationOwner> Owners;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] bool Contains(PlanUnitId unit) const noexcept;
    [[nodiscard]] bool Overlaps(const PublicationClosure& other) const noexcept;
    [[nodiscard]] bool MatchesBaseline(
        PublicationPlanView active) const noexcept;
};

class PublicationClosureBuilder final {
public:
    static Result<PublicationClosure> Build(
        PublicationPlanView active,
        const RuntimePlanSnapshot& candidate,
        std::span<const ExecutionPartitionPlan> candidatePartitions,
        std::span<const PublicationCoupling> coupling = {});

    static std::vector<PublicationPartitionState> DescribePartitions(
        std::span<const ExecutionPartitionPlan> partitions);
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_PLAN_PUBLICATION_CLOSURE_HPP

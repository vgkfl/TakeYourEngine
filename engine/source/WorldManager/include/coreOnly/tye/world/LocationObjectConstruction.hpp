#ifndef TYE_WORLD_LOCATION_OBJECT_CONSTRUCTION_HPP
#define TYE_WORLD_LOCATION_OBJECT_CONSTRUCTION_HPP
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandPlacementGrant.hpp>
namespace tye {
struct LocationObjectFactoryAccess;
namespace world_test { struct LocationStorageAccess; }
// Trusted Host construction/rollback owner. Not a module grant or a published
// object API. Admission requires WorldManager's bound Host custody. Its pending
// index retains this controller; the process root retains all Host contexts.
class LocationObjectConstruction final {
public:
    enum class Kind { Control, System, Launcher };
    enum class Phase { Empty, Preparing, Constructing, Constructed, Binding, Sourcing, Restoring, QuiesceCallback, CommandCallback, PendingDestroy, Destroying, Destroyed, Rejected, Retained };
    static Result<std::shared_ptr<LocationObjectConstruction>> Create(
        std::shared_ptr<LocationDirectory>, TyeAbiOpaqueHandle location,
        ModuleGenerationOwner, Kind, TypeId, WorldHandle,
        std::shared_ptr<const void> implementationCode = {}, const HostCodeOwnerFactory* = nullptr);
    ~LocationObjectConstruction();
    Phase Inspect() const;
    Result<std::shared_ptr<const HostCommandPlacementGrant>> GrantCommand(
        ExecutionNodeId, const std::shared_ptr<void>&, std::uint64_t role);
private:
    friend class WorldManager;
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> BeginCommand(
        const std::shared_ptr<void>&, ModuleGenerationOwner, AsyncScopeIdentity, std::uint64_t);
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> PrepareCommand(
        const std::shared_ptr<void>&, ModuleGenerationOwner, AsyncScopeIdentity, std::uint64_t);
    Result<void> EnterCommand(const std::shared_ptr<LocationDirectory::WorkTicket>&);
    void ReleaseCommand(const std::shared_ptr<LocationDirectory::WorkTicket>&) noexcept;
    Result<void> FinishCommand(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool);
    // The original owner drives the same pre-reserved cleanup ticket, either
    // from the World drain or the Directory's controlled dispatch service.
    Result<void> DriveRetirementCurrent(
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimed = {});
    friend struct LocationObjectFactoryAccess;
    friend struct world_test::LocationStorageAccess;
    struct State;
    explicit LocationObjectConstruction(std::unique_ptr<State>);
    std::unique_ptr<State> _state;
    std::weak_ptr<LocationObjectConstruction> _owner;
};
}
#endif

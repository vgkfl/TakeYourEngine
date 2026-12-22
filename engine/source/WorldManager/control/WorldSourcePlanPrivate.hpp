#pragma once

#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/OwnedSourceSnapshot.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SystemHostTopologyTransaction.hpp>

#include <string>
#include <unordered_map>
#include <unordered_set>

namespace tye {

class HostPortObjectBridge;
template <typename View> struct PreparedSourcePlan;

SystemHostId SourceExportRoot(const ISystemHost& host) noexcept;
bool IsCAbiPlanSystemHost(const ISystemHost& host) noexcept;
Result<std::shared_ptr<ISystemHost>> RefreshCAbiPlanSystemHost(const ISystemHost&);
const ModulePlanReservation* CAbiPlanReservation(const ISystemHost& host) noexcept;

Result<WorldManager::LocationSourceObservation> CaptureLocationSourceSnapshot(
    const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
    const std::shared_ptr<void>& object,
    const std::shared_ptr<AccessProviderSession>& access, bool retainPlan,
    std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>>& plan);

Result<std::shared_ptr<ISystemHost>> CreateCAbiSystemHost(
    const ObjectPlanBinding& binding, const std::shared_ptr<void>& object,
    ModuleGenerationOwner owner, WorldHandle world,
    std::shared_ptr<const void> codeLifetime, abi::ResourceHostApi resources,
    std::shared_ptr<const CommandContextTable> inheritedContexts,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    abi::ControlAccessHostApi controls);

LogicalCommandId FromCAbi(TyeAbiCommandIdentity command) noexcept;
Result<std::string> CopyCAbiText(TyeAbiStringView value, const char* code,
                                  const char* message, bool allowEmpty = false);

template <typename View>
struct PreparedSourcePlan final {
    std::shared_ptr<OwnedSourceSnapshot<View>> Snapshot;
    struct HostVisit {
        const TyePlanHostV1* Record;
        std::uint8_t State = 0;
        SystemHostId Mapped = 0;
        std::unordered_set<TypeId> Ports;
        std::unordered_set<TypeId> Points;
    };
    std::unordered_map<std::uint64_t, HostVisit> Hosts;
    std::uint64_t Root = 0;
    std::string Name;
    SourcePlanGraph Graph;
    std::uint64_t Fingerprint = 0;
};

Result<std::shared_ptr<ISystemHost>> MaterializeWorldLocationSourcePlan(
    PreparedSourcePlan<TyeLocationPlanViewV1> prepared,
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<const void>& codeLifetime, abi::ResourceHostApi resources,
    const std::shared_ptr<const CommandContextTable>& inheritedContexts,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    const std::shared_ptr<LocationObjectConstruction>& location,
    const std::shared_ptr<HostPortObjectBridge>& ports, abi::ControlAccessHostApi controls);
Result<std::shared_ptr<ISystemHost>> MaterializeStaticLocationSourcePlan(
    PreparedSourcePlan<TyeLocationPlanViewV1> prepared,
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<const void>& codeLifetime, abi::ResourceHostApi resources,
    const std::shared_ptr<const CommandContextTable>& inheritedContexts,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    const std::shared_ptr<LocationObjectConstruction>& location,
    const std::shared_ptr<HostPortObjectBridge>& ports, abi::ControlAccessHostApi controls);

template <typename View>
Result<PreparedSourcePlan<View>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<View>> snapshot);

extern template Result<PreparedSourcePlan<TyePlanViewV1>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<TyePlanViewV1>>);
extern template Result<PreparedSourcePlan<TyeLocationPlanViewV1>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<TyeLocationPlanViewV1>>);

} // namespace tye

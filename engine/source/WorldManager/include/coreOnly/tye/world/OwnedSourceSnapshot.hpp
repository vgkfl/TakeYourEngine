#ifndef TYE_WORLD_OWNED_SOURCE_SNAPSHOT_HPP
#define TYE_WORLD_OWNED_SOURCE_SNAPSHOT_HPP

#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <Scheduler/include/Interface/tye/system/CommandRegistration.hpp>
#include <algorithm>
#include <memory>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>
#include <utility>

namespace tye {

// Internal borrowed-view capture only. This is neither a validated graph nor
// a callable SystemHost. Command layout/placement stays in its source type.
template<class View>
class OwnedSourceSnapshot final {
    using Command = std::remove_cv_t<std::remove_pointer_t<decltype(View::Commands)>>;
public:
    OwnedSourceSnapshot(const OwnedSourceSnapshot&) = delete;
    OwnedSourceSnapshot& operator=(const OwnedSourceSnapshot&) = delete;

    static Result<std::shared_ptr<OwnedSourceSnapshot>> Copy(
        const View& source, std::shared_ptr<ModulePlanBudgetState> budget,
        std::shared_ptr<void> object, std::shared_ptr<const void> code,
        const TyePlanCommandRegistryViewV1* registry = nullptr,const TyePlanBindInstancesViewV1* bindings=nullptr) {
        using Output = Result<std::shared_ptr<OwnedSourceSnapshot>>;
        const auto fail = [](const char* message) { return Output::Failure("module.plan_capacity", message); };
        if (!budget || !budget->Ledger || !object || !code)
            return Output::Failure("module.plan_budget_required", "Source capture requires its original budget, object and code owners.");
        if (!source.HostCount || !source.Hosts || (!source.Commands && source.CommandCount) ||
            (!source.Dependencies && source.DependencyCount) || (!source.Exports && source.ExportCount) ||
            (!source.Points && source.PointCount) || (!source.Triggers && source.TriggerCount))
            return Output::Failure("module.c_system_plan_invalid", "A borrowed source has incomplete top-level spans.");
        const auto& policy = budget->Policy;
        std::uint64_t records = std::uint64_t(source.HostCount) + source.CommandCount + source.DependencyCount +
            source.ExportCount + source.PointCount + source.TriggerCount;
        // The existing 512-byte adaptation/index estimate remains reserved.
        // Add owned capture storage for the real capture/adaptation overlap.
        std::uint64_t bytes = sizeof(OwnedSourceSnapshot);
        const auto add = [&](std::uint64_t count, std::uint64_t size) {
            if (bytes > policy.PlanSourceBytes || count > (policy.PlanSourceBytes - bytes) / size) return false;
            bytes += count * size; return true;
        };
        if (records > policy.PlanSourceRecords || !add(records, 512) ||
            !add(source.HostCount, sizeof(TyePlanHostV1)) || !add(source.CommandCount, sizeof(Command)) ||
            !add(source.DependencyCount, sizeof(TyePlanDependencyV1)) || !add(source.ExportCount, sizeof(TyePlanExportV1)) ||
            !add(source.PointCount, sizeof(TyePlanPointV1)) || !add(source.TriggerCount, sizeof(TyePlanTriggerV1)))
            return fail("Source records and capture/adaptation overlap exceed capacity.");
        const auto refs = [&](const void* data, std::uint32_t count, std::size_t size) {
            if ((!data && count) || count > policy.PlanSourceRecords - records || !add(count, 512 + size)) return false;
            records += count; return true;
        };
        for (std::uint32_t i = 0; i < source.CommandCount; ++i) {
            const auto& c = source.Commands[i];
            if (!refs(c.Before, c.BeforeCount, sizeof(TyePlanPointRefV1)) ||
                !refs(c.After, c.AfterCount, sizeof(TyePlanPointRefV1))) return fail("Command references exceed capacity.");
        }
        for (std::uint32_t i = 0; i < source.PointCount; ++i) {
            const auto& p = source.Points[i];
            if (!refs(p.Before, p.BeforeCount, sizeof(TyePlanPointRefV1)) ||
                !refs(p.After, p.AfterCount, sizeof(TyePlanPointRefV1))) return fail("Point references exceed capacity.");
        }
        for (std::uint32_t i = 0; i < source.TriggerCount; ++i)
            if (!refs(source.Triggers[i].Targets, source.Triggers[i].TargetCount, sizeof(TyePlanTargetV1)))
                return fail("Trigger targets exceed capacity.");
        const std::uint64_t textCount = 1ull + source.HostCount + source.CommandCount + source.ExportCount + source.PointCount;
        const std::uint64_t refsCount = 2ull * (std::uint64_t(source.CommandCount) + source.PointCount);
        if (!add(textCount, sizeof(std::unique_ptr<char[]>)) || !add(refsCount, sizeof(std::unique_ptr<TyePlanPointRefV1[]>)) ||
            !add(source.TriggerCount, sizeof(std::unique_ptr<TyePlanTargetV1[]>))) return fail("Capture indexes exceed capacity.");
        const auto text = [&](TyeAbiStringView v) {
            return (!v.Size || v.Data) && add(v.Size, 5) && add(1, 1);
        };
        bool fits = text(source.Name);
        for (std::uint32_t i = 0; fits && i < source.HostCount; ++i) fits = text(source.Hosts[i].Name);
        for (std::uint32_t i = 0; fits && i < source.CommandCount; ++i) fits = text(source.Commands[i].Name);
        for (std::uint32_t i = 0; fits && i < source.ExportCount; ++i) fits = text(source.Exports[i].Name);
        for (std::uint32_t i = 0; fits && i < source.PointCount; ++i) fits = text(source.Points[i].Name);
        if (!fits) return fail("Source strings exceed capture capacity.");
        if (registry != nullptr) {
            if (registry->StructSize != sizeof(*registry) || registry->Version != 1 ||
                registry->ContractHash != TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH ||
                registry->Reserved != 0 || registry->Count != source.CommandCount ||
                (registry->Count != 0 && registry->Entries == nullptr) ||
                registry->Count > policy.PlanSourceRecords - records ||
                !add(registry->Count, sizeof(TyePlanCommandRegistrationV1) +
                                      sizeof(RegisteredCommandType) + 512))
                return fail("Command registration exceeds source capture capacity.");
            records += registry->Count;
            for (std::uint32_t i = 0; i < registry->Count; ++i) {
                const auto& entry = registry->Entries[i];
                const auto& command = source.Commands[i].Identity;
                if (entry.StructSize != sizeof(entry) || entry.Version != 1 ||
                    entry.ContractHash != TYE_PLAN_COMMAND_REGISTRATION_HASH ||
                    entry.Identity.Host != command.Host ||
                    entry.Identity.Slot != command.Slot ||
                    entry.Identity.Generation != command.Generation ||
                    (entry.Flags & ~TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL) != 0 ||
                    !text(entry.StableKey) ||
                    (entry.StableKey.Size == 0 &&
                     (entry.HistoryNumber != 0 || entry.Flags != 0)) ||
                    (entry.StableKey.Size != 0 && entry.HistoryNumber == 0))
                    return Output::Failure("module.plan_registration_invalid",
                        "A Command registration is missing, misaligned or invalid.");
            }
        }
        if(bindings){
            if(bindings->StructSize<sizeof(*bindings) || bindings->Version!=1 || bindings->ContractHash!=TYE_PLAN_BIND_INSTANCES_VIEW_HASH || bindings->Reserved ||
                bindings->Count!=source.CommandCount || (bindings->Count && !bindings->Entries) || bindings->Count>policy.PlanSourceRecords-records || !add(bindings->Count,sizeof(std::shared_ptr<const void>)+160))return Output::Failure("module.plan_binding_instances_invalid","The optional binding instances do not match the borrowed source.");
            records+=bindings->Count;
            for(std::uint32_t i=0;i<bindings->Count;++i){const auto& entry=bindings->Entries[i];const auto& id=source.Commands[i].Identity;
                if(entry.StructSize<sizeof(entry) || entry.Version!=1 || entry.ContractHash!=TYE_PLAN_BIND_INSTANCE_HASH || !entry.Context || !entry.Acquire || !entry.Release ||
                    entry.Identity.Host!=id.Host || entry.Identity.Slot!=id.Slot || entry.Identity.Generation!=id.Generation)return Output::Failure("module.plan_binding_instances_invalid","A binding instance record is missing its original command or lifetime contract.");}
        }
        try {
            auto reservation = std::make_shared<ModulePlanReservation>();
            auto admitted = reservation->Admit(budget, bytes, records);
            if (!admitted) return Output::Failure(admitted.GetError());
            auto result = std::shared_ptr<OwnedSourceSnapshot>(new OwnedSourceSnapshot,
                [storage = reservation, lifetime = code](OwnedSourceSnapshot* snapshot) mutable noexcept {
                    // The capture estimate includes this allocation as well as
                    // its arrays. Retain the original owners through delete,
                    // then clear them even if a weak control block survives.
                    delete snapshot;
                    storage.reset();
                    lifetime.reset();
                });
            result->_code = std::move(code); result->_object = std::move(object);
            result->_reservation = std::move(reservation);
            result->_strings = std::make_unique<std::unique_ptr<char[]>[]>(textCount);
            result->_refs = std::make_unique<std::unique_ptr<TyePlanPointRefV1[]>[]>(refsCount);
            result->_targets = std::make_unique<std::unique_ptr<TyePlanTargetV1[]>[]>(source.TriggerCount);
            result->_view = source;
            result->_registrations.resize(source.CommandCount);
            if(bindings)result->_bindingInstances.resize(source.CommandCount);
            if(bindings)for(std::uint32_t i=0;i<bindings->Count;++i){const auto& entry=bindings->Entries[i];void* lease=nullptr;const void* identity=nullptr;TyeAbiModuleError error{};
                struct LeaseGuard {void*& Value;void (TYE_ABI_CALL *Release)(void*);~LeaseGuard(){if(Value)Release(Value);}}guard{lease,entry.Release};
                if(!entry.Acquire(entry.Context,&lease,&identity,&error) || !lease || !identity)return Output::Failure("module.plan_binding_instance_acquire","The original source did not retain its actual binding instance.");
                auto retained=std::exchange(lease,nullptr);
                result->_bindingInstances[i]=std::shared_ptr<const void>(identity,[retained,release=entry.Release,code=result->_code,storage=result->_reservation](const void*)noexcept{release(retained);});
            }
            if (registry != nullptr) {
                for (std::uint32_t i = 0; i < registry->Count; ++i) {
                    const auto& entry = registry->Entries[i];
                    if (entry.StableKey.Size == 0) continue;
                    std::string key(entry.StableKey.Data,
                                    static_cast<std::size_t>(entry.StableKey.Size));
                    result->_registrations[i] = RegisteredCommandType{
                        MakeTypeId(key), std::move(key), entry.HistoryNumber,
                        (entry.Flags & TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL) == 0};
                }
            }
            const auto array = [](auto& output, const auto* input, std::uint32_t count) {
                if (count) {
                    using T = std::remove_cv_t<std::remove_pointer_t<decltype(input)>>;
                    output = std::make_unique<T[]>(count);
                    std::copy_n(input, count, output.get());
                }
            };
            array(result->_hosts, source.Hosts, source.HostCount);
            array(result->_commands, source.Commands, source.CommandCount);
            array(result->_dependencies, source.Dependencies, source.DependencyCount);
            array(result->_exports, source.Exports, source.ExportCount);
            array(result->_points, source.Points, source.PointCount);
            array(result->_triggers, source.Triggers, source.TriggerCount);
            std::size_t textIndex = 0, refIndex = 0;
            const auto copyText = [&](TyeAbiStringView& v) {
                auto& owned = result->_strings[textIndex++];
                owned = std::make_unique<char[]>(static_cast<std::size_t>(v.Size) + 1);
                if (v.Size) std::memcpy(owned.get(), v.Data, static_cast<std::size_t>(v.Size));
                owned[v.Size] = '\0'; v.Data = owned.get();
            };
            const auto copyRefs = [&](const TyePlanPointRefV1*& data, std::uint32_t count) {
                auto& owned = result->_refs[refIndex++]; array(owned, data, count); data = owned.get();
            };
            copyText(result->_view.Name);
            for (std::uint32_t i = 0; i < source.HostCount; ++i) copyText(result->_hosts[i].Name);
            for (std::uint32_t i = 0; i < source.CommandCount; ++i) {
                auto& c = result->_commands[i];
                copyText(c.Name); copyRefs(c.Before, c.BeforeCount); copyRefs(c.After, c.AfterCount);
            }
            for (std::uint32_t i = 0; i < source.ExportCount; ++i) copyText(result->_exports[i].Name);
            for (std::uint32_t i = 0; i < source.PointCount; ++i) {
                auto& p = result->_points[i];
                copyText(p.Name); copyRefs(p.Before, p.BeforeCount); copyRefs(p.After, p.AfterCount);
            }
            for (std::uint32_t i = 0; i < source.TriggerCount; ++i) {
                auto& t = result->_triggers[i];
                auto& targets = result->_targets[i]; array(targets, t.Targets, t.TargetCount); t.Targets = targets.get();
            }
            result->_view.Hosts = result->_hosts.get(); result->_view.Commands = result->_commands.get();
            result->_view.Dependencies = result->_dependencies.get(); result->_view.Exports = result->_exports.get();
            result->_view.Points = result->_points.get(); result->_view.Triggers = result->_triggers.get();
            return Output::Success(std::move(result));
        } catch (...) {
            return Output::Failure("module.c_system_plan_allocation_failed", "Host source capture failed without publication.");
        }
    }

    [[nodiscard]] const View& Values() const noexcept { return _view; }
    [[nodiscard]] const RegisteredCommandType& Registration(
        std::size_t index) const noexcept { return _registrations[index]; }
    [[nodiscard]] const std::shared_ptr<ModulePlanReservation>& Reservation() const noexcept { return _reservation; }
    [[nodiscard]] std::shared_ptr<const void> BindingInstance(std::size_t index)const{return index<_bindingInstances.size()?_bindingInstances[index]:std::shared_ptr<const void>{};}
private:
    OwnedSourceSnapshot() = default;
    // Storage and object die before their reservation and module code lease.
    std::shared_ptr<const void> _code;
    std::shared_ptr<ModulePlanReservation> _reservation;
    std::shared_ptr<void> _object;
    std::unique_ptr<std::unique_ptr<char[]>[]> _strings;
    std::unique_ptr<std::unique_ptr<TyePlanPointRefV1[]>[]> _refs;
    std::unique_ptr<std::unique_ptr<TyePlanTargetV1[]>[]> _targets;
    std::unique_ptr<TyePlanHostV1[]> _hosts;
    std::unique_ptr<Command[]> _commands;
    std::unique_ptr<TyePlanDependencyV1[]> _dependencies;
    std::unique_ptr<TyePlanExportV1[]> _exports;
    std::unique_ptr<TyePlanPointV1[]> _points;
    std::unique_ptr<TyePlanTriggerV1[]> _triggers;
    std::vector<RegisteredCommandType> _registrations;
    std::vector<std::shared_ptr<const void>> _bindingInstances;
    View _view{};
};

} // namespace tye
#endif

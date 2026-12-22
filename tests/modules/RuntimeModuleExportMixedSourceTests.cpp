#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
using namespace tye;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct WorkerControl final {
    WorkerControl()
        : Host("Mixed.Worker", ModuleGenerationOwner{{1, 1}, 1}) {}
    ISystemHost& GetSystemHost() noexcept { return Host; }
    WorldCommandSystemHost Host;
};

struct MainControl final {
    static constexpr std::uint64_t ExecutionLocationRole =
        MakeTypeId("tye.location.process_main");
    MainControl()
        : Host("Mixed.Main", ModuleGenerationOwner{{1, 1}, 1}) {}
    ISystemHost& GetSystemHost() noexcept { return Host; }
    WorldCommandSystemHost Host;
};

struct ReboundCommand final {
    std::weak_ptr<int>* Observed;
    std::shared_ptr<int> Marker;

    std::shared_ptr<ReboundCommand> PrepareBindingInstance() const {
        auto marker = std::make_shared<int>(7);
        *Observed = marker;
        return std::make_shared<ReboundCommand>(ReboundCommand{Observed, std::move(marker)});
    }
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};

void CheckReleasedBindingInstance() {
    std::weak_ptr<int> observed;
    WorldCommandSystemHost host("Mixed.Binding", ModuleGenerationOwner{{2, 1}, 1});
    auto update = host.BeginUpdate();
    const auto command = update.Bind<ReboundCommand>(CommandSpec{.Name = "Mixed.Binding"}, &observed);
    Check(command && update.Commit(), "Could not prepare an SDK Command");
    abi::CAbiCppSystemHostBridge bridge;
    TyeObjectPlanSourceV1 source{};
    TyeAbiModuleError error{};
    Check(bridge.Export(host, source, &error), "Could not export an SDK Source");
    TyePlanViewV1 plan{};
    Check(source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH,
        &plan, sizeof(plan), &error) && plan.CommandCount == 1, "Could not capture the SDK Source");
    TyePlanBindInstancesViewV1 bindings{};
    Check(source.Snapshot(source.Header.Context, TYE_PLAN_BIND_INSTANCES_SNAPSHOT_VERSION,
        TYE_PLAN_BIND_INSTANCES_VIEW_HASH, reinterpret_cast<TyePlanViewV1*>(&bindings),
        sizeof(bindings), &error) && bindings.Count == 1, "SDK did not expose its binding instance");
    const auto entry = bindings.Entries[0];
    void* lease = nullptr;
    const void* instance = nullptr;
    Check(entry.Acquire(entry.Context, &lease, &instance, &error) && instance,
        "Host could not retain the callback instance");
    source.ReleaseSnapshot(source.Header.Context, &plan);
    Check(!observed.expired(), "The SDK dropped a callback with a live plan lease");
    entry.Release(lease);
    Check(observed.expired(), "The Source history kept an already-retired Command alive");
}

void Run() {
    CheckReleasedBindingInstance();
    constexpr std::array<abi::ModuleDependencyDescriptor, 0> dependencies{};
    constexpr std::array<abi::StringView, 0> services{};
    constexpr std::array<abi::DataTypeDescriptor, 0> dataTypes{};
    const std::array controls{
        abi::MakeControlDescriptor<WorkerControl>(
            MakeTypeId("tye.test.mixed.worker"), {"Mixed Worker", 12},
            0x759afbdab510c143ull),
        abi::MakeControlDescriptor<MainControl>(
            MakeTypeId("tye.test.mixed.main"), {"Mixed Main", 10},
            0x5c201376b489def1ull),
    };
    constexpr std::array<abi::LauncherDescriptor, 0> launchers{};
    constexpr std::array<abi::ResourceLoaderDescriptor, 0> loaders{};
    constexpr std::array<abi::CapabilityDescriptor, 0> capabilities{};
    constexpr TyeLocationSourceDeclarationV1 location{
        sizeof(TyeLocationSourceDeclarationV1), 1,
        TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
        1, sizeof(TyeLocationPlanSourceV1),
        TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1),
        1024, 8192, 4, 32,
    };
    auto descriptor = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"tye.test.mixed.source", 21}, {"Mixed Source", 12},
        {"1.0.0", 5}, dependencies, services, dataTypes, controls,
        launchers, loaders, capabilities);
    descriptor.LocationSourceDeclaration = &location;
    abi::RuntimeModuleCExportState exported(descriptor);
    Check(exported.ProtocolCount() == 3,
          "Mixed module did not export metadata, Plan, and Location protocols");

    const TyeObjectPlanProtocolV1* ordinary = nullptr;
    const TyeLocationRequirementsV1* placement = nullptr;
    for (std::uint32_t index = 0; index < exported.ProtocolCount(); ++index) {
        const auto& entry = exported.Protocols()[index];
        if (entry.InterfaceId == TYE_MODULE_PLAN_ID)
            ordinary = static_cast<const TyeObjectPlanProtocolV1*>(entry.Table);
        if (entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID)
            placement = static_cast<const TyeLocationRequirementsV1*>(entry.Table);
    }
    Check(ordinary && ordinary->Declaration && placement &&
              placement->Declaration,
          "Mixed module omitted one Source declaration");
    Check(ordinary->Declaration->MinSourceSnapshotBytes == 1024 &&
              ordinary->Declaration->MinGenerationPlanBytes == 8192 &&
              ordinary->Declaration->MinSourceRecords == 4 &&
              ordinary->Declaration->MinGenerationRecords == 32,
          "SDK emitted a zero or unexpected ordinary Plan floor");
    std::uint64_t floorBytes = 0;
    std::uint32_t floorRecords = 0;
    Check(TyeLocationGenerationFloorV1(ordinary->Declaration,
                                       placement->Declaration,
                                       &floorBytes, &floorRecords) &&
              floorBytes == 16384 && floorRecords == 64,
          "Checked mixed-generation floor did not include both Sources");
    auto overflow = *ordinary->Declaration;
    overflow.MinGenerationPlanBytes = UINT64_MAX;
    Check(!TyeLocationGenerationFloorV1(&overflow, placement->Declaration,
                                        &floorBytes, &floorRecords),
          "Mixed-generation floor arithmetic accepted overflow");

    TyeModuleRootV15 root{};
    root.StructSize = sizeof(root);
    root.AbiVersion = TYE_MODULE_ROOT_VERSION;
    root.ContractHash = TYE_MODULE_ROOT_HASH;
    root.Protocols = exported.Protocols();
    root.ProtocolCount = exported.ProtocolCount();
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Check(static_cast<bool>(budget), "Could not create Host budget ledger");
    const ModuleGenerationOwner owner{{3, 4}, 7};
    auto admitted = service::PreflightModuleSources(root, *budget.Value(), owner);
    Check(static_cast<bool>(admitted), "Host rejected a valid SDK mixed Source");
    Check(admitted.Value().GenerationFloorBytes == 16384 &&
              admitted.Value().GenerationFloorRecords == 64,
          "Host preflight lost the aggregate Source reservation");
    const auto selectionFor = [&](TypeId type) {
        const auto& selections = admitted.Value().Selections;
        return std::find_if(selections.begin(), selections.end(),
                            [&](const auto& value) {
                                return value.Kind == TYE_PLAN_OBJECT_CONTROL &&
                                       value.Id == type;
                            });
    };
    const auto worker = selectionFor(controls[0].Type);
    const auto main = selectionFor(controls[1].Type);
    Check(admitted.Value().Selections.size() == 2 &&
              worker != admitted.Value().Selections.end() &&
              main != admitted.Value().Selections.end() &&
              worker->Source == TYE_LOCATION_SOURCE_PLAN1 &&
              main->Source == TYE_LOCATION_SOURCE_PLACEMENT1,
          "Host preflight lost one mixed Source selection");

    auto ordinaryOnly = descriptor;
    ordinaryOnly.Controls = controls.data();
    ordinaryOnly.ControlCount = 1;
    ordinaryOnly.LocationSourceDeclaration = nullptr;
    abi::RuntimeModuleCExportState legacy(ordinaryOnly);
    Check(legacy.ProtocolCount() == 2,
          "Ordinary-only Source protocol count changed");
    for (std::uint32_t index = 0; index < legacy.ProtocolCount(); ++index) {
        const auto& entry = legacy.Protocols()[index];
        if (entry.InterfaceId != TYE_MODULE_PLAN_ID) continue;
        const auto* plan = static_cast<const TyeObjectPlanProtocolV1*>(entry.Table);
        Check(plan->Declaration->MinGenerationPlanBytes == 0 &&
                  plan->Declaration->MinGenerationRecords == 0,
              "Ordinary-only Source declaration changed");
    }
}
}  // namespace

int main() {
    try {
        Run();
        std::puts("runtime_module_export_mixed_source: Host preflight and floor passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "runtime_module_export_mixed_source: %s\n", error.what());
        return 1;
    }
}

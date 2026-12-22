#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <iostream>
#include <stdexcept>
using namespace tye;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (0)
namespace {
unsigned OldCalls, NewCalls;
std::uint32_t TYE_ABI_CALL Old(void*, TyeObjectPlanSourceV1*, TyeAbiModuleError*) { ++OldCalls; return 0; }
std::uint32_t TYE_ABI_CALL New(void*, TyeLocationPlanSourceV1*, TyeAbiModuleError*) { ++NewCalls; return 0; }
struct ExplicitCpu {
    std::uint32_t GetLocationPlanSourceCAbi(TyeLocationPlanSourceV1&, TyeAbiModuleError*) noexcept { return 0; }
};
struct LocatedNone { static constexpr std::uint64_t ExecutionLocationRole = 7; };
struct ExplicitLauncherOnly {
    explicit ExplicitLauncherOnly(const abi::ObjectHostContext&) {}
    std::uint32_t GetLocationPlanSourceCAbi(TyeLocationPlanSourceV1&, TyeAbiModuleError*) noexcept { return 0; }
};
constexpr auto ExplicitLauncherDescriptor = abi::MakeLauncherDescriptor<ExplicitLauncherOnly>(3, 3, 8, {}, 1, 1, 9, 10);
static_assert(ExplicitLauncherDescriptor.PlanRole == TYE_PLAN_ROLE_PLAN);
static_assert(ExplicitLauncherDescriptor.GetLocationPlanSource != nullptr && ExplicitLauncherDescriptor.GetPlanSource == nullptr);
static_assert(abi::MakeControlDescriptor<ExplicitCpu>(3, {}, 3).GetLocationPlanSource != nullptr);
static_assert(abi::MakeControlDescriptor<ExplicitCpu>(3, {}, 3).ExecutionLocationRole == 0);
static_assert(abi::MakeControlDescriptor<LocatedNone>(4, {}, 4).PlanRole == TYE_PLAN_ROLE_NONE);
void LauncherSelection(const TyeLocationSourceDeclarationV1& declaration) {
    // Author component evidence only: no Host admission or fake runtime object.
    abi::LauncherDescriptor launchers[2]{};
    launchers[0].Launcher = 3; launchers[0].GetLocationPlanSource = New;
    launchers[0].GetPlanSource = Old; launchers[0].ExecutionLocationRole = 7;
    launchers[1].Launcher = 4; launchers[1].GetPlanSource = Old;
    abi::ControlDescriptor paired{}; paired.Type = 3;
    for (unsigned count : {1u, 2u}) {
        abi::RuntimeModuleDescriptor descriptor{}; descriptor.StructSize = sizeof(descriptor);
        descriptor.Controls = &paired; descriptor.ControlCount = 1;
        descriptor.Launchers = launchers; descriptor.LauncherCount = count;
        descriptor.LocationSourceDeclaration = &declaration;
        abi::RuntimeModuleCExportState state(descriptor);
        CHECK(state.ProtocolCount() == count + 1);
        const TyeLocationRequirementsV1* location = nullptr;
        const TyeObjectPlanProtocolV1* old = nullptr;
        for (unsigned i = 0; i < state.ProtocolCount(); ++i) {
            const auto& entry = state.Protocols()[i];
            if (entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) location = static_cast<const TyeLocationRequirementsV1*>(entry.Table);
            if (entry.InterfaceId == TYE_MODULE_PLAN_ID) old = static_cast<const TyeObjectPlanProtocolV1*>(entry.Table);
        }
        CHECK(location && location->ObjectCount == 1 && location->SourceObjectCount == 1 && bool(old) == (count == 2));
        CHECK(location->Objects[0].ObjectKind == TYE_PLAN_OBJECT_LAUNCHER && location->Objects[0].ObjectType == 3);
        CHECK(location->SourceObjects[0].ObjectKind == TYE_PLAN_OBJECT_LAUNCHER && location->SourceObjects[0].ObjectType == 3);
        std::uint32_t selected = 99;
        CHECK(TyeSelectLocationObjectSourceV1(location, old, TYE_PLAN_OBJECT_LAUNCHER, 3, TYE_PLAN_ROLE_PLAN, &selected));
        CHECK(selected == TYE_LOCATION_SOURCE_PLACEMENT1);
        if (old) {
            CHECK(TyeSelectLocationObjectSourceV1(location, old, TYE_PLAN_OBJECT_LAUNCHER, 4, TYE_PLAN_ROLE_PLAN, &selected));
            CHECK(selected == TYE_LOCATION_SOURCE_PLAN1);
        }
        int storage = 1; TyeAbiModuleError error{};
        TyeLocationPlanSourceV1 source{};
        TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(source), TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, {}};
        const auto beforeNew = NewCalls, beforeOld = OldCalls;
        for (auto kind : {TYE_PLAN_OBJECT_CONTROL, TYE_PLAN_OBJECT_SYSTEM})
            CHECK(!location->GetSource(location->Header.Context, kind, 3, &storage, &query, &source, sizeof(source), &error));
        CHECK(NewCalls == beforeNew);
        CHECK(!location->GetSource(location->Header.Context, TYE_PLAN_OBJECT_LAUNCHER, 3, &storage, &query, &source, sizeof(source), &error));
        CHECK(NewCalls == beforeNew + 1 && OldCalls == beforeOld);
        if (old) {
            TyeObjectPlanSourceV1 oldSource{};
            TyeAbiHostExtensionRequest oldQuery{sizeof(oldQuery), 1, sizeof(oldSource), TYE_ABI_HOST_SCOPE_OBJECT,
                TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, {}};
            CHECK(!old->GetSource(old->Header.Context, TYE_PLAN_OBJECT_LAUNCHER, 3, &storage, &oldQuery, &oldSource, sizeof(oldSource), &error));
            CHECK(OldCalls == beforeOld);
            CHECK(!old->GetSource(old->Header.Context, TYE_PLAN_OBJECT_LAUNCHER, 4, &storage, &oldQuery, &oldSource, sizeof(oldSource), &error));
            CHECK(OldCalls == beforeOld + 1);
        }
    }
}
}
int main() {
    try {
        TyeLocationSourceDeclarationV1 declaration{sizeof(declaration), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
            TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
            TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 256, 4096, 2, 16};
        abi::ControlDescriptor objects[3]{};
        objects[0].Type = 3; objects[0].PlanRole = TYE_PLAN_ROLE_PLAN;
        objects[0].GetLocationPlanSource = New; objects[0].GetPlanSource = Old;
        objects[1].Type = 4; objects[1].ExecutionLocationRole = 7;
        objects[2].Type = 5; objects[2].PlanRole = TYE_PLAN_ROLE_PLAN; objects[2].GetPlanSource = Old;
        for (unsigned count : {2u, 3u}) {
            abi::RuntimeModuleDescriptor descriptor{}; descriptor.StructSize = sizeof(descriptor);
            descriptor.Controls = objects; descriptor.ControlCount = count;
            descriptor.LocationSourceDeclaration = &declaration;
            abi::RuntimeModuleCExportState state(descriptor);
            CHECK(state.ProtocolCount() == count);
            const TyeLocationRequirementsV1* location = nullptr;
            const TyeObjectPlanProtocolV1* old = nullptr;
            for (unsigned i = 0; i < state.ProtocolCount(); ++i) {
                const auto& e = state.Protocols()[i];
                if (e.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) location = static_cast<const TyeLocationRequirementsV1*>(e.Table);
                if (e.InterfaceId == TYE_MODULE_PLAN_ID) old = static_cast<const TyeObjectPlanProtocolV1*>(e.Table);
            }
            CHECK(location && location->ObjectCount == 1 && location->SourceObjectCount == 1);
            CHECK(location->Objects[0].ObjectType == 4 && location->SourceObjects[0].ObjectType == 3);
            CHECK(bool(old) == (count == 3));
            std::uint32_t selected = 99;
            CHECK(TyeSelectLocationObjectSourceV1(location, old, TYE_PLAN_OBJECT_CONTROL, 3, TYE_PLAN_ROLE_PLAN, &selected));
            CHECK(selected == TYE_LOCATION_SOURCE_PLACEMENT1);
            CHECK(TyeSelectLocationObjectSourceV1(location, old, TYE_PLAN_OBJECT_CONTROL, 4, TYE_PLAN_ROLE_NONE, &selected));
            CHECK(selected == TYE_LOCATION_SOURCE_NONE);
            int object = 1; TyeAbiModuleError error{};
            if (old) {
                TyeObjectPlanSourceV1 out{};
                TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(out), TYE_ABI_HOST_SCOPE_OBJECT,
                    TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, {}};
                CHECK(!old->GetSource(old->Header.Context, TYE_PLAN_OBJECT_CONTROL, 3, &object, &query, &out, sizeof(out), &error));
                CHECK(!OldCalls);
            }
            TyeLocationPlanSourceV1 out{};
            TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(out), TYE_ABI_HOST_SCOPE_OBJECT,
                TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, {}};
            const auto before = NewCalls;
            CHECK(!location->GetSource(location->Header.Context, TYE_PLAN_OBJECT_CONTROL, 4, &object, &query, &out, sizeof(out), &error));
            CHECK(NewCalls == before);
            CHECK(!location->GetSource(location->Header.Context, TYE_PLAN_OBJECT_CONTROL, 3, &object, &query, &out, sizeof(out), &error));
            CHECK(NewCalls == before + 1 && !OldCalls);
        }
        abi::RuntimeModuleDescriptor none{}; none.StructSize = sizeof(none);
        none.Controls = &objects[1]; none.ControlCount = 1;
        abi::RuntimeModuleCExportState state(none); CHECK(state.ProtocolCount() == 2);
        none.Controls = objects; none.ControlCount = 1;
        bool rejected = false;
        try { abi::RuntimeModuleCExportState invalid(none); } catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        LauncherSelection(declaration);
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

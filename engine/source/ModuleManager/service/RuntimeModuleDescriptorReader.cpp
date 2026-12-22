#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace tye::service {
namespace {

Result<std::string> CopyString(
    abi::StringView view,
    std::string_view label,
    bool allowEmpty = false) {
    if (view.Data == nullptr && view.Size != 0) {
        return Result<std::string>::Failure(
            "runtime_module.invalid_string_view",
            std::string(label) + " has a size but no data pointer.");
    }
    if (!allowEmpty && view.Size == 0) {
        return Result<std::string>::Failure(
            "runtime_module.empty_string",
            std::string(label) + " cannot be empty.");
    }
    return Result<std::string>::Success(
        view.Size == 0 ? std::string{} : std::string(view.Data, view.Size));
}

template <typename T>
Result<void> ValidateArray(
    const T* pointer,
    std::uint32_t count,
    std::string_view label) {
    if ((count == 0) != (pointer == nullptr)) {
        return Result<void>::Failure(
            "runtime_module.invalid_array",
            std::string(label) +
                " must use a null pointer exactly when its count is zero.");
    }
    return Result<void>::Success();
}

Result<ModuleKind> ConvertKind(abi::RuntimeModuleKind kind) {
    switch (kind) {
        case abi::RuntimeModuleKind::Core:
            return Result<ModuleKind>::Success(ModuleKind::Core);
        case abi::RuntimeModuleKind::Launcher:
            return Result<ModuleKind>::Success(ModuleKind::Launcher);
        case abi::RuntimeModuleKind::Ordinary:
            return Result<ModuleKind>::Success(ModuleKind::Ordinary);
    }
    return Result<ModuleKind>::Failure(
        "runtime_module.invalid_kind",
        "The runtime module returned an unknown module kind.");
}

template <typename Registration, typename IdGetter>
Result<void> EnsureUniqueIds(
    const std::vector<Registration>& registrations,
    std::string_view label,
    IdGetter&& getId) {
    std::set<TypeId> ids;
    for (const auto& registration : registrations) {
        const auto id = getId(registration);
        if (id == 0) {
            return Result<void>::Failure(
                "runtime_module.zero_registration_id",
                std::string(label) + " contains a zero id.");
        }
        if (!ids.insert(id).second) {
            return Result<void>::Failure(
                "runtime_module.duplicate_registration_id",
                std::string(label) + " contains a duplicate id.");
        }
    }
    return Result<void>::Success();
}

bool IsValidObjectScope(abi::ObjectScope value) noexcept {
    return value == abi::ObjectScope::World ||
           value == abi::ObjectScope::Static;
}

bool IsValidConstructionKind(
    abi::ObjectConstructionKind value) noexcept {
    return value == abi::ObjectConstructionKind::Default ||
           value == abi::ObjectConstructionKind::HostInjected ||
           value == abi::ObjectConstructionKind::ProjectFactory;
}

bool IsValidObjectLayout(
    std::uint32_t size,
    std::uint32_t alignment) noexcept {
    return size != 0 && alignment != 0 &&
           std::has_single_bit(alignment) && size % alignment == 0;
}

bool IsValidHostPortMultiplicity(
    abi::HostPortMultiplicity value) noexcept {
    return value == abi::HostPortMultiplicity::Single ||
           value == abi::HostPortMultiplicity::Multiple;
}

bool IsValidLauncherPolicy(
    abi::LauncherBindingPolicy value) noexcept {
    return value == abi::LauncherBindingPolicy::Required ||
           value == abi::LauncherBindingPolicy::Optional;
}

bool IsValidLauncherActivation(
    abi::LauncherActivation value) noexcept {
    return value == abi::LauncherActivation::OnDemand ||
           value == abi::LauncherActivation::AlwaysActive;
}

void AppendContractHash(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}

abi::RuntimeContractSummary ComputeContractSummary(
    const abi::RuntimeModuleDescriptor& descriptor) noexcept {
    abi::RuntimeContractSummary result;
    std::uint64_t controlHash = 1469598103934665603ull;
    for (std::uint32_t index = 0; index < descriptor.ControlCount; ++index) {
        const auto& control = descriptor.Controls[index];
        if (control.Interface == nullptr) continue;
        ++result.ExportedControlCount;
        AppendContractHash(controlHash, control.Type);
        AppendContractHash(controlHash, static_cast<std::uint8_t>(control.Scope));
        AppendContractHash(controlHash, control.AllowedAccess);
        AppendContractHash(controlHash, control.InterfaceVersion);
        AppendContractHash(controlHash, control.InterfaceSize);
        AppendContractHash(controlHash, control.ContractHash);
    }
    result.ExportedControlHash =
        result.ExportedControlCount == 0 ? 0 : controlHash;

    std::uint64_t systemHash = 1469598103934665603ull;
    for (std::uint32_t index = 0; index < descriptor.SystemCount; ++index) {
        const auto& system = descriptor.Systems[index];
        ++result.ExportedSystemCount;
        AppendContractHash(systemHash, system.Type);
        AppendContractHash(systemHash, system.ContractHash);
        AppendContractHash(systemHash, system.Size);
        AppendContractHash(systemHash, system.Alignment);
    }
    result.ExportedSystemHash =
        result.ExportedSystemCount == 0 ? 0 : systemHash;

    std::uint64_t portHash = 1469598103934665603ull;
    for (std::uint32_t index = 0; index < descriptor.HostPortCount; ++index) {
        const auto& port = descriptor.HostPorts[index];
        ++result.ExportedHostPortCount;
        AppendContractHash(portHash, port.Port);
        AppendContractHash(portHash, port.ProviderObject);
        AppendContractHash(portHash, static_cast<std::uint8_t>(port.Scope));
        AppendContractHash(portHash, static_cast<std::uint8_t>(port.Multiplicity));
        AppendContractHash(portHash, port.ContractVersion);
        AppendContractHash(portHash, port.CommandFormatVersion);
        AppendContractHash(portHash, port.ContractHash);
        AppendContractHash(portHash, port.CommandFormatHash);
    }
    result.ExportedHostPortHash =
        result.ExportedHostPortCount == 0 ? 0 : portHash;

    std::uint64_t requiredHash = 1469598103934665603ull;
    for (std::uint32_t index = 0;
         index < descriptor.RequiredHostPortCount;
         ++index) {
        const auto& port = descriptor.RequiredHostPorts[index];
        ++result.RequiredHostPortCount;
        AppendContractHash(requiredHash, port.Port);
        AppendContractHash(requiredHash, port.ConsumerObject);
        AppendContractHash(requiredHash, static_cast<std::uint8_t>(port.Scope));
        AppendContractHash(requiredHash, static_cast<std::uint8_t>(port.Policy));
        AppendContractHash(requiredHash, port.ContractVersion);
        AppendContractHash(requiredHash, port.CommandFormatVersion);
        AppendContractHash(requiredHash, port.ContractHash);
        AppendContractHash(requiredHash, port.CommandFormatHash);
    }
    result.RequiredHostPortHash =
        result.RequiredHostPortCount == 0 ? 0 : requiredHash;

    std::uint64_t launcherHash = 1469598103934665603ull;
    for (std::uint32_t index = 0; index < descriptor.LauncherCount; ++index) {
        const auto& launcher = descriptor.Launchers[index];
        ++result.LauncherPairingCount;
        AppendContractHash(launcherHash, launcher.Launcher);
        AppendContractHash(launcherHash, launcher.Control);
        AppendContractHash(launcherHash, launcher.DescriptorVersion);
        AppendContractHash(launcherHash, launcher.BindingContractVersion);
        AppendContractHash(launcherHash, launcher.DescriptorHash);
        AppendContractHash(launcherHash, launcher.BindingContractHash);
        AppendContractHash(launcherHash, launcher.RequiredPort);
        AppendContractHash(
            launcherHash, static_cast<std::uint8_t>(launcher.Execution));
        AppendContractHash(
            launcherHash, static_cast<std::uint8_t>(launcher.Activation));
    }
    result.LauncherPairingHash =
        result.LauncherPairingCount == 0 ? 0 : launcherHash;
    return result;
}

bool ContractSummariesEqual(
    const abi::RuntimeContractSummary& left,
    const abi::RuntimeContractSummary& right) noexcept {
    return left.ExportedControlCount == right.ExportedControlCount &&
           left.ExportedSystemCount == right.ExportedSystemCount &&
           left.ExportedHostPortCount == right.ExportedHostPortCount &&
           left.RequiredHostPortCount == right.RequiredHostPortCount &&
           left.LauncherPairingCount == right.LauncherPairingCount &&
           left.Reserved == 0 && right.Reserved == 0 &&
           left.ExportedControlHash == right.ExportedControlHash &&
           left.ExportedSystemHash == right.ExportedSystemHash &&
           left.ExportedHostPortHash == right.ExportedHostPortHash &&
           left.RequiredHostPortHash == right.RequiredHostPortHash &&
           left.LauncherPairingHash == right.LauncherPairingHash;
}

template <std::size_t N>
bool AllZero(const std::uint64_t (&values)[N]) noexcept {
    return std::all_of(
        std::begin(values), std::end(values),
        [](std::uint64_t value) { return value == 0; });
}

Result<abi::StringView> ConvertCStringView(
    TyeAbiStringView value,
    std::string_view label) {
    if (value.Size > std::numeric_limits<std::size_t>::max()) {
        return Result<abi::StringView>::Failure(
            "runtime_module.string_too_large",
            std::string(label) + " exceeds the Host addressable size.");
    }
    return Result<abi::StringView>::Success(abi::StringView{
        value.Data, static_cast<std::size_t>(value.Size)});
}

}  // namespace

Result<ModuleSourcePreflight> PreflightModuleSources(
    const TyeModuleRootV15& root, BudgetLedger& ledger, ModuleGenerationOwner owner) {
    const auto fail = [](const char* code, const char* message) {
        return Result<ModuleSourcePreflight>::Failure(code, message);
    };
    const auto& policy = ledger.Config();
    if (!owner.IsValid() || !TyeValidateModuleRootV15(&root) || !root.Protocols ||
        !root.ProtocolCount || root.ProtocolCount > policy.ModuleProtocolRecords)
        return fail("module.source_directory_invalid", "Source preflight requires a bounded directory and exact generation owner.");
    // Reserve traversal/copy scratch before allocating the filtered directory.
    const BudgetScopeOwner metadataOwner{MakeTypeId("tye.module.metadata"),
        (std::uint64_t(owner.Module.Generation) << 32u) | owner.Module.Index, owner.CodeGeneration};
    auto scratch = ledger.Reserve({BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Known, std::uint64_t(root.ProtocolCount) * sizeof(TyeModuleProtocolEntryV1), 0, metadataOwner});
    if (!scratch) return fail(scratch.GetError().Code().data(), scratch.GetError().Message().data());
    try {
        std::vector<TyeModuleProtocolEntryV1> original;
        original.reserve(root.ProtocolCount);
        const TyeModuleProtocolEntryV1* locationEntry = nullptr;
        for (std::uint32_t i = 0; i < root.ProtocolCount; ++i) {
            const auto& entry = root.Protocols[i];
            if (entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) {
                if (locationEntry) return fail("module.source_directory_invalid", "Duplicate location requirements.");
                locationEntry = &entry;
            } else original.push_back(entry);
        }
        auto ordinaryRoot = root;
        ordinaryRoot.Protocols = original.data();
        ordinaryRoot.ProtocolCount = static_cast<std::uint32_t>(original.size());
        TyeModuleProtocolSelectionV1 selected{};
        if (!TyeSelectModuleProtocolsV1(&ordinaryRoot, policy.ModuleProtocolRecords, &selected))
            return fail("module.source_directory_invalid", "Source preflight rejected the original protocol directory.");
        const auto& metadata = *selected.Metadata->Descriptor;
        auto measured = MeasureRuntimeModuleMetadata(metadata, policy.ModuleMetadataBytes, policy.ModuleMetadataRecords);
        if (!measured) return fail(measured.GetError().Code().data(), measured.GetError().Message().data());
        const TyeLocationRequirementsV1* location = nullptr;
        if (locationEntry) {
            const auto& e = *locationEntry;
            // Check table shape before inspecting its counts or any pointed data.
            if (e.StructSize != sizeof(e) || e.Flags != TYE_PROTOCOL_REQUIRED || e.Reserved ||
                e.ContractHash != TYE_LOCATION_REQUIREMENTS_HASH || e.InterfaceVersion != 1 ||
                e.MinimumPrefixSize != sizeof(TyeLocationRequirementsV1) ||
                e.TableBytes != sizeof(TyeLocationRequirementsV1) || !e.Table ||
                e.Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD || e.Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION)
                return fail("module.location_requirements_invalid", "Location directory entry is incompatible.");
            location = static_cast<const TyeLocationRequirementsV1*>(e.Table);
            if (location->ObjectCount > policy.ModuleMetadataRecords ||
                location->SourceObjectCount > policy.ModuleMetadataRecords - location->ObjectCount)
                return fail("module.metadata_capacity", "Location declaration record limit exceeded.");
        }
        std::size_t identityBytes = 0;
        if (!TyeModuleDeclarationScratchBytesV2(&metadata, root.ProtocolCount, &identityBytes))
            return fail("module.metadata_capacity", "Declaration index overflows.");
        const std::uint64_t objectCount = std::uint64_t(metadata.ControlCount) + metadata.SystemCount + metadata.LauncherCount;
        const std::uint64_t locationBytes = location ?
            std::uint64_t(location->ObjectCount) * sizeof(TyeLocationObjectRuleV1) +
            std::uint64_t(location->SourceObjectCount) * sizeof(TyeLocationSourceObjectV1) : 0;
        std::uint64_t copyBytes = measured.Value();
        for (const auto bytes : {std::uint64_t(identityBytes), locationBytes, locationBytes,
            objectCount * sizeof(ModuleSourcePreflight::Selection),
            std::uint64_t(sizeof(ModuleSourcePreflight) + sizeof(ModulePlanBudgetState))}) {
            if (bytes > policy.ModuleMetadataBytes || copyBytes > policy.ModuleMetadataBytes - bytes)
                return fail("module.metadata_capacity", "Source metadata copy exceeds Host policy.");
            copyBytes += bytes;
        }
        auto reserved = ledger.Reserve({BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, copyBytes, 2, metadataOwner});
        if (!reserved) return fail(reserved.GetError().Code().data(), reserved.GetError().Message().data());
        if (location && !TyeValidateLocationRequirementsEntryV1(locationEntry, &metadata, policy.ModuleMetadataRecords))
            return fail("module.location_requirements_invalid", "Location declaration identity or object selection is invalid.");
        ModuleSourcePreflight proof;
        proof.Owner = owner;
        proof.MetadataReservation = std::move(reserved).Value();
        std::vector<std::uint32_t> identityScratch(identityBytes / sizeof(std::uint32_t));
        if (!TyeComputeModuleDeclarationV2(&metadata, root.Protocols, root.ProtocolCount,
                selected.Plan ? selected.Plan->Declaration : nullptr, identityScratch.data(), identityBytes,
                &proof.DeclarationIdentity) || proof.DeclarationIdentity != metadata.DeclarationHash ||
            TyeComputeModulePlanInputV2(proof.DeclarationIdentity) != metadata.PlanInputFingerprint)
            return fail("module.declaration_identity_mismatch", "Original canonicalV2 identity does not match.");
        if (location) {
            proof.PlacementIdentity = location->DeclarationFingerprint;
            if (location->Declaration) proof.SourceDeclaration = *location->Declaration;
            if (location->ObjectCount) proof.Objects.assign(location->Objects, location->Objects + location->ObjectCount);
            if (location->SourceObjectCount) proof.SourceObjects.assign(location->SourceObjects, location->SourceObjects + location->SourceObjectCount);
        }
        proof.Selections.reserve(objectCount);
        const auto select = [&](std::uint32_t kind, std::uint64_t id, std::uint32_t role) {
            std::uint32_t choice = TYE_LOCATION_SOURCE_NONE;
            if ((kind != TYE_PLAN_OBJECT_CONTROL && role != TYE_PLAN_ROLE_PLAN) ||
                !TyeSelectLocationObjectSourceV1(location, selected.Plan, kind, id, role, &choice)) return false;
            if (choice == TYE_LOCATION_SOURCE_PLAN1) {
                const auto entry = std::find_if(original.begin(), original.end(), [](const auto& e) {
                    return e.InterfaceId == TYE_MODULE_PLAN_ID;
                });
                if (entry == original.end() || entry->Flags != TYE_PROTOCOL_REQUIRED) return false;
            }
            proof.Selections.push_back({kind, id, choice});
            return true;
        };
        for (std::uint32_t i = 0; i < metadata.ControlCount; ++i)
            if (!select(TYE_PLAN_OBJECT_CONTROL, metadata.Controls[i].Type, metadata.Controls[i].PlanRole))
                return fail("module.source_selection_invalid", "Control has no unique declared Source.");
        for (std::uint32_t i = 0; i < metadata.SystemCount; ++i)
            if (!select(TYE_PLAN_OBJECT_SYSTEM, metadata.Systems[i].Type, metadata.Systems[i].PlanRole))
                return fail("module.source_selection_invalid", "System has no unique declared Source.");
        for (std::uint32_t i = 0; i < metadata.LauncherCount; ++i)
            if (!select(TYE_PLAN_OBJECT_LAUNCHER, metadata.Launchers[i].Launcher, metadata.Launchers[i].PlanRole))
                return fail("module.source_selection_invalid", "Launcher has no unique declared Source.");
        std::sort(proof.Selections.begin(), proof.Selections.end(), [](const auto& a, const auto& b) {
            return std::pair{a.Kind, a.Id} < std::pair{b.Kind, b.Id};
        });
        for (std::size_t i = 1; i < proof.Selections.size(); ++i)
            if (proof.Selections[i-1].Kind == proof.Selections[i].Kind && proof.Selections[i-1].Id == proof.Selections[i].Id)
                return fail("module.source_selection_invalid", "Duplicate object identity.");
        const auto* oldDeclaration = selected.Plan ? selected.Plan->Declaration : nullptr;
        const auto* newDeclaration = location ? location->Declaration : nullptr;
        if (!TyeLocationGenerationFloorV1(oldDeclaration, newDeclaration,
                &proof.GenerationFloorBytes, &proof.GenerationFloorRecords))
            return fail("module.source_floor_invalid", "Source generation floor is invalid or overflows.");
        if (proof.GenerationFloorBytes > policy.PlanGenerationBytes ||
            proof.GenerationFloorRecords > policy.PlanGenerationRecords ||
            (oldDeclaration && (oldDeclaration->MinSourceSnapshotBytes > policy.PlanSourceBytes ||
                oldDeclaration->MinSourceRecords > policy.PlanSourceRecords)) ||
            (newDeclaration && (newDeclaration->MinSourceSnapshotBytes > policy.PlanSourceBytes ||
                newDeclaration->MinSourceRecords > policy.PlanSourceRecords)))
            return fail("module.plan_minimum_unsupported", "Aggregate Source floor exceeds Host policy.");
        proof.Budget = std::make_shared<ModulePlanBudgetState>();
        proof.Budget->Ledger = &ledger;
        proof.Budget->Policy = policy;
        proof.Budget->Owner = {MakeTypeId("tye.module.plan"), metadataOwner.Primary, owner.CodeGeneration};
        if (proof.GenerationFloorBytes) {
            auto floor = ledger.Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
                BudgetValueKind::Known, proof.GenerationFloorBytes, ModulePlanStorageEstimateVersion, proof.Budget->Owner});
            if (!floor) return fail(floor.GetError().Code().data(), floor.GetError().Message().data());
            proof.GenerationFloorReservation = std::move(floor).Value();
        }
        // Both reservations stay provisional. No graph exists yet and no
        // per-snapshot reservation may charge this floor a second time.
        return Result<ModuleSourcePreflight>::Success(std::move(proof));
    } catch (...) {
        return fail("module.source_preflight_allocation_failed", "Source declaration preparation failed without admission.");
    }
}

Result<std::uint64_t> MeasureRuntimeModuleMetadata(
    const TyeRuntimeMetadataV2& descriptor,
    std::uint64_t maximumBytes, std::uint32_t maximumRecords) {
    std::uint64_t bytes = 0, records = 0;
    const auto reject = [] { return Result<std::uint64_t>::Failure(
        "module.metadata_capacity", "Module metadata exceeds the Host byte/record policy or has an invalid shape."); };
    const auto add = [&](std::uint64_t amount) {
        if (amount > maximumBytes - bytes) return false;
        bytes += amount;
        return true;
    };
    const auto array = [&](const auto* pointer, std::uint32_t count) {
        if ((pointer == nullptr) != (count == 0) || count > maximumRecords - records) return false;
        records += count;
        return add(static_cast<std::uint64_t>(count) * sizeof(*pointer));
    };
    const auto text = [&](TyeAbiStringView value) {
        return (!value.Size || value.Data) && add(value.Size);
    };
    if (descriptor.StructSize != sizeof(descriptor) || descriptor.InterfaceVersion != TYE_MODULE_METADATA_VERSION ||
        descriptor.ContractHash != TYE_RUNTIME_METADATA_HASH || !add(sizeof(descriptor)) ||
        !array(descriptor.Dependencies, descriptor.DependencyCount) ||
        !array(descriptor.HostServices, descriptor.HostServiceCount) ||
        !array(descriptor.DataTypes, descriptor.DataTypeCount) ||
        !array(descriptor.Controls, descriptor.ControlCount) ||
        !array(descriptor.Systems, descriptor.SystemCount) ||
        !array(descriptor.HostPorts, descriptor.HostPortCount) ||
        !array(descriptor.RequiredHostPorts, descriptor.RequiredHostPortCount) ||
        !array(descriptor.Launchers, descriptor.LauncherCount) ||
        !array(descriptor.ResourceLoaders, descriptor.ResourceLoaderCount) ||
        !array(descriptor.Capabilities, descriptor.CapabilityCount) ||
        !array(descriptor.HostRequests, descriptor.HostRequestCount) ||
        !array(descriptor.Async.RequiredFeatures, descriptor.Async.RequiredFeatureCount) ||
        !array(descriptor.Async.OptionalFeatures, descriptor.Async.OptionalFeatureCount) ||
        !text(descriptor.ModuleId) || !text(descriptor.DisplayName) || !text(descriptor.Version))
        return reject();
    for (std::uint32_t i = 0; i < descriptor.HostRequestCount; ++i)
        if (!TyeValidateHostRequestV1(&descriptor.HostRequests[i]) || !text(descriptor.HostRequests[i].Feature)) return reject();
    for (std::uint32_t i = 0; i < descriptor.DependencyCount; ++i) {
        const auto& value = descriptor.Dependencies[i];
        if (!text(value.ModuleId) || !text(value.MinInclusive) || !text(value.MaxExclusive)) return reject();
    }
    const auto strings = [&](const auto* values, std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; ++i) if (!text(values[i])) return false;
        return true;
    };
    const auto names = [&](const auto* values, std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; ++i) if (!text(values[i].Name)) return false;
        return true;
    };
    if (!strings(descriptor.HostServices, descriptor.HostServiceCount) ||
        !strings(descriptor.Async.RequiredFeatures, descriptor.Async.RequiredFeatureCount) ||
        !strings(descriptor.Async.OptionalFeatures, descriptor.Async.OptionalFeatureCount) ||
        !names(descriptor.DataTypes, descriptor.DataTypeCount) ||
        !names(descriptor.Controls, descriptor.ControlCount) ||
        !names(descriptor.Systems, descriptor.SystemCount) ||
        !names(descriptor.HostPorts, descriptor.HostPortCount) ||
        !names(descriptor.RequiredHostPorts, descriptor.RequiredHostPortCount) ||
        !names(descriptor.Launchers, descriptor.LauncherCount) ||
        !names(descriptor.ResourceLoaders, descriptor.ResourceLoaderCount) ||
        !names(descriptor.Capabilities, descriptor.CapabilityCount)) return reject();
    for (std::uint32_t i = 0; i < descriptor.DataTypeCount; ++i) {
        const auto& value = descriptor.DataTypes[i];
        if (!array(value.Fields, value.FieldCount) || !names(value.Fields, value.FieldCount)) return reject();
    }
    for (std::uint32_t i = 0; i < descriptor.CapabilityCount; ++i) {
        const auto& value = descriptor.Capabilities[i];
        if ((value.InterfaceSize && !value.Interface) || !add(value.InterfaceSize)) return reject();
    }
    /* Reserve the source volume plus bounded conversion/index/string storage.
     * The canonical-sort index is measured separately by Load (directory count
     * may exceed every metadata collection). Host requests each contribute a
     * record allowance for their copied request and immutable selected tuple;
     * descriptor volume covers the selection header/shared-owner allowance.
     * This is not allocator/RSS accounting. */
    static_assert(sizeof(abi::HostRequest) + sizeof(SelectedHostInterface) <= 512);
    static_assert(sizeof(HostContractSelection) + 64 <= sizeof(TyeRuntimeMetadataV2));
    if (bytes > (UINT64_MAX - records * 512u) / 4u) return reject();
    return Result<std::uint64_t>::Success(bytes * 4u + records * 512u);
}

static Result<ModuleDescriptorSnapshot> CopyRuntimeModuleDescriptorValues(
    const abi::RuntimeModuleDescriptor& descriptor) {
    if (descriptor.StructSize < sizeof(abi::RuntimeModuleDescriptor)) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.descriptor_too_small",
            "The runtime module descriptor is incomplete.");
    }
    auto kindResult = ConvertKind(descriptor.Kind);
    auto idResult = CopyString(descriptor.ModuleId, "ModuleId");
    auto nameResult = CopyString(descriptor.DisplayName, "DisplayName");
    auto versionResult = CopyString(descriptor.Version, "Version");
    if (!kindResult || !idResult || !nameResult || !versionResult) {
        const Error* error = nullptr;
        if (!kindResult) error = &kindResult.GetError();
        else if (!idResult) error = &idResult.GetError();
        else if (!nameResult) error = &nameResult.GetError();
        else error = &versionResult.GetError();
        return Result<ModuleDescriptorSnapshot>::Failure(
            error->Code(),
            error->Message());
    }

    for (const auto& validation : {
             ValidateArray(
                 descriptor.Dependencies,
                 descriptor.DependencyCount,
                 "Dependencies"),
             ValidateArray(
                 descriptor.HostServices,
                 descriptor.HostServiceCount,
                 "HostServices"),
             ValidateArray(
                 descriptor.DataTypes,
                 descriptor.DataTypeCount,
                 "DataTypes"),
             ValidateArray(
                 descriptor.Controls,
                 descriptor.ControlCount,
                 "Controls"),
             ValidateArray(
                 descriptor.Systems,
                 descriptor.SystemCount,
                 "Systems"),
             ValidateArray(
                 descriptor.HostPorts,
                 descriptor.HostPortCount,
                 "HostPorts"),
             ValidateArray(
                 descriptor.RequiredHostPorts,
                 descriptor.RequiredHostPortCount,
                 "RequiredHostPorts"),
             ValidateArray(
                 descriptor.Launchers,
                 descriptor.LauncherCount,
                 "Launchers"),
             ValidateArray(
                 descriptor.ResourceLoaders,
                 descriptor.ResourceLoaderCount,
                 "ResourceLoaders"),
             ValidateArray(
                 descriptor.Capabilities,
                 descriptor.CapabilityCount,
                 "Capabilities"),
             ValidateArray(
                 descriptor.Async.RequiredFeatures,
                 descriptor.Async.RequiredFeatureCount,
                 "Async.RequiredFeatures"),
             ValidateArray(
                 descriptor.Async.OptionalFeatures,
                 descriptor.Async.OptionalFeatureCount,
                 "Async.OptionalFeatures"),
         }) {
        if (!validation) {
            return Result<ModuleDescriptorSnapshot>::Failure(validation.GetError());
        }
    }
    if (descriptor.Reserved0 != 0 || descriptor.Reserved1 != 0) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.descriptor_reserved_nonzero",
            "The runtime module descriptor contains a non-zero reserved field.");
    }
    const bool asyncPresent = descriptor.AsyncPresent != 0;
    if (descriptor.ReservedManifestFingerprint != 0 || descriptor.PackageRevision == 0 ||
        (!asyncPresent && !abi::IsEmptyAsyncRequirement(descriptor.Async)) ||
        descriptor.AsyncPresent > 1 || (asyncPresent && (descriptor.Async.StructSize !=
            sizeof(abi::AsyncCapabilityDescriptor) ||
        descriptor.Async.SynchronousFallback > 1 ||
        descriptor.Async.QueueDepth != 1 ||
        descriptor.Async.MaxAdmittedTasks == 0 ||
        descriptor.Async.MaxExecutingTasks == 0 ||
        descriptor.Async.MaxNestedDepth == 0 ||
        descriptor.Async.WorkBudgetBytes == 0 ||
        descriptor.Async.ResultBudgetBytes == 0 ||
        std::any_of(
            std::begin(descriptor.Async.Reserved),
            std::end(descriptor.Async.Reserved),
            [](std::uint64_t value) { return value != 0; })))) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.async_declaration_invalid",
            "The runtime descriptor must declare the supported single-flight async QueueDepth of 1.");
    }
    const auto computedContracts = ComputeContractSummary(descriptor);
    if (!ContractSummariesEqual(descriptor.Contracts, computedContracts)) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.contract_summary_invalid",
            "The runtime descriptor contract summary does not match its registered contracts.");
    }

    ModuleDescriptorSnapshot result;
    result.Kind = kindResult.Value();
    result.Id = std::move(idResult).Value();
    result.DisplayName = std::move(nameResult).Value();
    result.Version = std::move(versionResult).Value();
    result.AsyncPresent = asyncPresent;
    result.Async.SynchronousFallback =
        descriptor.Async.SynchronousFallback != 0;
    result.Async.QueueDepth = descriptor.Async.QueueDepth;
    result.Async.MaxAdmittedTasks = descriptor.Async.MaxAdmittedTasks;
    result.Async.MaxExecutingTasks = descriptor.Async.MaxExecutingTasks;
    result.Async.MaxNestedDepth = descriptor.Async.MaxNestedDepth;
    result.Async.WorkBudgetBytes = descriptor.Async.WorkBudgetBytes;
    result.Async.ResultBudgetBytes = descriptor.Async.ResultBudgetBytes;
    result.Async.PackageRevision = descriptor.PackageRevision;
    const auto copyFeatures = [&](const abi::StringView* source,
                                  std::uint32_t count,
                                  std::vector<std::string>& target,
                                  std::string_view label) -> Result<void> {
        target.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            auto feature = CopyString(source[index], label);
            if (!feature) {
                return Result<void>::Failure(feature.GetError());
            }
            target.push_back(std::move(feature).Value());
        }
        std::sort(target.begin(), target.end());
        if (std::adjacent_find(target.begin(), target.end()) != target.end()) {
            return Result<void>::Failure(
                "runtime_module.async_feature_duplicate",
                "An async feature may be declared only once.");
        }
        return Result<void>::Success();
    };
    auto requiredFeatures = copyFeatures(
        descriptor.Async.RequiredFeatures,
        descriptor.Async.RequiredFeatureCount,
        result.Async.RequiredFeatures,
        "Async.RequiredFeature");
    auto optionalFeatures = copyFeatures(
        descriptor.Async.OptionalFeatures,
        descriptor.Async.OptionalFeatureCount,
        result.Async.OptionalFeatures,
        "Async.OptionalFeature");
    if (!requiredFeatures || !optionalFeatures ||
        std::any_of(
            result.Async.RequiredFeatures.begin(),
            result.Async.RequiredFeatures.end(),
            [&](const auto& feature) {
                return std::binary_search(
                    result.Async.OptionalFeatures.begin(),
                    result.Async.OptionalFeatures.end(), feature);
            })) {
        const auto& error = !requiredFeatures
                                ? requiredFeatures.GetError()
                                : !optionalFeatures
                                      ? optionalFeatures.GetError()
                                      : Error{
                                            "runtime_module.async_feature_overlap",
                                            "Required and optional async features must be disjoint."};
        return Result<ModuleDescriptorSnapshot>::Failure(error);
    }
    if ((descriptor.HostRequests == nullptr) != (descriptor.HostRequestCount == 0))
        return Result<ModuleDescriptorSnapshot>::Failure("module.host_requests_invalid", "Invalid Host request array.");
    for (std::uint32_t i = 0; i < descriptor.HostRequestCount; ++i) {
        const auto& row = descriptor.HostRequests[i];
        if (!TyeValidateHostRequestV1(&row) || row.Feature.Size > SIZE_MAX)
            return Result<ModuleDescriptorSnapshot>::Failure("module.host_requests_invalid", "Invalid Host request record.");
        result.Async.HostRequests.push_back(abi::HostRequest::Copy(row));
    }
    if (!abi::NormalizeHostRequests(result.Async.HostRequests, result.Async.RequiredFeatures,
            result.Async.OptionalFeatures, asyncPresent))
        return Result<ModuleDescriptorSnapshot>::Failure("module.host_requests_invalid", "Host requests do not match the declared features.");
    if (asyncPresent) {
    auto negotiated = NegotiateAsyncCapability(
        result.Async.RequiredFeatures,
        result.Async.OptionalFeatures,
        result.Async.SynchronousFallback,
        result.Async.QueueDepth,
        result.Async.MaxAdmittedTasks,
        result.Async.MaxExecutingTasks,
        result.Async.MaxNestedDepth,
        result.Async.WorkBudgetBytes,
        result.Async.ResultBudgetBytes);
    if (!negotiated) {
        return Result<ModuleDescriptorSnapshot>::Failure(negotiated.GetError());
    }
    result.Async.Grant = std::move(negotiated).Value();
    }

    result.Dependencies.reserve(descriptor.DependencyCount);
    for (std::uint32_t index = 0;
         index < descriptor.DependencyCount;
         ++index) {
        const auto& source = descriptor.Dependencies[index];
        auto id = CopyString(source.ModuleId, "Dependency.ModuleId");
        auto minimum = CopyString(
            source.MinInclusive, "Dependency.MinInclusive");
        auto maximum = CopyString(
            source.MaxExclusive, "Dependency.MaxExclusive");
        if (!id || !minimum || !maximum) {
            const auto& error = !id ? id.GetError()
                                    : !minimum ? minimum.GetError()
                                               : maximum.GetError();
            return Result<ModuleDescriptorSnapshot>::Failure(error);
        }
        result.Dependencies.push_back(ModuleDependencySnapshot{
            std::move(id).Value(),
            std::move(minimum).Value(),
            std::move(maximum).Value(),
        });
    }
    result.HostServices.reserve(descriptor.HostServiceCount);
    for (std::uint32_t index = 0;
         index < descriptor.HostServiceCount;
         ++index) {
        auto service = CopyString(
            descriptor.HostServices[index], "HostService");
        if (!service) {
            return Result<ModuleDescriptorSnapshot>::Failure(service.GetError());
        }
        result.HostServices.push_back(std::move(service).Value());
    }
    std::sort(
        result.Dependencies.begin(),
        result.Dependencies.end(),
        [](const auto& left, const auto& right) {
            return left.Id < right.Id;
        });
    if (std::adjacent_find(
            result.Dependencies.begin(),
            result.Dependencies.end(),
            [](const auto& left, const auto& right) {
                return left.Id == right.Id;
            }) != result.Dependencies.end()) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.duplicate_dependency",
            "The runtime descriptor contains a duplicate dependency id.");
    }
    std::sort(result.HostServices.begin(), result.HostServices.end());
    if (std::adjacent_find(
            result.HostServices.begin(),
            result.HostServices.end()) != result.HostServices.end()) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.duplicate_host_service",
            "The runtime descriptor contains a duplicate host service.");
    }

    result.DataTypes.reserve(descriptor.DataTypeCount);
    for (std::uint32_t index = 0; index < descriptor.DataTypeCount; ++index) {
        const auto& source = descriptor.DataTypes[index];
        auto sourceName = CopyString(source.Name, "DataType.Name");
        auto fieldsValidation = ValidateArray(
            source.Fields,
            source.FieldCount,
            "DataType.Fields");
        if (!sourceName || !fieldsValidation || source.Type == 0 ||
            source.SchemaVersion == 0 ||
            !IsValidObjectLayout(source.Size, source.Alignment) ||
            source.LayoutHash == 0) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_data_type",
                "A data type registration is incomplete.");
        }
        constexpr auto requiredFlags =
            abi::DataTypeStandardLayout |
            abi::DataTypeTriviallyCopyable |
            abi::DataTypeTriviallyDestructible;
        if (source.Flags != requiredFlags) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.data_type_not_trivial",
                "Registered Data types must be standard-layout, trivially copyable, and trivially destructible.");
        }
        DataTypeDescriptorSnapshot target;
        target.Type = source.Type;
        target.Name = std::move(sourceName).Value();
        target.SchemaVersion = source.SchemaVersion;
        target.Size = source.Size;
        target.Alignment = source.Alignment;
        target.Flags = source.Flags;
        target.LayoutHash = source.LayoutHash;
        target.Fields.reserve(source.FieldCount);
        for (std::uint32_t fieldIndex = 0;
             fieldIndex < source.FieldCount;
             ++fieldIndex) {
            const auto& field = source.Fields[fieldIndex];
            auto fieldName = CopyString(field.Name, "Field.Name");
            if (!fieldName || field.Type == 0 || field.Size == 0 ||
                field.Offset > source.Size ||
                field.Size > source.Size - field.Offset) {
                return Result<ModuleDescriptorSnapshot>::Failure(
                    "runtime_module.invalid_field",
                    "A Data field registration is outside its owning type or incomplete.");
            }
            target.Fields.push_back(FieldDescriptorSnapshot{
                std::move(fieldName).Value(),
                field.Type,
                field.Offset,
                field.Size,
                field.ArrayExtent,
            });
        }
        result.DataTypes.push_back(std::move(target));
    }

    auto copyControls = [&](
                            const abi::ControlDescriptor* source,
                            std::uint32_t count,
                            std::vector<ControlDescriptorSnapshot>& target)
        -> Result<void> {
        target.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            auto name = CopyString(source[index].Name, "Control");
            const auto construction = source[index].Construction;
            const auto scope = source[index].Scope;
            const auto requiresDefaultFactory =
                construction == abi::ObjectConstructionKind::Default;
            const auto requiresHostFactory =
                construction == abi::ObjectConstructionKind::HostInjected;
            const bool hasAnyQuiesce =
                source[index].PrepareQuiesce != nullptr ||
                source[index].CommitQuiesce != nullptr ||
                source[index].AbortQuiesce != nullptr;
            const bool hasCompleteQuiesce =
                source[index].PrepareQuiesce != nullptr &&
                source[index].CommitQuiesce != nullptr &&
                source[index].AbortQuiesce != nullptr;
            const bool cAbi = source[index].CAbiLifecycle.StructSize != 0;
            if (!name || source[index].Type == 0 ||
                !IsValidConstructionKind(construction) ||
                !IsValidObjectScope(scope) ||
                !IsValidObjectLayout(
                    source[index].Size, source[index].Alignment) ||
                source[index].ContractHash == 0 ||
                (cAbi ? !IsCompleteNativeObjectLifecycle(source[index].CAbiLifecycle) :
                    (source[index].Destroy == nullptr ||
                     source[index].CaptureState == nullptr ||
                     source[index].RestoreState == nullptr)) ||
                (source[index].AllowedAccess &
                 ~(abi::ControlAccessRead | abi::ControlAccessWrite)) != 0 ||
                source[index].Reserved0 != 0 || source[index].Reserved1 != 0 ||
                (source[index].Interface == nullptr &&
                 (source[index].InterfaceVersion != 0 ||
                  source[index].InterfaceSize != 0 ||
                  source[index].AllowedAccess != abi::ControlAccessNone)) ||
                (source[index].Interface != nullptr &&
                 (source[index].InterfaceVersion == 0 ||
                  source[index].InterfaceSize == 0 ||
                  source[index].AllowedAccess == abi::ControlAccessNone)) ||
                (!cAbi && ((source[index].Construct != nullptr) !=
                    requiresDefaultFactory ||
                (source[index].ConstructWithHost != nullptr) !=
                    requiresHostFactory ||
                (hasAnyQuiesce && !hasCompleteQuiesce))) ||
                source[index].PlanRole > TYE_PLAN_ROLE_PLAN) {
                return Result<void>::Failure(
                    "runtime_module.invalid_control_registration",
                    "Controls contains an incomplete object registration.");
            }
            target.push_back(ControlDescriptorSnapshot{
                .Type = source[index].Type,
                .Name = std::move(name).Value(),
                .Construction = construction,
                .Size = source[index].Size,
                .Alignment = source[index].Alignment,
                .ContractHash = source[index].ContractHash,
                .Construct = source[index].Construct,
                .ConstructWithHost = source[index].ConstructWithHost,
                .Destroy = source[index].Destroy,
                .BindControl = source[index].BindControl,
                .GetSystemHost = source[index].GetSystemHost,
                .PrepareQuiesce = source[index].PrepareQuiesce,
                .CommitQuiesce = source[index].CommitQuiesce,
                .AbortQuiesce = source[index].AbortQuiesce,
                .CaptureState = source[index].CaptureState,
                .RestoreState = source[index].RestoreState,
                .CAbiLifecycle = source[index].CAbiLifecycle,
                .Plan = {source[index].PlanRole, TYE_PLAN_OBJECT_CONTROL, source[index].Type, {}},
                .Scope = source[index].Scope,
                .AllowedAccess = source[index].AllowedAccess,
                .InterfaceVersion = source[index].InterfaceVersion,
                .InterfaceSize = source[index].InterfaceSize,
                .Interface = source[index].Interface,
            });
        }
        return Result<void>::Success();
    };
    auto controlsResult = copyControls(
        descriptor.Controls,
        descriptor.ControlCount,
        result.Controls);
    if (!controlsResult) {
        const auto& error = controlsResult.GetError();
        return Result<ModuleDescriptorSnapshot>::Failure(error);
    }

    result.Systems.reserve(descriptor.SystemCount);
    for (std::uint32_t index = 0; index < descriptor.SystemCount; ++index) {
        const auto& source = descriptor.Systems[index];
        auto name = CopyString(source.Name, "System");
        const bool requiresDefaultFactory =
            source.Construction == abi::ObjectConstructionKind::Default;
        const bool requiresHostFactory =
            source.Construction == abi::ObjectConstructionKind::HostInjected;
        const bool hasAnyQuiesce =
            source.PrepareQuiesce != nullptr ||
            source.CommitQuiesce != nullptr ||
            source.AbortQuiesce != nullptr;
        const bool hasCompleteQuiesce =
            source.PrepareQuiesce != nullptr &&
            source.CommitQuiesce != nullptr &&
            source.AbortQuiesce != nullptr;
        const bool cAbi = source.CAbiLifecycle.StructSize != 0;
        if (!name || source.Type == 0 ||
            !IsValidConstructionKind(source.Construction) ||
            !IsValidObjectLayout(source.Size, source.Alignment) ||
            source.ContractHash == 0 || source.Reserved0 != 0 ||
            source.Reserved1 != 0 ||
            (cAbi ? !IsCompleteNativeObjectLifecycle(source.CAbiLifecycle) :
            (source.Destroy == nullptr ||
            source.GetSystemHost == nullptr ||
            source.CaptureState == nullptr ||
            source.RestoreState == nullptr ||
            (source.Construct != nullptr) != requiresDefaultFactory ||
            (source.ConstructWithHost != nullptr) != requiresHostFactory ||
            (hasAnyQuiesce && !hasCompleteQuiesce))) ||
            source.PlanRole != TYE_PLAN_ROLE_PLAN) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_system_registration",
                "Systems contains an incomplete object registration.");
        }
        result.Systems.push_back(SystemDescriptorSnapshot{
            .Type = source.Type,
            .Name = std::move(name).Value(),
            .Construction = source.Construction,
            .Size = source.Size,
            .Alignment = source.Alignment,
            .ContractHash = source.ContractHash,
            .Construct = source.Construct,
            .ConstructWithHost = source.ConstructWithHost,
            .Destroy = source.Destroy,
            .BindWorld = source.BindWorld,
            .GetSystemHost = source.GetSystemHost,
            .PrepareQuiesce = source.PrepareQuiesce,
            .CommitQuiesce = source.CommitQuiesce,
            .AbortQuiesce = source.AbortQuiesce,
            .CaptureState = source.CaptureState,
            .RestoreState = source.RestoreState,
            .CAbiLifecycle = source.CAbiLifecycle,
            .Plan = {source.PlanRole, TYE_PLAN_OBJECT_SYSTEM, source.Type, {}},
        });
    }

    result.HostPorts.reserve(descriptor.HostPortCount);
    for (std::uint32_t index = 0; index < descriptor.HostPortCount; ++index) {
        const auto& source = descriptor.HostPorts[index];
        auto name = CopyString(source.Name, "HostPort.Name");
        if (!name || source.Port == 0 || source.ProviderObject == 0 ||
            source.ContractVersion == 0 || source.CommandFormatVersion == 0 ||
            source.ContractHash == 0 || source.CommandFormatHash == 0 ||
            source.Reserved0 != 0 || !IsValidObjectScope(source.Scope) ||
            !IsValidHostPortMultiplicity(source.Multiplicity)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_host_port_registration",
                "A Host Port registration is incomplete or contains an unknown enum value.");
        }
        result.HostPorts.push_back(HostPortDescriptorSnapshot{
            source.Port,
            std::move(name).Value(),
            source.ProviderObject,
            source.Scope,
            source.Multiplicity,
            source.ContractVersion,
            source.CommandFormatVersion,
            source.ContractHash,
            source.CommandFormatHash,
        });
    }

    result.RequiredHostPorts.reserve(descriptor.RequiredHostPortCount);
    for (std::uint32_t index = 0;
         index < descriptor.RequiredHostPortCount;
         ++index) {
        const auto& source = descriptor.RequiredHostPorts[index];
        auto name = CopyString(source.Name, "RequiredHostPort.Name");
        if (!name || source.Port == 0 || source.ConsumerObject == 0 ||
            source.ContractVersion == 0 || source.CommandFormatVersion == 0 ||
            source.ContractHash == 0 || source.CommandFormatHash == 0 ||
            source.Reserved0 != 0 || !IsValidObjectScope(source.Scope) ||
            !IsValidLauncherPolicy(source.Policy)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_host_port_requirement",
                "A Host Port requirement is incomplete or contains an unknown enum value.");
        }
        result.RequiredHostPorts.push_back(HostPortRequirementSnapshot{
            source.Port,
            std::move(name).Value(),
            source.ConsumerObject,
            source.Scope,
            source.Policy,
            source.ContractVersion,
            source.CommandFormatVersion,
            source.ContractHash,
            source.CommandFormatHash,
        });
    }

    result.Launchers.reserve(descriptor.LauncherCount);
    for (std::uint32_t index = 0; index < descriptor.LauncherCount; ++index) {
        const auto& source = descriptor.Launchers[index];
        auto name = CopyString(source.Name, "Launcher.Name");
        const bool hostConstruction =
            source.Construction == abi::ObjectConstructionKind::HostInjected;
        const bool cAbi = source.CAbiLifecycle.StructSize != 0;
        if (!name || source.Launcher == 0 || source.Control == 0 ||
            source.RequiredPort == 0 || source.DescriptorVersion == 0 ||
            source.BindingContractVersion == 0 || source.DescriptorHash == 0 ||
            source.BindingContractHash == 0 || source.Reserved0 != 0 ||
            source.Execution != abi::LauncherExecutionKind::InProcess ||
            !IsValidLauncherActivation(source.Activation) ||
            !IsValidConstructionKind(source.Construction) ||
            !IsValidObjectLayout(source.Size, source.Alignment) ||
            !hostConstruction || source.PlanRole != TYE_PLAN_ROLE_PLAN ||
            (cAbi ? !IsCompleteNativeObjectLifecycle(source.CAbiLifecycle) :
            (source.Destroy == nullptr || source.GetSystemHost == nullptr ||
            source.PrepareQuiesce == nullptr ||
            source.CommitQuiesce == nullptr ||
            source.AbortQuiesce == nullptr ||
            source.CaptureState == nullptr ||
            source.RestoreState == nullptr ||
            source.Construct != nullptr || source.ConstructWithHost == nullptr))) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_launcher_registration",
                "A launcher registration is incomplete.");
        }
        result.Launchers.push_back(LauncherDescriptorSnapshot{
            .Launcher = source.Launcher,
            .Control = source.Control,
            .Name = std::move(name).Value(),
            .DescriptorVersion = source.DescriptorVersion,
            .BindingContractVersion = source.BindingContractVersion,
            .DescriptorHash = source.DescriptorHash,
            .BindingContractHash = source.BindingContractHash,
            .RequiredPort = source.RequiredPort,
            .Execution = source.Execution,
            .Activation = source.Activation,
            .Construction = source.Construction,
            .Size = source.Size,
            .Alignment = source.Alignment,
            .Construct = source.Construct,
            .ConstructWithHost = source.ConstructWithHost,
            .Destroy = source.Destroy,
            .GetSystemHost = source.GetSystemHost,
            .PrepareQuiesce = source.PrepareQuiesce,
            .CommitQuiesce = source.CommitQuiesce,
            .AbortQuiesce = source.AbortQuiesce,
            .CaptureState = source.CaptureState,
            .RestoreState = source.RestoreState,
            .CAbiLifecycle = source.CAbiLifecycle,
            .Plan = {source.PlanRole, TYE_PLAN_OBJECT_LAUNCHER, source.Launcher, {}},
        });
    }
    if (!result.Launchers.empty() && result.Kind != ModuleKind::Launcher) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.launcher_kind_mismatch",
            "Only a Launcher module may register Launcher pairings.");
    }

    result.ResourceLoaders.reserve(descriptor.ResourceLoaderCount);
    for (std::uint32_t index = 0;
         index < descriptor.ResourceLoaderCount;
         ++index) {
        const auto& source = descriptor.ResourceLoaders[index];
        auto name = CopyString(source.Name, "ResourceLoader.Name");
        if (!name || source.Loader == 0 || source.ResourceType == 0 || source.ContractHash == 0) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_resource_loader",
                "A resource loader registration is incomplete.");
        }
        result.ResourceLoaders.push_back(ResourceLoaderDescriptorSnapshot{
            source.Loader,
            source.ResourceType,
            std::move(name).Value(),
            source.Priority,
            source.ContractHash,
        });
    }

    result.Capabilities.reserve(descriptor.CapabilityCount);
    for (std::uint32_t index = 0;
         index < descriptor.CapabilityCount;
         ++index) {
        const auto& source = descriptor.Capabilities[index];
        auto name = CopyString(source.Name, "Capability.Name");
        if (!name || source.Capability == 0 || source.Version == 0 ||
            source.InterfaceSize == 0 || source.ContractHash == 0 ||
            source.Interface == nullptr) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_capability",
                "A capability registration is incomplete.");
        }
        try {
            auto interfaceStorage = std::make_shared<std::vector<std::byte>>(
                source.InterfaceSize);
            std::memcpy(
                interfaceStorage->data(),
                source.Interface,
                source.InterfaceSize);
            result.Capabilities.push_back(CapabilityDescriptorSnapshot{
                source.Capability,
                std::move(name).Value(),
                source.Version,
                source.InterfaceSize,
                source.ContractHash,
                source.Interface,
                std::move(interfaceStorage),
            });
        } catch (...) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.capability_snapshot_allocation_failed",
                "The host could not snapshot a capability interface.");
        }
    }

    for (const auto& uniqueness : {
             EnsureUniqueIds(
                 result.DataTypes,
                 "DataTypes",
                 [](const auto& value) { return value.Type; }),
             EnsureUniqueIds(
                 result.Controls,
                 "Controls",
                 [](const auto& value) { return value.Type; }),
             EnsureUniqueIds(
                 result.Systems,
                 "Systems",
                 [](const auto& value) { return value.Type; }),
             EnsureUniqueIds(
                 result.HostPorts,
                 "HostPorts",
                 [](const auto& value) { return value.Port; }),
             EnsureUniqueIds(
                 result.Launchers,
                 "Launchers",
                 [](const auto& value) { return value.Launcher; }),
             EnsureUniqueIds(
                 result.ResourceLoaders,
                 "ResourceLoaders",
                 [](const auto& value) { return value.Loader; }),
             EnsureUniqueIds(
                 result.Capabilities,
                 "Capabilities",
                 [](const auto& value) { return value.Capability; }),
         }) {
        if (!uniqueness) {
            return Result<ModuleDescriptorSnapshot>::Failure(uniqueness.GetError());
        }
    }

    std::set<std::tuple<TypeId, TypeId, std::uint8_t>> requirementKeys;
    for (const auto& requirement : result.RequiredHostPorts) {
        const auto key = std::tuple{
            requirement.ConsumerObject,
            requirement.Port,
            static_cast<std::uint8_t>(requirement.Scope),
        };
        if (!requirementKeys.insert(key).second) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.duplicate_host_port_requirement",
                "RequiredHostPorts contains a duplicate ConsumerObject, Port, and Scope key.");
        }
    }

    std::vector<TypeId> pairedControls;
    pairedControls.reserve(result.Launchers.size());
    for (const auto& launcher : result.Launchers) {
        pairedControls.push_back(launcher.Control);
    }
    std::sort(pairedControls.begin(), pairedControls.end());
    if (std::adjacent_find(pairedControls.begin(), pairedControls.end()) !=
        pairedControls.end()) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.duplicate_launcher_control_pairing",
            "A Control TypeId may be paired with only one Launcher descriptor.");
    }
    for (const auto& launcher : result.Launchers) {
        const auto control = std::find_if(
            result.Controls.begin(), result.Controls.end(),
            [&](const auto& value) { return value.Type == launcher.Control; });
        if (control == result.Controls.end() ||
            control->Scope != abi::ObjectScope::World ||
            control->Construction != abi::ObjectConstructionKind::HostInjected) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.launcher_control_contract_invalid",
                "A Launcher pairing requires a HostInjected World Control from the same descriptor.");
        }
        const auto provider = std::find_if(
            result.HostPorts.begin(), result.HostPorts.end(),
            [&](const auto& value) {
                return value.Port == launcher.RequiredPort &&
                       value.ProviderObject == launcher.Launcher &&
                       value.Scope == abi::ObjectScope::Static;
            });
        const auto requirement = std::find_if(
            result.RequiredHostPorts.begin(), result.RequiredHostPorts.end(),
            [&](const auto& value) {
                return value.Port == launcher.RequiredPort &&
                       value.ConsumerObject == launcher.Control &&
                       value.Scope == abi::ObjectScope::Static;
            });
        if (provider == result.HostPorts.end() ||
            requirement == result.RequiredHostPorts.end() ||
            provider->ContractVersion != requirement->ContractVersion ||
            provider->CommandFormatVersion !=
                requirement->CommandFormatVersion ||
            provider->ContractHash != requirement->ContractHash ||
            provider->CommandFormatHash != requirement->CommandFormatHash) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.launcher_host_port_contract_invalid",
                "A Launcher pairing requires one compatible Static Host Port registration and Control requirement.");
        }
    }
    result.Contracts = descriptor.Contracts;

    return Result<ModuleDescriptorSnapshot>::Success(std::move(result));
}

Result<ModuleDescriptorSnapshot> CopyRuntimeModuleDescriptor(
    const abi::RuntimeModuleDescriptor& descriptor) {
    auto result = CopyRuntimeModuleDescriptorValues(descriptor);
    if (!result) return result;
    try {
        abi::RuntimeModuleCExportState exported(descriptor);
        result.Value().Async.DeclarationHash = exported.Descriptor().DeclarationHash;
        result.Value().Async.PlanInputFingerprint = exported.Descriptor().PlanInputFingerprint;
        return result;
    } catch (const std::exception& error) {
        return Result<ModuleDescriptorSnapshot>::Failure("runtime_module.declaration_failed", error.what());
    }
}

Result<ModuleDescriptorSnapshot> CopyRuntimeModuleDescriptor(
    const TyeRuntimeMetadataV2& descriptor,
    std::span<const TyeModuleProtocolEntryV1> protocols,
    const TyeObjectPlanProtocolV1* plan,
    const abi::LocationManifestV1* location) {
    if (descriptor.StructSize != sizeof(TyeRuntimeMetadataV2) ||
        descriptor.InterfaceVersion != TYE_MODULE_METADATA_VERSION ||
        descriptor.ContractHash != TYE_RUNTIME_METADATA_HASH) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.c_descriptor_contract_mismatch",
            "The runtime module did not return the complete Metadata v1 contract.");
    }
    if (descriptor.Reserved0 != 0 || descriptor.Reserved1 != 0 ||
        descriptor.Reserved2 != 0 || descriptor.Reserved3 != 0 ||
        descriptor.Reserved4 != 0 || descriptor.Reserved5 != 0 ||
        descriptor.Reserved6 != 0 || descriptor.Reserved7 != 0 ||
        descriptor.Reserved8 != 0 || descriptor.Reserved9 != 0 ||
        descriptor.Reserved10 != 0 || descriptor.Reserved11 != 0 ||
        descriptor.Reserved12 != 0 || descriptor.ReservedAsync != 0 ||
        descriptor.ReservedIdentity != 0 || descriptor.ReservedManifestFingerprint != 0 || descriptor.ReservedHostRequests != 0 ||
        descriptor.AsyncPresent > 1 ||
        !AllZero(descriptor.Reserved)) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.c_descriptor_reserved_nonzero",
            "The Metadata v1 descriptor contains a non-zero reserved field.");
    }
    if (descriptor.Kind > TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.invalid_kind",
            "The Metadata v1 descriptor contains an unknown module kind.");
    }
    for (const auto& validation : {
             ValidateArray(descriptor.Dependencies, descriptor.DependencyCount,
                           "Dependencies"),
             ValidateArray(descriptor.HostServices, descriptor.HostServiceCount,
                           "HostServices"),
             ValidateArray(descriptor.DataTypes, descriptor.DataTypeCount,
                           "DataTypes"),
             ValidateArray(descriptor.Controls, descriptor.ControlCount,
                           "Controls"),
             ValidateArray(descriptor.Systems, descriptor.SystemCount,
                           "Systems"),
             ValidateArray(descriptor.HostPorts, descriptor.HostPortCount,
                           "HostPorts"),
             ValidateArray(descriptor.RequiredHostPorts,
                           descriptor.RequiredHostPortCount,
                           "RequiredHostPorts"),
             ValidateArray(descriptor.Launchers, descriptor.LauncherCount,
                           "Launchers"),
             ValidateArray(descriptor.ResourceLoaders,
                           descriptor.ResourceLoaderCount,
                           "ResourceLoaders"),
             ValidateArray(descriptor.Capabilities, descriptor.CapabilityCount,
                           "Capabilities"),
             ValidateArray(descriptor.Async.RequiredFeatures,
                           descriptor.Async.RequiredFeatureCount,
                           "Async.RequiredFeatures"),
             ValidateArray(descriptor.Async.OptionalFeatures,
                           descriptor.Async.OptionalFeatureCount,
                           "Async.OptionalFeatures"),
         }) {
        if (!validation) {
            return Result<ModuleDescriptorSnapshot>::Failure(validation.GetError());
        }
    }

    auto moduleId = ConvertCStringView(descriptor.ModuleId, "ModuleId");
    auto displayName = ConvertCStringView(descriptor.DisplayName, "DisplayName");
    auto version = ConvertCStringView(descriptor.Version, "Version");
    if (!moduleId || !displayName || !version) {
        const auto& error = !moduleId ? moduleId.GetError()
                            : !displayName ? displayName.GetError()
                                           : version.GetError();
        return Result<ModuleDescriptorSnapshot>::Failure(error);
    }

    std::vector<abi::ModuleDependencyDescriptor> dependencies;
    std::vector<abi::StringView> hostServices;
    std::vector<std::vector<abi::FieldDescriptor>> fieldStorage;
    std::vector<abi::DataTypeDescriptor> dataTypes;
    std::vector<abi::ControlDescriptor> controls;
    std::vector<abi::SystemDescriptor> systems;
    std::vector<abi::HostPortDescriptor> hostPorts;
    std::vector<abi::HostPortRequirementDescriptor> requiredHostPorts;
    std::vector<abi::LauncherDescriptor> launchers;
    std::vector<abi::ResourceLoaderDescriptor> resourceLoaders;
    std::vector<abi::CapabilityDescriptor> capabilities;
    std::vector<abi::StringView> requiredFeatures;
    std::vector<abi::StringView> optionalFeatures;

    dependencies.reserve(descriptor.DependencyCount);
    for (std::uint32_t index = 0; index < descriptor.DependencyCount; ++index) {
        const auto& source = descriptor.Dependencies[index];
        if (source.StructSize < sizeof(source) || source.Reserved0 != 0 ||
            !AllZero(source.Reserved)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_dependency",
                "A C dependency descriptor has an invalid layout or reserved field.");
        }
        auto id = ConvertCStringView(source.ModuleId, "Dependency.ModuleId");
        auto minimum = ConvertCStringView(
            source.MinInclusive, "Dependency.MinInclusive");
        auto maximum = ConvertCStringView(
            source.MaxExclusive, "Dependency.MaxExclusive");
        if (!id || !minimum || !maximum) {
            const auto& error = !id ? id.GetError()
                                : !minimum ? minimum.GetError()
                                           : maximum.GetError();
            return Result<ModuleDescriptorSnapshot>::Failure(error);
        }
        dependencies.push_back({id.Value(), minimum.Value(), maximum.Value()});
    }
    hostServices.reserve(descriptor.HostServiceCount);
    for (std::uint32_t index = 0; index < descriptor.HostServiceCount; ++index) {
        auto value = ConvertCStringView(
            descriptor.HostServices[index], "HostService");
        if (!value) {
            return Result<ModuleDescriptorSnapshot>::Failure(value.GetError());
        }
        hostServices.push_back(value.Value());
    }

    fieldStorage.resize(descriptor.DataTypeCount);
    dataTypes.reserve(descriptor.DataTypeCount);
    for (std::uint32_t index = 0; index < descriptor.DataTypeCount; ++index) {
        const auto& source = descriptor.DataTypes[index];
        if (source.StructSize < sizeof(source) || source.DescriptorVersion != 1 ||
            source.ContractHash == 0 || source.Reserved0 != 0 ||
            !AllZero(source.Reserved)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_data_type",
                "A C data type descriptor has an invalid contract or reserved field.");
        }
        auto fieldsValid = ValidateArray(
            source.Fields, source.FieldCount, "DataType.Fields");
        auto name = ConvertCStringView(source.Name, "DataType.Name");
        if (!fieldsValid || !name) {
            const auto& error = !fieldsValid ? fieldsValid.GetError()
                                             : name.GetError();
            return Result<ModuleDescriptorSnapshot>::Failure(error);
        }
        auto& convertedFields = fieldStorage[index];
        convertedFields.reserve(source.FieldCount);
        for (std::uint32_t fieldIndex = 0;
             fieldIndex < source.FieldCount; ++fieldIndex) {
            const auto& field = source.Fields[fieldIndex];
            if (field.StructSize < sizeof(field) || field.Reserved0 != 0 ||
                field.Reserved1 != 0 || !AllZero(field.Reserved)) {
                return Result<ModuleDescriptorSnapshot>::Failure(
                    "runtime_module.invalid_c_field",
                    "A C field descriptor has an invalid layout or reserved field.");
            }
            auto fieldName = ConvertCStringView(field.Name, "Field.Name");
            if (!fieldName) {
                return Result<ModuleDescriptorSnapshot>::Failure(fieldName.GetError());
            }
            convertedFields.push_back({
                fieldName.Value(), field.Type, field.Offset, field.Size,
                field.ArrayExtent});
        }
        dataTypes.push_back({
            source.Type, name.Value(), source.SchemaVersion, source.Size,
            source.Alignment, source.Flags, source.LayoutHash,
            convertedFields.empty() ? nullptr : convertedFields.data(),
            static_cast<std::uint32_t>(convertedFields.size())});
    }

    const auto convertConstruction = [](std::uint8_t value) {
        return static_cast<abi::ObjectConstructionKind>(value);
    };
    const auto convertScope = [](std::uint8_t value) {
        return static_cast<abi::ObjectScope>(value);
    };
    controls.reserve(descriptor.ControlCount);
    for (std::uint32_t index = 0; index < descriptor.ControlCount; ++index) {
        const auto& source = descriptor.Controls[index];
        if (source.StructSize != sizeof(source) || source.DescriptorVersion != 2 ||
            source.Reserved0 != 0 || !AllZero(source.Reserved) ||
            source.Construction > TYE_ABI_CONSTRUCTION_PROJECT_FACTORY ||
            source.Scope > TYE_ABI_OBJECT_SCOPE_STATIC ||
            source.ReservedPlan || source.PlanRole > TYE_PLAN_ROLE_PLAN ||
            !IsCompleteNativeObjectLifecycle(source.Lifecycle)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_control",
                "A C Control descriptor has an invalid lifecycle contract.");
        }
        auto name = ConvertCStringView(source.Name, "Control.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        const auto construction = convertConstruction(source.Construction);
        controls.push_back({
            .Type = source.Type,
            .Name = name.Value(),
            .Construction = construction,
            .Scope = convertScope(source.Scope),
            .AllowedAccess = source.AllowedAccess,
            .Size = source.Size,
            .Alignment = source.Alignment,
            .InterfaceVersion = source.InterfaceVersion,
            .InterfaceSize = source.InterfaceSize,
            .ContractHash = source.ContractHash,
            .Interface = source.Interface,
            .CAbiLifecycle = source.Lifecycle,
            .PlanRole = source.PlanRole,
        });
    }
    systems.reserve(descriptor.SystemCount);
    for (std::uint32_t index = 0; index < descriptor.SystemCount; ++index) {
        const auto& source = descriptor.Systems[index];
        if (source.StructSize != sizeof(source) || source.DescriptorVersion != 2 ||
            source.Reserved0 != 0 || !AllZero(source.Reserved) ||
            source.Construction > TYE_ABI_CONSTRUCTION_PROJECT_FACTORY ||
            source.Scope != TYE_ABI_OBJECT_SCOPE_WORLD ||
            source.AllowedAccess != TYE_ABI_CONTROL_ACCESS_NONE ||
            source.InterfaceVersion != 0 || source.InterfaceSize != 0 ||
            source.Interface != nullptr ||
            source.ReservedPlan || source.PlanRole != TYE_PLAN_ROLE_PLAN ||
            !IsCompleteNativeObjectLifecycle(source.Lifecycle)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_system",
                "A C System descriptor has an invalid lifecycle contract.");
        }
        auto name = ConvertCStringView(source.Name, "System.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        const auto construction = convertConstruction(source.Construction);
        systems.push_back({
            .Type = source.Type,
            .Name = name.Value(),
            .Construction = construction,
            .Size = source.Size,
            .Alignment = source.Alignment,
            .ContractHash = source.ContractHash,
            .CAbiLifecycle = source.Lifecycle,
            .PlanRole = source.PlanRole,
        });
    }

    hostPorts.reserve(descriptor.HostPortCount);
    for (std::uint32_t index = 0; index < descriptor.HostPortCount; ++index) {
        const auto& source = descriptor.HostPorts[index];
        if (source.StructSize < sizeof(source) || source.DescriptorVersion != 1 ||
            source.Reserved0 != 0 || !AllZero(source.Reserved) ||
            source.Scope > TYE_ABI_OBJECT_SCOPE_STATIC ||
            source.Multiplicity > TYE_ABI_HOST_PORT_MULTIPLE) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_host_port",
                "A C Host Port descriptor has an invalid contract.");
        }
        auto name = ConvertCStringView(source.Name, "HostPort.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        hostPorts.push_back({
            source.Port, name.Value(), source.ProviderObject,
            convertScope(source.Scope),
            static_cast<abi::HostPortMultiplicity>(source.Multiplicity), 0,
            source.ContractVersion, source.CommandFormatVersion,
            source.ContractHash, source.CommandFormatHash});
    }
    requiredHostPorts.reserve(descriptor.RequiredHostPortCount);
    for (std::uint32_t index = 0;
         index < descriptor.RequiredHostPortCount; ++index) {
        const auto& source = descriptor.RequiredHostPorts[index];
        if (source.StructSize < sizeof(source) || source.DescriptorVersion != 1 ||
            source.Reserved0 != 0 || !AllZero(source.Reserved) ||
            source.Scope > TYE_ABI_OBJECT_SCOPE_STATIC ||
            source.Policy > TYE_ABI_BINDING_OPTIONAL) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_host_port_requirement",
                "A C Host Port requirement has an invalid contract.");
        }
        auto name = ConvertCStringView(source.Name, "RequiredHostPort.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        requiredHostPorts.push_back({
            source.Port, name.Value(), source.ConsumerObject,
            convertScope(source.Scope),
            static_cast<abi::LauncherBindingPolicy>(source.Policy), 0,
            source.ContractVersion, source.CommandFormatVersion,
            source.ContractHash, source.CommandFormatHash});
    }

    launchers.reserve(descriptor.LauncherCount);
    for (std::uint32_t index = 0; index < descriptor.LauncherCount; ++index) {
        const auto& source = descriptor.Launchers[index];
        if (source.StructSize < sizeof(source) || source.Reserved0 != 0 ||
            !AllZero(source.Reserved) ||
            source.Execution != TYE_ABI_LAUNCHER_EXECUTION_IN_PROCESS ||
            source.Activation > TYE_ABI_LAUNCHER_ALWAYS_ACTIVE ||
            source.Construction != TYE_ABI_CONSTRUCTION_HOST_INJECTED ||
            source.ReservedPlan || source.PlanRole != TYE_PLAN_ROLE_PLAN ||
            !IsCompleteNativeObjectLifecycle(source.Lifecycle)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_launcher",
                "A C Launcher descriptor has an invalid lifecycle contract.");
        }
        auto name = ConvertCStringView(source.Name, "Launcher.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        launchers.push_back({
            .Launcher = source.Launcher,
            .Control = source.Control,
            .Name = name.Value(),
            .DescriptorVersion = source.DescriptorVersion,
            .BindingContractVersion = source.BindingContractVersion,
            .DescriptorHash = source.DescriptorHash,
            .BindingContractHash = source.BindingContractHash,
            .RequiredPort = source.RequiredPort,
            .Execution = abi::LauncherExecutionKind::InProcess,
            .Activation = static_cast<abi::LauncherActivation>(
                source.Activation),
            .Construction = abi::ObjectConstructionKind::HostInjected,
            .Size = source.Size,
            .Alignment = source.Alignment,
            .CAbiLifecycle = source.Lifecycle,
            .PlanRole = source.PlanRole,
        });
    }
    resourceLoaders.reserve(descriptor.ResourceLoaderCount);
    for (std::uint32_t index = 0;
         index < descriptor.ResourceLoaderCount; ++index) {
        const auto& source = descriptor.ResourceLoaders[index];
        if (source.StructSize < sizeof(source) || source.ContractHash == 0 ||
            !AllZero(source.Reserved)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_resource_loader",
                "A C Resource loader descriptor has an invalid contract.");
        }
        auto name = ConvertCStringView(source.Name, "ResourceLoader.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        resourceLoaders.push_back({
            source.Loader, source.ResourceType, name.Value(), source.Priority, source.ContractHash});
    }
    capabilities.reserve(descriptor.CapabilityCount);
    for (std::uint32_t index = 0; index < descriptor.CapabilityCount; ++index) {
        const auto& source = descriptor.Capabilities[index];
        if (source.StructSize < sizeof(source) || source.Reserved0 != 0 ||
            !AllZero(source.Reserved)) {
            return Result<ModuleDescriptorSnapshot>::Failure(
                "runtime_module.invalid_c_capability",
                "A C Capability descriptor has an invalid contract.");
        }
        auto name = ConvertCStringView(source.Name, "Capability.Name");
        if (!name) {
            return Result<ModuleDescriptorSnapshot>::Failure(name.GetError());
        }
        capabilities.push_back({
            source.Capability, name.Value(), source.Version,
            source.InterfaceSize, source.ContractHash, source.Interface});
    }
    const auto copyFeatures = [&](const TyeAbiStringView* source,
                                  std::uint32_t count,
                                  std::vector<abi::StringView>& target,
                                  std::string_view label) -> Result<void> {
        target.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            auto value = ConvertCStringView(source[index], label);
            if (!value) {
                return Result<void>::Failure(value.GetError());
            }
            target.push_back(value.Value());
        }
        return Result<void>::Success();
    };
    auto copiedRequired = copyFeatures(
        descriptor.Async.RequiredFeatures,
        descriptor.Async.RequiredFeatureCount, requiredFeatures,
        "Async.RequiredFeature");
    auto copiedOptional = copyFeatures(
        descriptor.Async.OptionalFeatures,
        descriptor.Async.OptionalFeatureCount, optionalFeatures,
        "Async.OptionalFeature");
    const TyeAsyncRequirementsV1 emptyAsync{};
    if (!copiedRequired || !copiedOptional ||
        (descriptor.AsyncPresent == 0 ?
            std::memcmp(&descriptor.Async, &emptyAsync, sizeof(emptyAsync)) != 0 :
            (descriptor.Async.StructSize != sizeof(descriptor.Async) ||
             descriptor.Async.Version != 1 ||
             descriptor.Async.ContractHash != TYE_ASYNC_REQUIREMENTS_HASH ||
             descriptor.Async.Reserved || descriptor.Async.ReservedRequired ||
             descriptor.Async.ReservedOptional))) {
        const Error error = !copiedRequired
                                ? copiedRequired.GetError()
                            : !copiedOptional
                                ? copiedOptional.GetError()
                                : Error{
                                      "runtime_module.invalid_c_async_contract",
                                      "The C async capability descriptor has an invalid contract."};
        return Result<ModuleDescriptorSnapshot>::Failure(error);
    }
    if (descriptor.Contracts.StructSize < sizeof(descriptor.Contracts) ||
        descriptor.Contracts.SummaryVersion != 1 ||
        descriptor.Contracts.ContractHash !=
            TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH ||
        descriptor.Contracts.Reserved0 != 0 ||
        !AllZero(descriptor.Contracts.Reserved)) {
        return Result<ModuleDescriptorSnapshot>::Failure(
            "runtime_module.invalid_c_contract_summary",
            "The C runtime contract summary has an invalid contract.");
    }

    abi::RuntimeModuleDescriptor converted{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::RuntimeModuleDescriptor)),
        .Kind = static_cast<abi::RuntimeModuleKind>(descriptor.Kind),
        .ModuleId = moduleId.Value(),
        .DisplayName = displayName.Value(),
        .Version = version.Value(),
        .Dependencies = dependencies.empty() ? nullptr : dependencies.data(),
        .DependencyCount = static_cast<std::uint32_t>(dependencies.size()),
        .HostServices = hostServices.empty() ? nullptr : hostServices.data(),
        .HostServiceCount = static_cast<std::uint32_t>(hostServices.size()),
        .DataTypes = dataTypes.empty() ? nullptr : dataTypes.data(),
        .DataTypeCount = static_cast<std::uint32_t>(dataTypes.size()),
        .Controls = controls.empty() ? nullptr : controls.data(),
        .ControlCount = static_cast<std::uint32_t>(controls.size()),
        .Systems = systems.empty() ? nullptr : systems.data(),
        .SystemCount = static_cast<std::uint32_t>(systems.size()),
        .HostPorts = hostPorts.empty() ? nullptr : hostPorts.data(),
        .HostPortCount = static_cast<std::uint32_t>(hostPorts.size()),
        .RequiredHostPorts = requiredHostPorts.empty()
                                 ? nullptr
                                 : requiredHostPorts.data(),
        .RequiredHostPortCount =
            static_cast<std::uint32_t>(requiredHostPorts.size()),
        .Launchers = launchers.empty() ? nullptr : launchers.data(),
        .LauncherCount = static_cast<std::uint32_t>(launchers.size()),
        .ResourceLoaders = resourceLoaders.empty()
                               ? nullptr
                               : resourceLoaders.data(),
        .ResourceLoaderCount =
            static_cast<std::uint32_t>(resourceLoaders.size()),
        .Capabilities = capabilities.empty() ? nullptr : capabilities.data(),
        .CapabilityCount = static_cast<std::uint32_t>(capabilities.size()),
        .Async = abi::AsyncCapabilityDescriptor{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::AsyncCapabilityDescriptor)),
            .SynchronousFallback = descriptor.Async.SynchronousFallback,
            .RequiredFeatures = requiredFeatures.empty()
                                    ? nullptr
                                    : requiredFeatures.data(),
            .RequiredFeatureCount =
                static_cast<std::uint32_t>(requiredFeatures.size()),
            .OptionalFeatures = optionalFeatures.empty()
                                    ? nullptr
                                    : optionalFeatures.data(),
            .OptionalFeatureCount =
                static_cast<std::uint32_t>(optionalFeatures.size()),
            .QueueDepth = descriptor.Async.QueueDepth,
            .MaxAdmittedTasks = descriptor.Async.MaxAdmittedTasks,
            .MaxExecutingTasks = descriptor.Async.MaxExecutingTasks,
            .MaxNestedDepth = descriptor.Async.MaxNestedDepth,
            .WorkBudgetBytes = descriptor.Async.WorkBudgetBytes,
            .ResultBudgetBytes = descriptor.Async.ResultBudgetBytes,
        },
        .Contracts = abi::RuntimeContractSummary{
            descriptor.Contracts.ExportedControlCount,
            descriptor.Contracts.ExportedSystemCount,
            descriptor.Contracts.ExportedHostPortCount,
            descriptor.Contracts.RequiredHostPortCount,
            descriptor.Contracts.LauncherPairingCount,
            0,
            descriptor.Contracts.ExportedControlHash,
            descriptor.Contracts.ExportedSystemHash,
            descriptor.Contracts.ExportedHostPortHash,
            descriptor.Contracts.RequiredHostPortHash,
            descriptor.Contracts.LauncherPairingHash,
        },
    };
    converted.AsyncPresent = descriptor.AsyncPresent;
    converted.HostRequests = descriptor.HostRequests;
    converted.HostRequestCount = descriptor.HostRequestCount;
    converted.PackageRevision = descriptor.PackageRevision;
    if (!converted.AsyncPresent) converted.Async = {};
    auto copied = CopyRuntimeModuleDescriptorValues(converted);
    if (!copied) return copied;
    auto& result = copied.Value();
    result.Async.DeclarationHash = descriptor.DeclarationHash;
    result.Async.PlanInputFingerprint = descriptor.PlanInputFingerprint;
    result.Protocols.assign(protocols.begin(), protocols.end());
    for (auto& value : result.Protocols) value.Table = nullptr;
    std::sort(result.Protocols.begin(), result.Protocols.end(),
        [](const auto& a, const auto& b) { return a.InterfaceId < b.InterfaceId; });
    if (plan) result.PlanDeclaration = *plan->Declaration;
    if (location) result.Location = *location;
    const auto needsOld = [&](const auto& objects, std::uint32_t kind, auto id) {
        return std::any_of(objects.begin(), objects.end(), [&](const auto& value) {
            return value.Plan.Role == TYE_PLAN_ROLE_PLAN &&
                (!location || !abi::HasLocationSource(*location, kind, id(value)));
        });
    };
    const bool needsPlan = needsOld(result.Controls, TYE_PLAN_OBJECT_CONTROL, [](const auto& v) { return v.Type; }) ||
        needsOld(result.Systems, TYE_PLAN_OBJECT_SYSTEM, [](const auto& v) { return v.Type; }) ||
        needsOld(result.Launchers, TYE_PLAN_OBJECT_LAUNCHER, [](const auto& v) { return v.Launcher; });
    const auto declaredPlan = std::find_if(protocols.begin(), protocols.end(),
        [](const auto& value) { return value.InterfaceId == TYE_MODULE_PLAN_ID; });
    if (needsPlan && (!plan || declaredPlan == protocols.end() ||
        declaredPlan->Flags != TYE_PROTOCOL_REQUIRED)) {
        return Result<ModuleDescriptorSnapshot>::Failure("module.plan_protocol_required",
            "An object with PlanRole::Plan requires an admitted REQUIRED Plan protocol.");
    }
    std::uint64_t declaration = 0;
    std::size_t scratchBytes = 0;
    if (!TyeModuleDeclarationScratchBytesV2(&descriptor,
            static_cast<std::uint32_t>(protocols.size()), &scratchBytes))
        return Result<ModuleDescriptorSnapshot>::Failure("module.metadata_capacity",
            "The canonical declaration index size overflows.");
    // Production Load has already admitted this temporary index in its one
    // metadata reservation. This vector never escapes descriptor normalization.
    std::vector<std::uint32_t> scratch(scratchBytes / sizeof(std::uint32_t));
    if (!TyeComputeModuleDeclarationV2(&descriptor, protocols.data(),
            static_cast<std::uint32_t>(protocols.size()), plan ? plan->Declaration : nullptr,
            scratch.data(), scratchBytes, &declaration) || declaration != descriptor.DeclarationHash ||
        TyeComputeModulePlanInputV2(declaration) != descriptor.PlanInputFingerprint) {
        return Result<ModuleDescriptorSnapshot>::Failure("module.declaration_identity_mismatch",
            "The Host recomputed declaration or plan-input identity differs from the module.");
    }
    const auto attachPlan = [&](auto& objects) {
        for (auto& value : objects)
            if (value.Plan.Role == TYE_PLAN_ROLE_PLAN &&
                (!location || !abi::HasLocationSource(*location, value.Plan.Kind, value.Plan.ObjectId))) value.Plan.Protocol = *plan;
    };
    attachPlan(result.Controls);
    attachPlan(result.Systems);
    attachPlan(result.Launchers);
    for (std::size_t index = 0; index < result.Controls.size(); ++index) {
        auto& target = result.Controls[index];
        target.Construct = nullptr;
        target.ConstructWithHost = nullptr;
        target.Destroy = nullptr;
        target.BindControl = nullptr;
        target.GetSystemHost = nullptr;
        target.PrepareQuiesce = nullptr;
        target.CommitQuiesce = nullptr;
        target.AbortQuiesce = nullptr;
        target.CaptureState = nullptr;
        target.RestoreState = nullptr;
        target.CAbiLifecycle = descriptor.Controls[index].Lifecycle;
    }
    for (std::size_t index = 0; index < result.Systems.size(); ++index) {
        auto& target = result.Systems[index];
        target.Construct = nullptr;
        target.ConstructWithHost = nullptr;
        target.Destroy = nullptr;
        target.BindWorld = nullptr;
        target.GetSystemHost = nullptr;
        target.PrepareQuiesce = nullptr;
        target.CommitQuiesce = nullptr;
        target.AbortQuiesce = nullptr;
        target.CaptureState = nullptr;
        target.RestoreState = nullptr;
        target.CAbiLifecycle = descriptor.Systems[index].Lifecycle;
    }
    for (std::size_t index = 0; index < result.Launchers.size(); ++index) {
        auto& target = result.Launchers[index];
        target.Construct = nullptr;
        target.ConstructWithHost = nullptr;
        target.Destroy = nullptr;
        target.GetSystemHost = nullptr;
        target.PrepareQuiesce = nullptr;
        target.CommitQuiesce = nullptr;
        target.AbortQuiesce = nullptr;
        target.CaptureState = nullptr;
        target.RestoreState = nullptr;
        target.CAbiLifecycle = descriptor.Launchers[index].Lifecycle;
    }
    return copied;
}

Result<void> ValidateRuntimeDescriptorMatchesManifest(
    const ModuleDescriptorSnapshot& descriptor,
    const ModuleManifest& manifest) {
    if (manifest.AbiId != "tye.runtime.module" ||
        manifest.AbiVersion != abi::ModuleAbiVersion) {
        return Result<void>::Failure(
            "runtime_module.interface_manifest_mismatch",
            "The manifest does not declare the active runtime module ABI.");
    }
    if (descriptor.Id != manifest.Id ||
        descriptor.DisplayName != manifest.Name ||
        descriptor.Version != manifest.Version ||
        descriptor.Kind != manifest.Kind) {
        return Result<void>::Failure(
            "runtime_module.identity_mismatch",
            "module.cpp identity does not match module.json.");
    }
    std::vector<ModuleDependencySnapshot> manifestDependencies;
    manifestDependencies.reserve(manifest.Dependencies.size());
    for (const auto& dependency : manifest.Dependencies) {
        manifestDependencies.push_back(ModuleDependencySnapshot{
            dependency.Id,
            dependency.MinInclusive,
            dependency.MaxExclusive,
        });
    }
    if (descriptor.Dependencies != manifestDependencies ||
        descriptor.HostServices != manifest.HostServices) {
        return Result<void>::Failure(
            "runtime_module.dependency_mismatch",
            "module.cpp dependencies or host services do not match module.json.");
    }
    if (!ContractSummariesEqual(descriptor.Contracts, manifest.Contracts)) {
        return Result<void>::Failure(
            "runtime_module.contract_manifest_mismatch",
            "The runtime descriptor contract summary does not match module.json.");
    }
    auto requiredFeatures = manifest.Async.RequiredFeatures;
    auto optionalFeatures = manifest.Async.OptionalFeatures;
    std::sort(requiredFeatures.begin(), requiredFeatures.end());
    std::sort(optionalFeatures.begin(), optionalFeatures.end());
    if (descriptor.AsyncPresent != manifest.AsyncPresent ||
        descriptor.Async.RequiredFeatures != requiredFeatures ||
        descriptor.Async.OptionalFeatures != optionalFeatures ||
        descriptor.Async.SynchronousFallback !=
            manifest.Async.SynchronousFallback ||
        descriptor.Async.QueueDepth != manifest.Async.QueueDepth ||
        descriptor.Async.MaxAdmittedTasks !=
            manifest.Async.MaxAdmittedTasks ||
        descriptor.Async.MaxExecutingTasks !=
            manifest.Async.MaxExecutingTasks ||
        descriptor.Async.MaxNestedDepth != manifest.Async.MaxNestedDepth ||
        descriptor.Async.WorkBudgetBytes != manifest.Async.WorkBudgetBytes ||
        descriptor.Async.ResultBudgetBytes != manifest.Async.ResultBudgetBytes ||
        descriptor.Async.PackageRevision != manifest.Async.PackageRevision ||
        descriptor.Async.DeclarationHash != manifest.Async.DeclarationHash ||
        descriptor.Async.PlanInputFingerprint != manifest.Async.PlanInputFingerprint) {
        return Result<void>::Failure(
            "runtime_module.async_manifest_mismatch",
            "module.cpp capabilities.async declaration does not match module.json.");
    }
    if (descriptor.Async.HostRequests != manifest.HostRequests) {
        return Result<void>::Failure(
            "runtime_module.host_requests_manifest_mismatch",
            "module.cpp and module.json declare different Host requests.");
    }
    if (descriptor.Protocols.size() != manifest.Protocols.size() ||
        descriptor.PlanDeclaration.has_value() != manifest.Plan.has_value())
        return Result<void>::Failure("runtime_module.protocol_manifest_mismatch",
            "The module protocol directory or Plan declaration differs from the manifest.");
    if (!abi::EqualLocationManifest(descriptor.Location, manifest.Location))
        return Result<void>::Failure("runtime_module.location_manifest_mismatch",
            "The full location Source, placement and selection inputs differ from the manifest.");
    for (std::size_t i = 0; i < descriptor.Protocols.size(); ++i) {
        const auto& a = descriptor.Protocols[i];
        const auto& b = manifest.Protocols[i];
        if (a.Flags != b.Flags || a.InterfaceId != b.InterfaceId ||
            a.ContractHash != b.ContractHash || a.InterfaceVersion != b.InterfaceVersion ||
            a.MinimumPrefixSize != b.MinimumPrefixSize || a.TableBytes != b.TableBytes ||
            a.Scope != b.Scope || a.Lifetime != b.Lifetime)
            return Result<void>::Failure("runtime_module.protocol_manifest_mismatch",
                "The module protocol declaration tuple differs from the manifest.");
    }
    if (manifest.Plan) {
        const auto& a = *descriptor.PlanDeclaration;
        const auto& b = *manifest.Plan;
        if (a.ViewVersion != b.ViewVersion || a.ViewHash != b.ViewHash ||
            a.ViewPrefixBytes != b.ViewPrefixBytes ||
            a.MinSourceSnapshotBytes != b.MinSourceSnapshotBytes ||
            a.MinGenerationPlanBytes != b.MinGenerationPlanBytes ||
            a.MinSourceRecords != b.MinSourceRecords || a.MinGenerationRecords != b.MinGenerationRecords)
            return Result<void>::Failure("runtime_module.plan_manifest_mismatch",
                "The module Plan requirements differ from the manifest.");
    }
    std::vector<ModuleManifest::ObjectRole> objects;
    for (const auto& value : descriptor.Controls)
        objects.push_back({TYE_PLAN_OBJECT_CONTROL, value.Type, value.Plan.Role});
    for (const auto& value : descriptor.Systems)
        objects.push_back({TYE_PLAN_OBJECT_SYSTEM, value.Type, value.Plan.Role});
    for (const auto& value : descriptor.Launchers)
        objects.push_back({TYE_PLAN_OBJECT_LAUNCHER, value.Launcher, value.Plan.Role});
    std::sort(objects.begin(), objects.end(), [](const auto& a, const auto& b) {
        return std::pair{a.Kind, a.Id} < std::pair{b.Kind, b.Id};
    });
    if (objects.size() != manifest.Objects.size())
        return Result<void>::Failure("runtime_module.object_role_manifest_mismatch",
            "The manifest must declare every Control, System and Launcher role.");
    for (std::size_t i = 0; i < objects.size(); ++i)
        if (objects[i].Kind != manifest.Objects[i].Kind || objects[i].Id != manifest.Objects[i].Id ||
            objects[i].Role != manifest.Objects[i].Role)
            return Result<void>::Failure("runtime_module.object_role_manifest_mismatch",
                "An object kind, identity or PlanRole differs from the manifest.");
    return Result<void>::Success();
}

Result<ModuleDescriptorSnapshot> CopyPreflightModuleDescriptor(
    const TyeModuleRootV15& root, ModuleSourcePreflight& preflight,
    const ModuleManifest* manifest) {
    const TyeRuntimeMetadataV2* metadata = nullptr;
    const TyeObjectPlanProtocolV1* plan = nullptr;
    bool hasLocation = false;
    for (std::uint32_t i = 0; i < root.ProtocolCount; ++i) {
        const auto& entry = root.Protocols[i];
        if (entry.InterfaceId == TYE_MODULE_METADATA_ID)
            metadata = static_cast<const TyeMetadataProtocolV2*>(entry.Table)->Descriptor;
        if (entry.InterfaceId == TYE_MODULE_PLAN_ID && entry.InterfaceVersion == 1 && entry.ContractHash == TYE_MODULE_PLAN_HASH)
            plan = static_cast<const TyeObjectPlanProtocolV1*>(entry.Table);
        if (entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) hasLocation = true;
    }
    if (!metadata) return Result<ModuleDescriptorSnapshot>::Failure(
        "module.source_directory_invalid", "The admitted Source root has no metadata.");
    abi::LocationManifestV1 location{preflight.SourceDeclaration,
        std::move(preflight.Objects), std::move(preflight.SourceObjects), preflight.PlacementIdentity};
    auto descriptor = CopyRuntimeModuleDescriptor(*metadata,
        {root.Protocols, root.ProtocolCount}, plan, hasLocation ? &location : nullptr);
    if (!descriptor) return descriptor;
    if (manifest) {
        auto matched = ValidateRuntimeDescriptorMatchesManifest(descriptor.Value(), *manifest);
        if (!matched) return Result<ModuleDescriptorSnapshot>::Failure(matched.GetError());
    }
    return descriptor;
}

Result<std::shared_ptr<const ModuleSourcePreparation>> ModuleSourcePreparation::Create(
    const TyeModuleRootV15& root, const ModuleManifest& manifest,
    ModuleGenerationOwner owner, std::shared_ptr<BudgetLedger> ledger,
    std::shared_ptr<const void> rootLifetime, std::span<const HostInterfaceContract> hostInterfaces) {
    using Output = Result<std::shared_ptr<const ModuleSourcePreparation>>;
    if (!ledger || !rootLifetime || !owner.IsValid() || manifest.SchemaVersion != 10 ||
        !manifest.Async.ManifestFingerprint)
        return Output::Failure("module.source_preparation_input", "Preparation needs the original Host root owner, ledger and parsed Manifest.");
    struct MetadataLifetime {
        std::shared_ptr<BudgetLedger> Ledger;
        BudgetReservation Reservation;
    };
    // After admission transfers out of preflight, failure cleanup must still
    // destroy its selection arrays before the shared metadata reservation.
    std::shared_ptr<MetadataLifetime> metadata;
    auto preflight = PreflightModuleSources(root, *ledger, owner);
    if (!preflight) return Output::Failure(preflight.GetError());
    try {
        // Existing preflight admission already covers the descriptor copy,
        // location-array overlap and selection index. Add this retained wrapper
        // and a conservative shared-owner allowance before allocating either.
        const auto extra = sizeof(ModuleSourcePreparation) - sizeof(ModuleSourcePreflight) +
            sizeof(MetadataLifetime) + 128u;
        const auto before = preflight.Value().MetadataReservation.Bytes();
        if (extra > ledger->Config().ModuleMetadataBytes || before > ledger->Config().ModuleMetadataBytes - extra)
            return Output::Failure("module.metadata_capacity", "Source preparation owner exceeds metadata capacity.");
        auto grown = preflight.Value().MetadataReservation.Resize(before + extra);
        if (!grown) return Output::Failure(grown.GetError());
        auto descriptor = CopyPreflightModuleDescriptor(root, preflight.Value(), &manifest);
        if (!descriptor) return Output::Failure(descriptor.GetError());
        descriptor.Value().Async.ManifestFingerprint = manifest.Async.ManifestFingerprint;
        descriptor.Value().Async.Grant = manifest.Async.Grant;
        descriptor.Value().GenerationPolicy = manifest.GenerationPolicy;
        auto storage = preflight.Value().MetadataReservation.Commit();
        if (!storage) return Output::Failure(storage.GetError());
        metadata = std::make_shared<MetadataLifetime>();
        metadata->Ledger = ledger;
        metadata->Reservation = std::move(preflight.Value().MetadataReservation);
        descriptor.Value().MetadataBudgetLifetime = metadata;
        auto selected = ApplyHostAsyncSupport(descriptor.Value(), hostInterfaces);
        if (!selected) return Output::Failure(selected.GetError());
        auto budget = preflight.Value().TransferGenerationBudget();
        if (!budget) return Output::Failure(budget.GetError());
        auto result = std::shared_ptr<ModuleSourcePreparation>(new ModuleSourcePreparation());
        result->_ledger = std::move(ledger);
        result->_metadataBudgetLifetime = std::move(metadata);
        result->_rootLifetime = std::move(rootLifetime);
        result->_preflight = std::move(preflight).Value();
        result->_descriptor = std::move(descriptor).Value();
        result->_budget = std::move(budget).Value();
        result->_descriptor.PlanPolicyFingerprint = result->_budget->PolicyFingerprint();
        for (std::uint32_t i = 0; i < root.ProtocolCount; ++i) {
            const auto& entry = root.Protocols[i];
            if (entry.InterfaceId == TYE_MODULE_PLAN_ID && entry.InterfaceVersion == 1 &&
                entry.ContractHash == TYE_MODULE_PLAN_HASH) {
                result->_old = *static_cast<const TyeObjectPlanProtocolV1*>(entry.Table);
                result->_hasOld = true;
            }
            if (entry.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) {
                result->_location = *static_cast<const TyeLocationRequirementsV1*>(entry.Table);
                result->_hasLocation = true;
            }
        }
        for (auto& value : result->_descriptor.Controls) value.Plan.Budget = result->_budget;
        for (auto& value : result->_descriptor.Systems) value.Plan.Budget = result->_budget;
        for (auto& value : result->_descriptor.Launchers) value.Plan.Budget = result->_budget;
        return Output::Success(std::move(result));
    } catch (...) {
        return Output::Failure("module.source_preparation_allocation_failed", "Source preparation failed without an executable generation.");
    }
}

Result<std::shared_ptr<const ModuleSourcePreparation>> ModuleSourcePreparation::BindRootLifetime(
    std::shared_ptr<const ModuleSourcePreparation> admitted,
    std::shared_ptr<const void> rootLifetime) {
    using Output = Result<std::shared_ptr<const ModuleSourcePreparation>>;
    if (!admitted || !rootLifetime)
        return Output::Failure("module.source_preparation_input", "An admitted proof and original root lifetime are required.");
    auto base = admitted->_template ? admitted->_template : admitted;
    auto reservation = base->_ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known,
        sizeof(ModuleSourcePreparation) + 128u, 0,
        {MakeTypeId("tye.module.source_binding"),
         (std::uint64_t{base->Owner().Module.Generation} << 32u) | base->Owner().Module.Index,
         base->Owner().CodeGeneration}});
    if (!reservation) return Output::Failure(reservation.GetError());
    auto charged = reservation.Value().Commit();
    if (!charged) return Output::Failure(charged.GetError());
    try {
        auto result = std::shared_ptr<ModuleSourcePreparation>(new ModuleSourcePreparation());
        result->_ledger = base->_ledger;
        result->_template = std::move(base);
        result->_rootLifetime = std::move(rootLifetime);
        result->_bindingBudget = std::move(reservation).Value();
        return Output::Success(std::move(result));
    } catch (...) {
        return Output::Failure("module.source_preparation_allocation_failed", "Source binding failed without an executable object.");
    }
}

Result<ModuleSourcePreparation::ObjectRequest> ModuleSourcePreparation::PrepareObject(
    std::shared_ptr<const ModuleSourcePreparation> proof, std::uint32_t kind, std::uint64_t id) {
    using Output = Result<ObjectRequest>;
    if (!proof || (kind != TYE_PLAN_OBJECT_CONTROL && kind != TYE_PLAN_OBJECT_SYSTEM && kind != TYE_PLAN_OBJECT_LAUNCHER))
        return Output::Failure("module.source_object_invalid", "An admitted Control, System or Launcher proof is required.");
    const auto* selected = proof->Selection(kind, id);
    if (!selected)
        return Output::Failure("module.source_object_unavailable", "The object has no selected Source.");
    const bool locationOnly = selected->Source == TYE_LOCATION_SOURCE_NONE &&
        proof->Descriptor().Location &&
        std::any_of(proof->Descriptor().Location->Objects.begin(),
            proof->Descriptor().Location->Objects.end(), [&](const auto& rule) {
                return rule.ObjectKind == kind && rule.ObjectType == id;
            });
    if (!locationOnly && selected->Source != TYE_LOCATION_SOURCE_PLACEMENT1 &&
        selected->Source != TYE_LOCATION_SOURCE_PLAN1)
        return Output::Failure("module.source_object_unavailable", "The object has no selected Source.");
    const auto find = [&](const auto& objects) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < objects.size(); ++i) {
            const auto objectId = [&] {
                if constexpr (requires { objects[i].Launcher; }) return objects[i].Launcher;
                else return objects[i].Type;
            }();
            if (objectId == id && objects[i].Plan.Role ==
                    (locationOnly ? TYE_PLAN_ROLE_NONE : TYE_PLAN_ROLE_PLAN) &&
                objects[i].Plan.Budget == proof->Budget()) return i;
        }
        return {};
    };
    const auto index = kind == TYE_PLAN_OBJECT_CONTROL ? find(proof->Descriptor().Controls) :
        kind == TYE_PLAN_OBJECT_SYSTEM ? find(proof->Descriptor().Systems) : find(proof->Descriptor().Launchers);
    if (!index) return Output::Failure("module.source_object_unavailable", "A matching PLAN object and original budget are required.");
    return Output::Success(ObjectRequest(std::move(proof), kind, id, *index));
}

const ModuleSourcePreflight::Selection* ModuleSourcePreparation::ObjectRequest::Selected() const noexcept {
    return _proof ? _proof->Selection(_kind, _id) : nullptr;
}
const ControlDescriptorSnapshot* ModuleSourcePreparation::ObjectRequest::Control() const noexcept {
    return _proof && _kind == TYE_PLAN_OBJECT_CONTROL ? &_proof->Descriptor().Controls[_index] : nullptr;
}
const SystemDescriptorSnapshot* ModuleSourcePreparation::ObjectRequest::System() const noexcept {
    return _proof && _kind == TYE_PLAN_OBJECT_SYSTEM ? &_proof->Descriptor().Systems[_index] : nullptr;
}
const LauncherDescriptorSnapshot* ModuleSourcePreparation::ObjectRequest::Launcher() const noexcept {
    return _proof && _kind == TYE_PLAN_OBJECT_LAUNCHER ? &_proof->Descriptor().Launchers[_index] : nullptr;
}

const ModuleSourcePreflight::Selection* ModuleSourcePreparation::Selection(
    std::uint32_t kind, std::uint64_t id) const noexcept {
    if (_template) return _template->Selection(kind, id);
    const auto key = std::pair{kind, id};
    const auto found = std::lower_bound(_preflight.Selections.begin(), _preflight.Selections.end(), key,
        [](const auto& value, const auto& wanted) { return std::pair{value.Kind, value.Id} < wanted; });
    return found != _preflight.Selections.end() && found->Kind == kind && found->Id == id ? &*found : nullptr;
}

}  // namespace tye::service

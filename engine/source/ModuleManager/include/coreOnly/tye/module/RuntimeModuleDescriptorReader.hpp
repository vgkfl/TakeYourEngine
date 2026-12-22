#ifndef TYE_CORE_MODULE_MANAGER_SERVICE_RUNTIME_MODULE_DESCRIPTOR_READER_HPP
#define TYE_CORE_MODULE_MANAGER_SERVICE_RUNTIME_MODULE_DESCRIPTOR_READER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifest.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>

namespace tye::service {

// Host-owned, non-executable declaration proof. No borrowed module pointers or
// callbacks escape preflight. This is not a descriptor, grant or load permit.
struct ModuleSourcePreflight final {
    struct Selection {
        std::uint32_t Kind = 0;
        std::uint64_t Id = 0;
        std::uint32_t Source = TYE_LOCATION_SOURCE_NONE;
    };
    BudgetReservation MetadataReservation;
    BudgetReservation GenerationFloorReservation;
    std::shared_ptr<ModulePlanBudgetState> Budget;
    ModuleGenerationOwner Owner;
    std::uint64_t DeclarationIdentity = 0, PlacementIdentity = 0;
    std::uint64_t GenerationFloorBytes = 0;
    std::uint32_t GenerationFloorRecords = 0;
    std::optional<TyeLocationSourceDeclarationV1> SourceDeclaration;
    std::vector<TyeLocationObjectRuleV1> Objects;
    std::vector<TyeLocationSourceObjectV1> SourceObjects;
    std::vector<Selection> Selections;

    Result<std::shared_ptr<ModulePlanBudgetState>> TransferGenerationBudget() {
        if (!Budget)
            return Result<std::shared_ptr<ModulePlanBudgetState>>::Failure(
                "module.plan_floor_invalid", "Preflight budget has already been transferred.");
        auto adopted = Budget->AdoptGenerationFloor(GenerationFloorReservation,
            GenerationFloorBytes, GenerationFloorRecords);
        if (!adopted) return Result<std::shared_ptr<ModulePlanBudgetState>>::Failure(adopted.GetError());
        return Result<std::shared_ptr<ModulePlanBudgetState>>::Success(std::move(Budget));
    }
};

Result<ModuleSourcePreflight> PreflightModuleSources(
    const TyeModuleRootV15& root, BudgetLedger& ledger,
    ModuleGenerationOwner owner);

Result<std::uint64_t> MeasureRuntimeModuleMetadata(
    const TyeRuntimeMetadataV2& descriptor,
    std::uint64_t maximumBytes, std::uint32_t maximumRecords);

Result<ModuleDescriptorSnapshot> CopyRuntimeModuleDescriptor(
    const abi::RuntimeModuleDescriptor& descriptor);
Result<ModuleDescriptorSnapshot> CopyRuntimeModuleDescriptor(
    const TyeRuntimeMetadataV2& descriptor,
    std::span<const TyeModuleProtocolEntryV1> protocols,
    const TyeObjectPlanProtocolV1* plan,
    const abi::LocationManifestV1* location = nullptr);
Result<void> ValidateRuntimeDescriptorMatchesManifest(
    const ModuleDescriptorSnapshot& descriptor,
    const ModuleManifest& manifest);

// Consumes the already admitted preflight's location value arrays. The caller
// keeps the original root instance/directory alive throughout this operation.
// A missing Manifest preserves the existing loader's rejection-only path;
// it does not grant permission to prepare an object.
Result<ModuleDescriptorSnapshot> CopyPreflightModuleDescriptor(
    const TyeModuleRootV15& root, ModuleSourcePreflight& preflight,
    const ModuleManifest* manifest);

// Trusted producer: the same LoadedGeneration supplies root, owner, ledger,
// Manifest and its original root/instance lease. A non-null lifetime cannot by
// itself prove this provenance. This object must not be stored by that generation
// if the supplied lease owns the generation (which would create an owner cycle).
// No module-facing API, loaded-generation grant or executable Host is produced.
class ModuleSourcePreparation final {
public:
    // A value-sized request keeps the original proof, not a caller-authored
    // descriptor or a verified flag. World/scope admission remains its owner's
    // responsibility. No object, callback or publication is created here.
    class ObjectRequest final {
    public:
        const std::shared_ptr<const ModuleSourcePreparation>& Preparation() const noexcept { return _proof; }
        const ModuleSourcePreflight::Selection* Selected() const noexcept;
        const ControlDescriptorSnapshot* Control() const noexcept;
        const SystemDescriptorSnapshot* System() const noexcept;
        const LauncherDescriptorSnapshot* Launcher() const noexcept;
    private:
        friend class ModuleSourcePreparation;
        ObjectRequest(std::shared_ptr<const ModuleSourcePreparation> proof, std::uint32_t kind,
            std::uint64_t id, std::size_t index) : _proof(std::move(proof)), _kind(kind), _id(id), _index(index) {}
        std::shared_ptr<const ModuleSourcePreparation> _proof;
        std::uint32_t _kind;
        std::uint64_t _id;
        std::size_t _index;
    };
    static Result<ObjectRequest> PrepareObject(std::shared_ptr<const ModuleSourcePreparation>,
        std::uint32_t kind, std::uint64_t id);
    static Result<std::shared_ptr<const ModuleSourcePreparation>> Create(
        const TyeModuleRootV15& root, const ModuleManifest& manifest,
        ModuleGenerationOwner owner, std::shared_ptr<BudgetLedger> ledger,
        std::shared_ptr<const void> rootLifetime,
        std::span<const HostInterfaceContract> hostInterfaces = {});
    static Result<std::shared_ptr<const ModuleSourcePreparation>> BindRootLifetime(
        std::shared_ptr<const ModuleSourcePreparation> admitted,
        std::shared_ptr<const void> rootLifetime);
    ModuleSourcePreparation(const ModuleSourcePreparation&) = delete;
    ModuleSourcePreparation& operator=(const ModuleSourcePreparation&) = delete;
    const ModuleDescriptorSnapshot& Descriptor() const noexcept { return _template ? _template->Descriptor() : _descriptor; }
    ModuleGenerationOwner Owner() const noexcept { return _template ? _template->Owner() : _preflight.Owner; }
    const ModuleSourcePreflight::Selection* Selection(std::uint32_t kind, std::uint64_t id) const noexcept;
    const std::shared_ptr<ModulePlanBudgetState>& Budget() const noexcept { return _template ? _template->Budget() : _budget; }
    const std::shared_ptr<const void>& RootLifetime() const noexcept { return _rootLifetime; }
    const TyeObjectPlanProtocolV1* OldSource() const noexcept { return _template ? _template->OldSource() : (_hasOld ? &_old : nullptr); }
    const TyeLocationRequirementsV1* LocationSource() const noexcept { return _template ? _template->LocationSource() : (_hasLocation ? &_location : nullptr); }
private:
    ModuleSourcePreparation() = default;
    // Keep both original admissions through value/root deleters, and keep the
    // ledger through their refunds. Descriptor copies share the metadata owner.
    std::shared_ptr<BudgetLedger> _ledger;
    std::shared_ptr<const void> _metadataBudgetLifetime;
    BudgetReservation _bindingBudget;
    std::shared_ptr<const void> _rootLifetime;
    ModuleSourcePreflight _preflight;
    ModuleDescriptorSnapshot _descriptor;
    std::shared_ptr<ModulePlanBudgetState> _budget;
    TyeObjectPlanProtocolV1 _old{};
    TyeLocationRequirementsV1 _location{};
    bool _hasOld = false, _hasLocation = false;
    std::shared_ptr<const ModuleSourcePreparation> _template;
};

}  // namespace tye::service

#endif  // TYE_CORE_MODULE_MANAGER_SERVICE_RUNTIME_MODULE_DESCRIPTOR_READER_HPP

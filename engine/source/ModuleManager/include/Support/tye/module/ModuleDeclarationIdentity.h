#ifndef TYE_MODULE_DECLARATION_IDENTITY_H
#define TYE_MODULE_DECLARATION_IDENTITY_H

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>

/* Canonical declaration identity for already shape-checked, budget-admitted
 * inputs. No allocation, module callback execution, addresses, padding, output hashes,
 * BuildId, or Host selection/policy enter this identity. Sorting is logical:
 * source arrays remain immutable. Counts must be bounded before this call.
 * Caller scratch must be writable, aligned uint32_t storage disjoint from input
 * and output. Sorting uses O(N log N) comparisons, plus text comparison costs. */
static inline void TyeDeclarationAppend(uint64_t* hash, uint64_t value) {
    *hash = (*hash ^ value) * UINT64_C(1099511628211);
}
static inline void TyeDeclarationText(uint64_t* hash, TyeAbiStringView text) {
    uint64_t i;
    TyeDeclarationAppend(hash, text.Size);
    for (i = 0; i < text.Size; ++i) TyeDeclarationAppend(hash, (uint8_t)text.Data[i]);
}
static inline int TyeDeclarationCompareText(TyeAbiStringView a, TyeAbiStringView b) {
    uint64_t i, size = a.Size < b.Size ? a.Size : b.Size;
    for (i = 0; i < size; ++i) {
        if ((uint8_t)a.Data[i] < (uint8_t)b.Data[i]) return -1;
        if ((uint8_t)a.Data[i] > (uint8_t)b.Data[i]) return 1;
    }
    return a.Size < b.Size ? -1 : a.Size > b.Size;
}
/* One caller-owned index buffer is reused for every collection. Fields retain
 * their declared order and therefore need no sorting scratch. The byte query
 * only computes capacity; shape and Host budget admission precede allocation. */
static inline uint32_t TyeModuleDeclarationScratchBytesV2(
    const TyeRuntimeMetadataV2* metadata, uint32_t protocolCount, size_t* bytes) {
    uint32_t maximum = protocolCount, i;
    uint32_t counts[13];
    if (!metadata || !bytes) return 0;
    if (metadata->HostRequestCount > maximum) maximum = metadata->HostRequestCount;
    counts[0] = metadata->DependencyCount; counts[1] = metadata->HostServiceCount;
    counts[2] = metadata->DataTypeCount; counts[3] = metadata->ControlCount;
    counts[4] = metadata->SystemCount; counts[5] = metadata->HostPortCount;
    counts[6] = metadata->RequiredHostPortCount; counts[7] = metadata->LauncherCount;
    counts[8] = metadata->ResourceLoaderCount; counts[9] = metadata->CapabilityCount;
    counts[10] = metadata->AsyncPresent ? metadata->Async.RequiredFeatureCount : 0;
    counts[11] = metadata->AsyncPresent ? metadata->Async.OptionalFeatureCount : 0;
    counts[12] = protocolCount;
    for (i = 0; i < 13; ++i) if (counts[i] > maximum) maximum = counts[i];
    if ((uint64_t)maximum > (uint64_t)(SIZE_MAX / sizeof(uint32_t))) return 0;
    *bytes = (size_t)maximum * sizeof(uint32_t);
    return 1;
}
typedef int (*TyeDeclarationIndexCompare)(const void*, uint32_t, uint32_t);
static inline void TyeDeclarationSwapIndex(uint32_t* a, uint32_t* b) {
    uint32_t saved = *a; *a = *b; *b = saved;
}
static inline void TyeDeclarationSift(
    uint32_t* indices, uint32_t root, uint32_t count,
    const void* values, TyeDeclarationIndexCompare compare) {
    /* root < count/2 also prevents overflow in root*2+1. */
    while (root < count / 2) {
        uint32_t child = root * 2 + 1;
        if (child + 1 < count && compare(values, indices[child], indices[child + 1]) < 0) ++child;
        if (compare(values, indices[root], indices[child]) >= 0) return;
        TyeDeclarationSwapIndex(&indices[root], &indices[child]); root = child;
    }
}
static inline uint32_t TyeDeclarationSort(
    const void* values, uint32_t count, uint32_t* indices,
    TyeDeclarationIndexCompare compare) {
    uint32_t i;
    if (count && (!values || !indices)) return 0;
    for (i = 0; i < count; ++i) indices[i] = i;
    for (i = count / 2; i > 0; --i) TyeDeclarationSift(indices, i - 1, count, values, compare);
    for (i = count; i > 1; --i) {
        TyeDeclarationSwapIndex(&indices[0], &indices[i - 1]);
        TyeDeclarationSift(indices, 0, i - 1, values, compare);
    }
    for (i = 1; i < count; ++i)
        if (compare(values, indices[i - 1], indices[i]) == 0) return 0;
    return 1;
}
#define TYE_DECLARATION_NUMERIC_COMPARE(TYPE, KEY) \
    static inline int TyeDeclarationCompare##TYPE(const void* input, uint32_t a, uint32_t b) { \
        const TYPE* values = (const TYPE*)input; \
        return values[a].KEY < values[b].KEY ? -1 : values[a].KEY > values[b].KEY; \
    }
TYE_DECLARATION_NUMERIC_COMPARE(TyeModuleProtocolEntryV1, InterfaceId)
TYE_DECLARATION_NUMERIC_COMPARE(TyeAbiDataTypeDescriptor, Type)
TYE_DECLARATION_NUMERIC_COMPARE(TyeObjectDescriptorV2, Type)
TYE_DECLARATION_NUMERIC_COMPARE(TyeAbiHostPortDescriptor, Port)
TYE_DECLARATION_NUMERIC_COMPARE(TyeLauncherDescriptorV2, Launcher)
TYE_DECLARATION_NUMERIC_COMPARE(TyeAbiResourceLoaderDescriptor, Loader)
TYE_DECLARATION_NUMERIC_COMPARE(TyeAbiCapabilityDescriptor, Capability)
#undef TYE_DECLARATION_NUMERIC_COMPARE
static inline int TyeDeclarationCompareStrings(const void* input, uint32_t a, uint32_t b) {
    const TyeAbiStringView* values = (const TyeAbiStringView*)input;
    return TyeDeclarationCompareText(values[a], values[b]);
}
static inline int TyeDeclarationCompareHostRequests(const void* input, uint32_t a, uint32_t b) {
    const TyeHostRequestV1* values = (const TyeHostRequestV1*)input;
    int feature = TyeDeclarationCompareText(values[a].Feature, values[b].Feature);
    if (feature) return feature;
    if (values[a].InterfaceId != values[b].InterfaceId)
        return values[a].InterfaceId < values[b].InterfaceId ? -1 : 1;
    return values[a].Scope < values[b].Scope ? -1 : values[a].Scope > values[b].Scope;
}
/* Generic input shape, independent of the Host's feature/interface knowledge. */
static inline uint32_t TyeValidateHostRequestV1(const TyeHostRequestV1* value) {
    return value && value->StructSize == sizeof(*value) && value->RecordVersion == 1 &&
        value->RecordContractHash == TYE_HOST_REQUEST_HASH && value->Feature.Data && value->Feature.Size &&
        (value->Flags == TYE_PROTOCOL_REQUIRED || value->Flags == TYE_PROTOCOL_OPTIONAL) &&
        value->Scope && value->InterfaceId && value->ContractHash && value->InterfaceVersion &&
        value->MinimumPrefixSize >= sizeof(TyeHostTableHeaderV1) && value->Lifetime && !value->Reserved;
}
static inline int TyeDeclarationCompareDependencies(const void* input, uint32_t a, uint32_t b) {
    const TyeAbiDependencyDescriptor* values = (const TyeAbiDependencyDescriptor*)input;
    return TyeDeclarationCompareText(values[a].ModuleId, values[b].ModuleId);
}
static inline int TyeDeclarationCompareRequirements(const void* input, uint32_t a, uint32_t b) {
    const TyeAbiHostPortRequirementDescriptor* values = (const TyeAbiHostPortRequirementDescriptor*)input;
#define TYE_DECLARATION_COMPARE_FIELD(FIELD) \
    if (values[a].FIELD != values[b].FIELD) return values[a].FIELD < values[b].FIELD ? -1 : 1
    TYE_DECLARATION_COMPARE_FIELD(ConsumerObject);
    TYE_DECLARATION_COMPARE_FIELD(Port);
    TYE_DECLARATION_COMPARE_FIELD(Scope);
#undef TYE_DECLARATION_COMPARE_FIELD
    return 0;
}
static inline uint32_t TyeDeclarationStrings(
    uint64_t* hash, const TyeAbiStringView* values, uint32_t count, uint32_t* indices) {
    uint32_t i;
    if (!TyeDeclarationSort(values, count, indices, &TyeDeclarationCompareStrings)) return 0;
    TyeDeclarationAppend(hash, count);
    for (i = 0; i < count; ++i) TyeDeclarationText(hash, values[indices[i]]);
    return 1;
}
static inline void TyeDeclarationLifecycle(uint64_t* hash, const TyeObjectLifecycleV2* value) {
    TyeDeclarationAppend(hash, value->StructSize);
    TyeDeclarationAppend(hash, value->InterfaceVersion);
    TyeDeclarationAppend(hash, value->ContractHash);
    TyeDeclarationAppend(hash, value->Construct != NULL);
    TyeDeclarationAppend(hash, value->Destroy != NULL);
    TyeDeclarationAppend(hash, value->Bind != NULL);
    TyeDeclarationAppend(hash, value->PrepareQuiesce != NULL);
    TyeDeclarationAppend(hash, value->CommitQuiesce != NULL);
    TyeDeclarationAppend(hash, value->AbortQuiesce != NULL);
    TyeDeclarationAppend(hash, value->Capture != NULL);
    TyeDeclarationAppend(hash, value->Restore != NULL);
}

/* Each numeric-key collection is required to have unique IDs. Compound-key
 * collections are handled explicitly below. */
#define TYE_DECLARATION_SORTED_BEGIN(TYPE, VALUES, COUNT, KEY) \
    { const TYPE* values = (VALUES); uint32_t count = (COUNT), rank; \
      if (!TyeDeclarationSort(values, count, scratch, &TyeDeclarationCompare##TYPE)) return 0; \
      TyeDeclarationAppend(&hash, count); \
      for (rank = 0; rank < count; ++rank) { \
        const TYPE* value = &values[scratch[rank]];
#define TYE_DECLARATION_SORTED_END } }
#define TYE_DA(FIELD) TyeDeclarationAppend(&hash, value->FIELD)
#define TYE_DT(FIELD) TyeDeclarationText(&hash, value->FIELD)

static inline uint32_t TyeComputeModuleDeclarationV2(
    const TyeRuntimeMetadataV2* metadata,
    const TyeModuleProtocolEntryV1* protocols, uint32_t protocolCount,
    const TyePlanDeclarationV1* plan, uint32_t* scratch, size_t scratchBytes, uint64_t* output) {
    uint64_t hash = UINT64_C(1469598103934665603);
    uint32_t i, rank;
    size_t requiredBytes;
    if (!output || !TyeModuleDeclarationScratchBytesV2(metadata, protocolCount, &requiredBytes) ||
        scratchBytes < requiredBytes || (requiredBytes && !scratch)) return 0;
    TyeDeclarationAppend(&hash, TYE_MODULE_ROOT_VERSION);
    TyeDeclarationAppend(&hash, TYE_MODULE_ROOT_HASH);
    TyeDeclarationAppend(&hash, metadata->StructSize);
    TyeDeclarationAppend(&hash, metadata->InterfaceVersion);
    TyeDeclarationAppend(&hash, metadata->ContractHash);
    TyeDeclarationAppend(&hash, metadata->PackageRevision);
    TyeDeclarationAppend(&hash, metadata->Kind);
    TyeDeclarationText(&hash, metadata->ModuleId);
    TyeDeclarationText(&hash, metadata->DisplayName);
    TyeDeclarationText(&hash, metadata->Version);
    TYE_DECLARATION_SORTED_BEGIN(TyeModuleProtocolEntryV1, protocols, protocolCount, InterfaceId)
        TYE_DA(StructSize); TYE_DA(Flags); TYE_DA(InterfaceId); TYE_DA(ContractHash);
        TYE_DA(InterfaceVersion); TYE_DA(MinimumPrefixSize); TYE_DA(TableBytes);
        TYE_DA(Scope); TYE_DA(Lifetime); TYE_DA(Reserved);
    TYE_DECLARATION_SORTED_END
    TyeDeclarationAppend(&hash, metadata->DependencyCount);
    if (!TyeDeclarationSort(metadata->Dependencies, metadata->DependencyCount, scratch,
            &TyeDeclarationCompareDependencies)) return 0;
    for (rank = 0; rank < metadata->DependencyCount; ++rank) {
        {
            const TyeAbiDependencyDescriptor* value = &metadata->Dependencies[scratch[rank]];
            TYE_DA(StructSize); TYE_DT(ModuleId); TYE_DT(MinInclusive); TYE_DT(MaxExclusive);
        }
    }
    if (!TyeDeclarationStrings(&hash, metadata->HostServices, metadata->HostServiceCount, scratch)) return 0;
    TYE_DECLARATION_SORTED_BEGIN(TyeAbiDataTypeDescriptor, metadata->DataTypes, metadata->DataTypeCount, Type)
        uint32_t field;
        TYE_DA(StructSize); TYE_DA(DescriptorVersion); TYE_DA(ContractHash);
        TYE_DA(Type); TYE_DT(Name); TYE_DA(SchemaVersion); TYE_DA(Size);
        TYE_DA(Alignment); TYE_DA(Flags); TYE_DA(LayoutHash); TYE_DA(FieldCount);
        if (value->FieldCount && !value->Fields) return 0;
        /* Field order is part of the published layout declaration. */
        for (field = 0; field < value->FieldCount; ++field) {
            const TyeAbiFieldDescriptor* f = &value->Fields[field];
            TyeDeclarationAppend(&hash, f->StructSize); TyeDeclarationText(&hash, f->Name);
            TyeDeclarationAppend(&hash, f->Type); TyeDeclarationAppend(&hash, f->Offset);
            TyeDeclarationAppend(&hash, f->Size); TyeDeclarationAppend(&hash, f->ArrayExtent);
        }
    TYE_DECLARATION_SORTED_END
    for (i = 0; i != 2; ++i) {
        const TyeObjectDescriptorV2* objects = i ? metadata->Systems : metadata->Controls;
        uint32_t objectCount = i ? metadata->SystemCount : metadata->ControlCount;
        TyeDeclarationAppend(&hash, i ? TYE_PLAN_OBJECT_SYSTEM : TYE_PLAN_OBJECT_CONTROL);
        TYE_DECLARATION_SORTED_BEGIN(TyeObjectDescriptorV2, objects, objectCount, Type)
            TYE_DA(StructSize); TYE_DA(DescriptorVersion); TYE_DA(ContractHash); TYE_DA(Type);
            TYE_DT(Name); TYE_DA(Construction); TYE_DA(Scope); TYE_DA(AllowedAccess);
            TYE_DA(Size); TYE_DA(Alignment); TYE_DA(InterfaceVersion); TYE_DA(InterfaceSize);
            TyeDeclarationAppend(&hash, value->Interface != NULL);
            TYE_DA(PlanRole); TyeDeclarationLifecycle(&hash, &value->Lifecycle);
        TYE_DECLARATION_SORTED_END
    }
    TYE_DECLARATION_SORTED_BEGIN(TyeAbiHostPortDescriptor, metadata->HostPorts, metadata->HostPortCount, Port)
        TYE_DA(StructSize); TYE_DA(DescriptorVersion); TYE_DA(ContractHash); TYE_DA(Port);
        TYE_DT(Name); TYE_DA(ProviderObject); TYE_DA(Scope); TYE_DA(Multiplicity);
        TYE_DA(ContractVersion); TYE_DA(CommandFormatVersion); TYE_DA(CommandFormatHash);
    TYE_DECLARATION_SORTED_END
    /* Requirements may reuse a Port for different consumers. Normalize the
     * tuple (ConsumerObject, Port, Scope), never module table addresses. */
    TyeDeclarationAppend(&hash, metadata->RequiredHostPortCount);
    if (!TyeDeclarationSort(metadata->RequiredHostPorts, metadata->RequiredHostPortCount, scratch,
            &TyeDeclarationCompareRequirements)) return 0;
    for (rank = 0; rank < metadata->RequiredHostPortCount; ++rank) {
        {
            const TyeAbiHostPortRequirementDescriptor* value = &metadata->RequiredHostPorts[scratch[rank]];
            TYE_DA(StructSize); TYE_DA(DescriptorVersion); TYE_DA(ContractHash); TYE_DA(Port);
            TYE_DT(Name); TYE_DA(ConsumerObject); TYE_DA(Scope); TYE_DA(Policy);
            TYE_DA(ContractVersion); TYE_DA(CommandFormatVersion); TYE_DA(CommandFormatHash);
        }
    }
    TYE_DECLARATION_SORTED_BEGIN(TyeLauncherDescriptorV2, metadata->Launchers, metadata->LauncherCount, Launcher)
        TYE_DA(StructSize); TYE_DA(DescriptorVersion); TYE_DA(DescriptorHash);
        TYE_DA(Launcher); TYE_DA(Control); TYE_DT(Name); TYE_DA(BindingContractVersion);
        TYE_DA(Execution); TYE_DA(BindingContractHash); TYE_DA(RequiredPort);
        TYE_DA(Activation); TYE_DA(Construction); TYE_DA(Size); TYE_DA(Alignment);
        TYE_DA(PlanRole); TyeDeclarationLifecycle(&hash, &value->Lifecycle);
    TYE_DECLARATION_SORTED_END
    TYE_DECLARATION_SORTED_BEGIN(TyeAbiResourceLoaderDescriptor, metadata->ResourceLoaders, metadata->ResourceLoaderCount, Loader)
        TYE_DA(StructSize); TYE_DA(Priority); TYE_DA(Loader); TYE_DA(ResourceType);
        TYE_DT(Name); TYE_DA(ContractHash);
    TYE_DECLARATION_SORTED_END
    TYE_DECLARATION_SORTED_BEGIN(TyeAbiCapabilityDescriptor, metadata->Capabilities, metadata->CapabilityCount, Capability)
        TYE_DA(StructSize); TYE_DA(Version); TYE_DA(ContractHash); TYE_DA(Capability);
        TYE_DT(Name); TYE_DA(InterfaceSize);
        TyeDeclarationAppend(&hash, value->Interface != NULL);
    TYE_DECLARATION_SORTED_END
    TyeDeclarationAppend(&hash, metadata->AsyncPresent);
    if (metadata->AsyncPresent) {
        const TyeAsyncRequirementsV1* value = &metadata->Async;
        TYE_DA(StructSize); TYE_DA(Version); TYE_DA(ContractHash);
        TYE_DA(SynchronousFallback); TYE_DA(QueueDepth); TYE_DA(MaxAdmittedTasks);
        TYE_DA(MaxExecutingTasks); TYE_DA(MaxNestedDepth); TYE_DA(WorkBudgetBytes);
        TYE_DA(ResultBudgetBytes);
        if (!TyeDeclarationStrings(&hash, value->RequiredFeatures, value->RequiredFeatureCount, scratch) ||
            !TyeDeclarationStrings(&hash, value->OptionalFeatures, value->OptionalFeatureCount, scratch)) return 0;
    }
    {
        const TyeAbiRuntimeContractSummary* value = &metadata->Contracts;
        TYE_DA(StructSize); TYE_DA(SummaryVersion); TYE_DA(ContractHash);
        TYE_DA(ExportedControlCount); TYE_DA(ExportedControlHash);
        TYE_DA(ExportedSystemCount); TYE_DA(ExportedSystemHash);
        TYE_DA(ExportedHostPortCount); TYE_DA(ExportedHostPortHash);
        TYE_DA(RequiredHostPortCount); TYE_DA(RequiredHostPortHash);
        TYE_DA(LauncherPairingCount); TYE_DA(LauncherPairingHash);
    }
    TyeDeclarationAppend(&hash, plan != NULL);
    if (plan) {
        const TyePlanDeclarationV1* value = plan;
        TYE_DA(StructSize); TYE_DA(Version); TYE_DA(ContractHash); TYE_DA(ViewVersion);
        TYE_DA(ViewPrefixBytes); TYE_DA(ViewHash); TYE_DA(MinSourceSnapshotBytes);
        TYE_DA(MinGenerationPlanBytes); TYE_DA(MinSourceRecords); TYE_DA(MinGenerationRecords);
    }
    if ((metadata->HostRequests == NULL) != (metadata->HostRequestCount == 0)) return 0;
    for (i = 0; i < metadata->HostRequestCount; ++i)
        if (!TyeValidateHostRequestV1(&metadata->HostRequests[i])) return 0;
    if (!TyeDeclarationSort(metadata->HostRequests, metadata->HostRequestCount, scratch,
            &TyeDeclarationCompareHostRequests)) return 0;
    TyeDeclarationAppend(&hash, metadata->HostRequestCount);
    for (rank = 0; rank < metadata->HostRequestCount; ++rank) {
        const TyeHostRequestV1* value = &metadata->HostRequests[scratch[rank]];
        TYE_DA(StructSize); TYE_DA(RecordVersion); TYE_DA(RecordContractHash);
        TYE_DT(Feature); TYE_DA(Flags); TYE_DA(Scope); TYE_DA(InterfaceId);
        TYE_DA(ContractHash); TYE_DA(InterfaceVersion); TYE_DA(MinimumPrefixSize);
        TYE_DA(Lifetime); TYE_DA(Reserved);
    }
    *output = hash ? hash : 1;
    return 1;
}
static inline uint64_t TyeComputeModulePlanInputV2(uint64_t declaration) {
    uint64_t hash = TyeProtocolContractHash("tye.module.plan-input/2");
    TyeDeclarationAppend(&hash, declaration);
    return hash ? hash : 1;
}
#undef TYE_DA
#undef TYE_DT
#undef TYE_DECLARATION_SORTED_BEGIN
#undef TYE_DECLARATION_SORTED_END
#endif

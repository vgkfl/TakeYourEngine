#pragma once
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <WorldManager/include/Interface/tye/world/WorldContext.hpp>

namespace tye::transform {
class TransformDataBinding;

// ECS adaptation belongs to this package. Keep the original Transform lease.
// Each operation takes the caller's live
// ECS lease, avoiding a nested read borrow while that caller holds ECS Write.
// No private Transform/ECS storage pointer or descriptor is retained.
class TransformDataLease final {
public:
    TransformDataLease(TransformDataLease&&)=default;
    TransformDataLease& operator=(TransformDataLease&&)=default;
    TransformDataLease(const TransformDataLease&)=delete;
    TransformDataLease& operator=(const TransformDataLease&)=delete;

    std::uint32_t GetLocal(const ControlLease<ecs::EcsControlApi>& ecs,TyeEcsEntityV1 entity,TyeTransformTrsV3& output) const {
        if(!_transform || !ecs || ecs.Owner()!=_ecsOwner)return TYE_TRANSFORM_STALE_V3;
        const auto& t=_transform.Api();const auto& e=ecs.Api();
        if(!e.GetWorld)return TYE_TRANSFORM_INVALID_V3;
        return transform_ecs::WorldApi(t.World).GetLocal(t.GetWorld(_transform.Instance()),&e.Read,e.GetWorld(ecs.Instance()),entity,&output);
    }
    std::uint32_t GetWorld(const ControlLease<ecs::EcsControlApi>& ecs,TyeEcsEntityV1 entity,TyeTransformTrsV3& output) const {
        if(!_transform || !ecs || ecs.Owner()!=_ecsOwner)return TYE_TRANSFORM_STALE_V3;
        const auto& t=_transform.Api();const auto& e=ecs.Api();
        if(!e.GetWorld)return TYE_TRANSFORM_INVALID_V3;
        return transform_ecs::WorldApi(t.World).GetWorld(t.GetWorld(_transform.Instance()),&e.Read,e.GetWorld(ecs.Instance()),entity,&output);
    }
    std::uint32_t SetLocal(const ControlLease<ecs::EcsControlApi>& ecs,TyeEcsEntityV1 entity,const TyeTransformTrsV3& input) const {
        if(!_writable)return TYE_TRANSFORM_INVALID_V3;
        if(!_transform || !ecs || ecs.Owner()!=_ecsOwner)return TYE_TRANSFORM_STALE_V3;
        const auto& t=_transform.Api();const auto& e=ecs.Api();
        if(!e.GetWorld)return TYE_TRANSFORM_INVALID_V3;
        return transform_ecs::WorldApi(t.World).SetLocal(t.GetWorld(_transform.Instance()),&e.Read,e.GetWorld(ecs.Instance()),entity,&input);
    }
    std::uint32_t ComputeKeepWorldLocal(const TyeTransformTrsV3& desired,const TyeTransformTrsV3& parent,TyeTransformTrsV3& output) const {
        if(!_transform)return TYE_TRANSFORM_STALE_V3;
        const auto compute=_transform.Api().World.ComputeKeepWorldLocal;
        return compute?compute(&desired,&parent,&output):TYE_TRANSFORM_INVALID_V3;
    }

private:
    friend class TransformDataBinding;
    TransformDataLease(ControlLease<TransformControlApi> transform,
        ModuleGenerationOwner ecsOwner,bool writable)
        :_transform(std::move(transform)),_ecsOwner(ecsOwner),_writable(writable){}
    ControlLease<TransformControlApi> _transform;
    ModuleGenerationOwner _ecsOwner{};
    bool _writable=false;
};

class TransformDataBinding final {
public:
    Result<void> Bind(CommandBindContext& context,bool writable=false) {
        auto& world=context.Get<WorldContext>();
        auto transform=writable?context.Write(world.Get<TransformControlApi>()):context.Read(world.Get<TransformControlApi>());
        if(!transform)return Result<void>::Failure(transform.GetError());
        auto ecs=context.Read(world.Get<ecs::EcsControlApi>());
        if(!ecs)return Result<void>::Failure(ecs.GetError());
        auto* capabilities=static_cast<CapabilityContext*>(context.Resolve(StableTypeIdOf<CapabilityContext>()));
        if(!capabilities)return Result<void>::Failure("data.layout_catalog_missing","The exact layout catalog is unavailable.");
        const CapabilityRequirement requirement{DataLayoutCatalogApi::TyeCapabilityId,
            DataLayoutCatalogApi::TyeCapabilityVersion,sizeof(DataLayoutCatalogApi),DataLayoutCatalogApi::TyeCapabilityContractHash};
        auto provider=capabilities->AcquireDataForOwner(requirement,transform.Value().Owner());
        if(!provider)return Result<void>::Failure(provider.GetError());
        if(provider.Value().Owner!=transform.Value().Owner() || !provider.Value().Lifetime ||
            !provider.Value().Interface || provider.Value().InterfaceSize<sizeof(DataLayoutCatalogApi) ||
            provider.Value().Version<DataLayoutCatalogApi::TyeCapabilityVersion ||
            provider.Value().ContractHash!=DataLayoutCatalogApi::TyeCapabilityContractHash)
            return Result<void>::Failure("data.layout_catalog_owner_mismatch","Layout metadata must come from the bound Control generation.");
        const auto& api=*static_cast<const DataLayoutCatalogApi*>(provider.Value().Interface);
        if(api.StructSize<sizeof(api) || api.Reserved || !api.Describe)
            return Result<void>::Failure("data.layout_catalog_invalid","Incomplete layout catalog.");
        using Contract=generated_data_layout::Definition<TyeTransformTrsV3>;
        TyeDataLayoutV1 actual{};abi::ModuleError error{};
        if(!api.Describe(api.Context,Contract::Type,&actual,&error))
            return Result<void>::Failure(Error::FromBuffers(error.Code,error.Message,
                "data.layout_missing","The bound provider has no TRS contract."));
        auto prepared=PreparedDataLayout::Prepare(Contract::Layout,actual);
        if(!prepared)return Result<void>::Failure(prepared.GetError());
        _layout=std::move(prepared).Value();_writable=writable;
        _transform=std::move(transform).Value();_ecs=std::move(ecs).Value();
        return Result<void>::Success();
    }

    Result<TransformDataLease> Borrow(CommandRunContext& context) {
        if(!_layout.IsValid() || !_transform.IsValid() || !_ecs.IsValid())
            return Result<TransformDataLease>::Failure("data.layout_binding_missing","Bind a TRS contract before use.");
        auto transform=_writable?context.Write(_transform):context.Read(_transform);
        if(!transform)return Result<TransformDataLease>::Failure(transform.GetError());
        if(transform.Value().Owner()!=_transform.Owner())
            return Result<TransformDataLease>::Failure("data.layout_binding_stale","A Control generation changed.");
        const auto& t=transform.Value().Api();
        if(!t.GetWorld || !t.World.GetLocal || !t.World.GetWorld || !t.World.SetLocal ||
            t.World.StructSize<sizeof(t.World) || t.World.Version!=TYE_TRANSFORM_WORLD_API_VERSION_V4 ||
            t.World.ContractHash!=TYE_TRANSFORM_WORLD_API_HASH_V4)
            return Result<TransformDataLease>::Failure("data.layout_interface_stale","The borrowed Transform API differs from the binding.");
        return Result<TransformDataLease>::Success(TransformDataLease{
            std::move(transform).Value(),_ecs.Owner(),_writable});
    }

private:
    PreparedDataLayout _layout;
    ControlBinding<TransformControlApi> _transform;
    ControlBinding<ecs::EcsControlApi> _ecs;
    bool _writable=false;
};
} // namespace tye::transform

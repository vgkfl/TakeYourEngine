#ifndef TYE_ECS_MARKERS_HPP
#define TYE_ECS_MARKERS_HPP

#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>
#include <Ecs/include/Support/tye/ecs/EcsMarkerOperations.hpp>

namespace tye::ecs {

template<class... Markers> class EcsMarkerBinding;

template<class... Markers>
class EcsMarkerView final {
public:
    EcsMarkerView(const EcsMarkerView&) = delete;
    EcsMarkerView& operator=(const EcsMarkerView&) = delete;

    template<class T> std::uint32_t Add(TyeEcsEntityV1 entity) noexcept {
        CheckDeclared<T>();
        return QueueMarkerMembership(_lease.Api(), _world,
                                      EcsComponentTraits<T>::Type, entity, true);
    }
    template<class T> std::uint32_t Remove(TyeEcsEntityV1 entity) noexcept {
        CheckDeclared<T>();
        return QueueMarkerMembership(_lease.Api(), _world,
                                      EcsComponentTraits<T>::Type, entity, false);
    }
    template<class T> Result<bool> Has(TyeEcsEntityV1 entity) const {
        CheckDeclared<T>();
        std::uint32_t present = 0;
        if (!_lease.Api().Query.Contains || _lease.Api().Query.Contains(
                _world, EcsComponentTraits<T>::Type, entity, &present) != TYE_ECS_OK_V1)
            return Result<bool>::Failure("ecs.marker_read_failed",
                                         "The marker entity is unavailable.");
        return Result<bool>::Success(present != 0);
    }

private:
    friend class EcsMarkerBinding<Markers...>;
    template<class T> static constexpr void CheckDeclared() {
        static_assert((std::is_same_v<T, Markers> || ...),
                      "Declare the marker type in EcsMarkerBinding at Bind.");
    }
    explicit EcsMarkerView(ControlLease<EcsControlApi> lease)
        : _lease(std::move(lease)), _world(_lease.Api().GetWorld
            ? _lease.Api().GetWorld(_lease.Instance()) : nullptr) {}
    ControlLease<EcsControlApi> _lease;
    void* _world;
};

// Checks typed contracts once at Bind, with the catalog of the exact provider.
// A structural write uses the whole Control boundary, not just pool writes.
template<class... Markers>
class EcsMarkerBinding final {
    static_assert(sizeof...(Markers) > 0);
    static_assert((std::is_empty_v<Markers> && ...));
public:
    Result<void> Bind(CommandBindContext& context) {
        auto control = context.Write(context.Get<WorldContext>().Get<EcsControlApi>());
        if (!control) return Result<void>::Failure(control.GetError());
        auto* capabilities = static_cast<CapabilityContext*>(
            context.Resolve(StableTypeIdOf<CapabilityContext>()));
        if (!capabilities) return Result<void>::Failure("ecs.marker_catalog_missing",
                                                       "Marker binding needs its provider catalog.");
        const CapabilityRequirement requirement{EcsCatalogApi::TyeCapabilityId,
            EcsCatalogApi::TyeCapabilityVersion, sizeof(EcsCatalogApi),
            EcsCatalogApi::TyeCapabilityContractHash};
        auto proof = capabilities->AcquireDataForOwner(requirement, control.Value().Owner());
        if (!proof) return Result<void>::Failure(proof.GetError());
        const auto& lease = proof.Value();
        if (lease.Owner != control.Value().Owner() || !lease.Lifetime ||
            !lease.Interface || lease.InterfaceSize < sizeof(EcsCatalogApi) ||
            lease.Version < EcsCatalogApi::TyeCapabilityVersion ||
            lease.ContractHash != EcsCatalogApi::TyeCapabilityContractHash)
            return Result<void>::Failure("ecs.marker_catalog_invalid",
                                          "The marker catalog has a different provider contract.");
        const auto& catalog = *static_cast<const EcsCatalogApi*>(lease.Interface);
        if (catalog.StructSize < sizeof(catalog) || !catalog.Lookup)
            return Result<void>::Failure("ecs.marker_catalog_invalid", "Marker lookup is unavailable.");
        const auto matches = [&]<class T>() {
            EcsCatalogEntry entry{};
            return catalog.Lookup(EcsComponentTraits<T>::Type, &entry) == TYE_ECS_OK_V1 &&
                entry.Contract.TypeId == EcsComponentTraits<T>::Type &&
                entry.Contract.LayoutHash == EcsComponentTraits<T>::LayoutHash &&
                entry.Contract.Version == EcsComponentTraits<T>::Version &&
                entry.Contract.ElementBytes == 0 && entry.ElementAlignment == 1 &&
                entry.Kind >= TYE_ECS_COMPONENT_MARKER_V1 &&
                entry.Kind <= TYE_ECS_COMPONENT_LAYER_V1;
        };
        if (!(matches.template operator()<Markers>() && ...))
            return Result<void>::Failure("ecs.marker_contract_mismatch",
                                          "A marker is absent or has a different compiled contract.");
        _control = std::move(control).Value();
        return Result<void>::Success();
    }

    template<class Callback>
    Result<void> WithMarkers(CommandRunContext& context, Callback&& callback) {
        static_assert(std::is_void_v<std::invoke_result_t<Callback&, EcsMarkerView<Markers...>&>>);
        auto lease = context.Write(_control);
        if (!lease) return Result<void>::Failure(lease.GetError());
        try {
            EcsMarkerView<Markers...> markers(std::move(lease).Value());
            if (!markers._world) return Result<void>::Failure("ecs.marker_world_missing",
                                                              "The ECS Control has no World.");
            std::forward<Callback>(callback)(markers);
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure("ecs.marker_callback_failed", "The marker callback failed.");
        }
    }
private:
    ControlBinding<EcsControlApi> _control;
};

} // namespace tye::ecs
#endif

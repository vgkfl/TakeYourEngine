#ifndef TYE_CORE_RESOURCE_DETAIL_RESOURCE_CODEC_HPP
#define TYE_CORE_RESOURCE_DETAIL_RESOURCE_CODEC_HPP

#include <vector>
#include <array>
#include <span>
#include <stdexcept>
#include <string>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceHostApiProvider.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceViewValidation.hpp>

namespace tye::detail {

// Host-local metadata/dispatch object. All native operations use the negotiated
// C table; neither a virtual reader/writer nor a C++ adapter crosses the DSO.
class ResourceCodec final {
public:
    static std::shared_ptr<ResourceCodec> Create(TyeResourceCodecV1 api,
        const void* nativeType = nullptr, ModuleGenerationOwner nativeOwner = {},
        ResourceCodeOwnerTicket ownerTicket = {}, std::span<const TyeResourceViewContractV1> views = {}) {
        // Metadata has a separate value allocation. Weak observation of the
        // shared control block cannot retain storage beyond its original owner.
        return std::shared_ptr<ResourceCodec>(new ResourceCodec(api, nativeType, nativeOwner,
            std::move(ownerTicket), views));
    }
    explicit ResourceCodec(TyeResourceCodecV1 api,
                           const void* nativeType = nullptr,
                           ModuleGenerationOwner nativeOwner = {},
                           ResourceCodeOwnerTicket ownerTicket = {},
                           std::span<const TyeResourceViewContractV1> views = {})
        : _api(api), _nativeType(nativeType), _nativeOwner(nativeOwner),
          _ownerTicket(std::move(ownerTicket)),
          _runtimeName(resource_boundary::View(api.RuntimeName)),
          _stableName(resource_boundary::View(api.StableName)) {
        if (!ValidViewContracts(views)) throw std::invalid_argument("Invalid resource view contracts.");
        std::copy(views.begin(), views.end(), _views.begin());
        _viewCount = views.size();
        _fieldNames.reserve(api.FieldCount);
        for (std::uint32_t i = 0; i < api.FieldCount; ++i)
            _fieldNames.emplace_back(resource_boundary::View(api.Fields[i].Name));
        for (std::uint32_t i = 0; i < api.FieldCount; ++i) {
            _fields.push_back({{_fieldNames[i].data(), _fieldNames[i].size()}, api.Fields[i].Type});
        }
        _api.RuntimeName = {_runtimeName.data(), _runtimeName.size()};
        _api.StableName = {_stableName.data(), _stableName.size()};
        // Metadata no longer reads module storage after registration returns.
        _api.Fields = nullptr;
    }
    ResourceCodec(const ResourceCodec&) = delete;
    ResourceCodec& operator=(const ResourceCodec&) = delete;
    [[nodiscard]] std::shared_ptr<ResourceCodec> ForCandidate(ResourceCodeOwnerTicket ticket) const {
        auto api = _api;
        std::vector<TyeResourceFieldV1> fields;
        fields.reserve(_fields.size());
        for (const auto& field : _fields)
            fields.push_back({{field.Name.Data, field.Name.Size}, field.Type});
        api.Fields = fields.data();
        return Create(api, _nativeType, _nativeOwner, std::move(ticket),
            std::span<const TyeResourceViewContractV1>(_views.data(), _viewCount));
    }
    [[nodiscard]] Result<std::shared_ptr<void>> PinObject(std::shared_ptr<void> metadata) const {
        if (!_ownerTicket.Acquire) return Result<std::shared_ptr<void>>::Success(std::move(metadata));
        auto pin = _ownerTicket.Pin(ResourceCodeUse::Object);
        if (!pin) return Result<std::shared_ptr<void>>::Failure(pin.GetError());
        struct Lifetime final {
            std::shared_ptr<const void> Code;
            std::shared_ptr<void> Metadata;
        };
        try {
            return Result<std::shared_ptr<void>>::Success(
                std::make_shared<Lifetime>(Lifetime{std::move(pin).Value(), std::move(metadata)}));
        } catch (...) {
            return Result<std::shared_ptr<void>>::Failure("resource.codec_pin_allocation_failed", "Codec object lifetime allocation failed.");
        }
    }
    [[nodiscard]] bool AllowsNative(const void* localType,
                                     ModuleGenerationOwner actualOwner) const noexcept {
        return localType != nullptr && _nativeType == localType &&
               _nativeOwner == actualOwner;
    }
    [[nodiscard]] TypeId Type() const noexcept { return _api.Encoding.StableType; }
    [[nodiscard]] ModuleGenerationOwner ProviderOwner() const noexcept { return _ownerTicket.Owner; }
    [[nodiscard]] const TyeResourceViewContractV1* View(const TyeResourceViewKeyV1& key) const noexcept {
        for (std::size_t i = 0; i < _viewCount; ++i) if (SameViewKey(_views[i].Key, key)) return &_views[i];
        return nullptr;
    }
    [[nodiscard]] bool PreservesViews(const ResourceCodec& previous) const noexcept {
        for (std::size_t i = 0; i < previous._viewCount; ++i) {
            const auto& old = previous._views[i];
            const auto* next = View(old.Key);
            if (!next || next->ArrayCount != old.ArrayCount) return false;
            for (std::uint32_t j = 0; j < old.ArrayCount; ++j)
                if (!SameViewLayout(next->Arrays[j], old.Arrays[j])) return false;
        }
        return true;
    }
    [[nodiscard]] std::size_t Size() const noexcept { return static_cast<std::size_t>(_api.NativeSize); }
    [[nodiscard]] std::size_t Alignment() const noexcept { return static_cast<std::size_t>(_api.NativeAlignment); }
    [[nodiscard]] ResourceSchemaView Schema() const noexcept {
        const auto& e = _api.Encoding;
        return {{_api.StableName.Data, static_cast<std::size_t>(_api.StableName.Size)},
            e.SchemaVersion, e.SchemaLayoutHash, _fields.data(),
            static_cast<std::uint32_t>(_fields.size()),
            {e.SerializationVersion, e.SerializationHash, e.ProducerLayoutHash,
             static_cast<ResourceSerializationPortability>(e.Portability)}};
    }
    std::uint32_t Decode(TyeResourceBytes bytes, std::uint32_t version,
                         void** object, ResourceModuleError* error) const noexcept {
        return _api.Decode(_api.Context, bytes, version, object, error);
    }
    std::uint32_t Clone(const void* object, void** copy, ResourceModuleError* error) const noexcept {
        return _api.Clone(_api.Context, object, copy, error);
    }
    std::uint32_t Serialize(const void* object, ResourceWriter& writer,
                            ResourceModuleError* error) const noexcept {
        struct Output { ResourceWriter& Writer; bool Failed = false; } output{writer};
        const TyeResourceByteSinkV1 sink{sizeof(TyeResourceByteSinkV1), 0, &output,
            [](void* context, TyeResourceBytes bytes, TyeResourceError*) -> std::uint32_t {
                auto& target = *static_cast<Output*>(context);
                if (target.Failed) return 0;
                target.Failed = !resource_boundary::Range(bytes.Data, bytes.Size) ||
                    !target.Writer.WriteBytes(bytes.Data, static_cast<std::size_t>(bytes.Size));
                return target.Failed ? 0u : 1u;
            }};
        return _api.Encode(_api.Context, object, &sink, error) != 0 && !output.Failed ? 1u : 0u;
    }
    void Destroy(void* object) const noexcept { _api.Destroy(_api.Context, object); }
private:
    TyeResourceCodecV1 _api;
    const void* _nativeType = nullptr;
    ModuleGenerationOwner _nativeOwner;
    ResourceCodeOwnerTicket _ownerTicket;
    std::string _runtimeName;
    std::string _stableName;
    std::vector<std::string> _fieldNames;
    std::vector<ResourceFieldSchema> _fields;
    std::array<TyeResourceViewContractV1, TYE_ABI_RESOURCE_VIEW_MAX_CONTRACTS> _views{};
    std::size_t _viewCount = 0;
};

} // namespace tye::detail
#endif

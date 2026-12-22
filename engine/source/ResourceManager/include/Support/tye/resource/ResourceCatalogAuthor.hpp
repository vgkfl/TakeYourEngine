#ifndef TYE_RESOURCE_CATALOG_AUTHOR_HPP
#define TYE_RESOURCE_CATALOG_AUTHOR_HPP

#include <limits>
#include <array>
#include <memory>
#include <new>
#include <vector>
#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::resource_author {

// This object and its C++ adapter are strictly local to the author DSO.
// Only Api() is published. No virtual interface crosses the C boundary.
class CatalogCodec final {
public:
    CatalogCodec(const IResourceData& local, RuntimeTypeRequest runtime,
                 ResourceStringView stableName) : _local(local) {
        const auto schema = local.Schema();
        for (std::uint32_t i = 0; i < schema.FieldCount; ++i) {
            _fields.push_back({{schema.Fields[i].Name.Data, schema.Fields[i].Name.Size},
                               schema.Fields[i].Type});
        }
        _api = {sizeof(_api), 0,
            {runtime.CompilerTypeName.Data, runtime.CompilerTypeName.Size}, runtime.Key,
            local.Size(), local.Alignment(), {stableName.Data, stableName.Size},
            {sizeof(TyeResourceEncodingV1), schema.Version, local.Type(), schema.LayoutHash,
             schema.Serialization.FormatVersion, static_cast<std::uint32_t>(schema.Serialization.Portability),
             schema.Serialization.ContractHash, schema.Serialization.RuntimeLayoutHash},
            _fields.data(), static_cast<std::uint32_t>(_fields.size()), 0, this,
            Decode, Clone, Encode, Destroy};
    }
    CatalogCodec(const CatalogCodec&) = delete;
    CatalogCodec& operator=(const CatalogCodec&) = delete;
    [[nodiscard]] TyeResourceCodecV1 Api() const noexcept { return _api; }

private:
    class Reader final : public ResourceReader {
    public:
        Reader(TyeResourceBytes bytes, std::uint32_t version) : _bytes(bytes), _version(version) {}
        bool ReadBytes(void* target, std::size_t size) noexcept override {
            if (size > _bytes.Size - _position || (size != 0 && target == nullptr)) return false;
            if (size != 0) std::memcpy(target, static_cast<const std::byte*>(_bytes.Data) + _position, size);
            _position += size;
            return true;
        }
        std::size_t Remaining() const noexcept override { return static_cast<std::size_t>(_bytes.Size - _position); }
        std::uint32_t SourceSchemaVersion() const noexcept override { return _version; }
    private:
        TyeResourceBytes _bytes;
        std::size_t _position = 0;
        std::uint32_t _version;
    };
    class Writer final : public ResourceWriter {
    public:
        Writer(const TyeResourceByteSinkV1& sink, TyeResourceError* error) : _sink(sink), _error(error) {}
        bool WriteBytes(const void* bytes, std::size_t size) noexcept override {
            if (_failed) return false;
            _failed = _sink.Write(_sink.Context, {bytes, size}, _error) == 0;
            return !_failed;
        }
        bool Failed() const noexcept { return _failed; }
    private:
        const TyeResourceByteSinkV1& _sink;
        TyeResourceError* _error;
        bool _failed = false;
    };
    static std::uint32_t Decode(void* context, TyeResourceBytes bytes, std::uint32_t version,
                                void** output, TyeResourceError* error) noexcept {
        if (output == nullptr) return 0;
        *output = nullptr;
        if (!resource_boundary::Range(bytes.Data, bytes.Size)) return 0;
        const auto& self = *static_cast<CatalogCodec*>(context);
        void* storage = nullptr;
        try {
            storage = ::operator new(self._local.Size(), std::align_val_t(self._local.Alignment()));
            Reader reader(bytes, version);
            if (self._local.Deserialize(reader, {storage, self._local.Size(), self._local.Alignment()}, error) == 0) {
                ::operator delete(storage, std::align_val_t(self._local.Alignment()));
                return 0;
            }
            if (reader.Remaining() != 0) {
                self._local.Destroy(storage);
                ::operator delete(storage, std::align_val_t(self._local.Alignment()));
                SetResourceModuleError(error, "resource.deserialize_trailing_bytes", "The owner did not consume the entire payload.");
                return 0;
            }
            *output = storage;
            return 1;
        } catch (...) {
            if (storage != nullptr) ::operator delete(storage, std::align_val_t(self._local.Alignment()));
            SetResourceModuleError(error, "resource.object_allocation_failed", "Owner storage allocation failed.");
            return 0;
        }
    }
    static std::uint32_t Clone(void* context, const void* object, void** output,
                               TyeResourceError* error) noexcept {
        if (output == nullptr) return 0;
        *output = nullptr;
        if (object == nullptr) return 0;
        const auto& self = *static_cast<CatalogCodec*>(context);
        void* storage = nullptr;
        try {
            storage = ::operator new(self._local.Size(), std::align_val_t(self._local.Alignment()));
            if (self._local.CopyConstruct(object, {storage, self._local.Size(), self._local.Alignment()}, error) == 0) {
                ::operator delete(storage, std::align_val_t(self._local.Alignment()));
                return 0;
            }
            *output = storage;
            return 1;
        } catch (...) {
            if (storage != nullptr) ::operator delete(storage, std::align_val_t(self._local.Alignment()));
            SetResourceModuleError(error, "resource.object_allocation_failed", "Owner clone allocation failed.");
            return 0;
        }
    }
    static std::uint32_t Encode(void* context, const void* object,
                                const TyeResourceByteSinkV1* sink, TyeResourceError* error) noexcept {
        if (object == nullptr || sink == nullptr || sink->StructSize < sizeof(*sink) ||
            sink->Reserved != 0 || sink->Write == nullptr) return 0;
        Writer writer(*sink, error);
        const auto& self = *static_cast<CatalogCodec*>(context);
        return self._local.Serialize(object, writer, error) != 0 && !writer.Failed() ? 1u : 0u;
    }
    static void Destroy(void* context, void* object) noexcept {
        if (object == nullptr) return;
        const auto& self = *static_cast<CatalogCodec*>(context);
        self._local.Destroy(object);
        ::operator delete(object, std::align_val_t(self._local.Alignment()));
    }
    const IResourceData& _local;
    std::vector<TyeResourceFieldV1> _fields;
    TyeResourceCodecV1 _api{};
};

struct LocalCatalogEntry final {
    const IResourceData* Codec;
    RuntimeTypeRequest RuntimeType;
    ResourceStringView StableName;
};

template <std::size_t N>
class Catalog final {
public:
    explicit Catalog(const std::array<LocalCatalogEntry, N>& entries) {
        for (std::size_t i = 0; i < N; ++i) {
            _codecs[i] = std::make_unique<CatalogCodec>(*entries[i].Codec,
                entries[i].RuntimeType, entries[i].StableName);
            _entries[i] = _codecs[i]->Api();
        }
    }
    static std::uint32_t Publish(TyeResourceCatalogV1* output, TyeResourceError* error,
                                 TyeResourceString id, TyeResourceString build,
                                 const std::array<LocalCatalogEntry, N>& entries) noexcept {
        if (output == nullptr || output->StructSize < sizeof(*output)) return 0;
        try {
            auto catalog = std::make_unique<Catalog>(entries);
            *output = {sizeof(*output), TYE_RESOURCE_CATALOG_VERSION, TYE_RESOURCE_CATALOG_HASH,
                id, build, catalog->_entries.data(), static_cast<std::uint32_t>(N), 0, catalog.get(),
                [](void* context) { delete static_cast<Catalog*>(context); }};
            catalog.release();
            return 1;
        } catch (...) {
            *output = {};
            SetResourceModuleError(error, "resource.catalog_allocation_failed", "Catalog owner allocation failed.");
            return 0;
        }
    }
private:
    std::array<std::unique_ptr<CatalogCodec>, N> _codecs;
    std::array<TyeResourceCodecV1, N> _entries{};
};

} // namespace tye::resource_author
#endif

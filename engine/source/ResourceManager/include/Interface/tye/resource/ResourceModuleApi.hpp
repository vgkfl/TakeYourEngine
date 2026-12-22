#ifndef TYE_RESOURCE_RESOURCE_MODULE_API_HPP
#define TYE_RESOURCE_RESOURCE_MODULE_API_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/common/DataLayout.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>

#if defined(_WIN32)
#define TYE_RESOURCE_EXPORT extern "C" __declspec(dllexport)
#else
#define TYE_RESOURCE_EXPORT \
    extern "C" __attribute__((visibility("default")))
#endif

namespace tye {

using RuntimeTypeKey = std::uint64_t;

inline constexpr const char* ResourceDataCatalogEntryPoint =
    TYE_RESOURCE_CATALOG_ENTRY;
inline constexpr const char* ResourceImporterEntryPoint =
    TYE_RESOURCE_IMPORTER_ENTRY;
inline constexpr std::size_t ResourceErrorCodeCapacity = 64;
inline constexpr std::size_t ResourceErrorMessageCapacity = 384;

struct ResourceStringView final {
    const char* Data = nullptr;
    std::size_t Size = 0;

    [[nodiscard]] std::string_view View() const noexcept {
        return Data == nullptr ? std::string_view{} : std::string_view(Data, Size);
    }
};

struct ResourceByteView final {
    const std::byte* Data = nullptr;
    std::size_t Size = 0;
};

using ResourceModuleError = TyeResourceError;

inline void SetResourceModuleError(
    ResourceModuleError* error,
    std::string_view code,
    std::string_view message) noexcept {
    if (error == nullptr) {
        return;
    }
    *error = {};
    const auto codeSize = std::min(code.size(), ResourceErrorCodeCapacity - 1);
    const auto messageSize =
        std::min(message.size(), ResourceErrorMessageCapacity - 1);
    std::memcpy(error->Code, code.data(), codeSize);
    std::memcpy(error->Message, message.data(), messageSize);
}

template <typename T>
consteval std::string_view RuntimeTypeName() noexcept {
#if defined(_MSC_VER)
    constexpr std::string_view signature = __FUNCSIG__;
    constexpr std::string_view prefix = "RuntimeTypeName<";
    const auto begin = signature.find(prefix) + prefix.size();
    const auto end = signature.find(">(void)", begin);
#else
    constexpr std::string_view signature = __PRETTY_FUNCTION__;
    constexpr std::string_view prefix = "T = ";
    const auto begin = signature.find(prefix) + prefix.size();
    const auto semicolon = signature.find(';', begin);
    const auto bracket = signature.find(']', begin);
    const auto end = semicolon == std::string_view::npos ? bracket : semicolon;
#endif
    return signature.substr(begin, end - begin);
}

struct RuntimeTypeRequest final {
    RuntimeTypeKey Key = 0;
    ResourceStringView CompilerTypeName;
    std::size_t Size = 0;
    std::size_t Alignment = 0;
};

template <typename T>
[[nodiscard]] constexpr RuntimeTypeRequest RuntimeTypeRequestOf() noexcept {
    using Value = std::remove_cvref_t<T>;
    static_assert(std::is_object_v<Value> && !std::is_pointer_v<Value>);
    constexpr auto name = RuntimeTypeName<Value>();
    return RuntimeTypeRequest{
        MakeTypeId(name),
        ResourceStringView{name.data(), name.size()},
        sizeof(Value),
        alignof(Value),
    };
}

struct ResourceFieldSchema final {
    ResourceStringView Name;
    TypeId Type = 0;
};

enum class ResourceSerializationPortability : std::uint8_t {
    TargetAbiBound = 0,
    Portable = 1,
};

struct ResourceSerializationContract final {
    std::uint32_t FormatVersion = 1;
    std::uint64_t ContractHash = 0;
    std::uint64_t RuntimeLayoutHash = 0;
    ResourceSerializationPortability Portability =
        ResourceSerializationPortability::TargetAbiBound;
};

struct ResourceLayoutField final {
    TypeId Name = 0;
    TypeId Type = 0;
    std::size_t Offset = 0;
    std::size_t Size = 0;
    std::size_t Alignment = 0;
};

[[nodiscard]] constexpr std::uint64_t MakeResourceRuntimeLayoutHash(
    TypeId type, std::uint32_t version, std::size_t bytes, std::size_t alignment,
    std::span<const ResourceLayoutField> fields) noexcept {
    return MakeDataLayoutHash(type, version, bytes, alignment, fields);
}

struct ResourceSchemaView final {
    ResourceStringView Name;
    std::uint32_t Version = 0;
    std::uint64_t LayoutHash = 0;
    const ResourceFieldSchema* Fields = nullptr;
    std::uint32_t FieldCount = 0;
    ResourceSerializationContract Serialization;
};

struct ResourceObjectStorage final {
    void* Data = nullptr;
    std::size_t Size = 0;
    std::size_t Alignment = 0;
};

class ResourceWriter {
public:
    virtual bool WriteBytes(const void* data, std::size_t size) noexcept = 0;

protected:
    ~ResourceWriter() = default;
};

class ResourceReader {
public:
    virtual bool ReadBytes(void* data, std::size_t size) noexcept = 0;
    [[nodiscard]] virtual std::size_t Remaining() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t SourceSchemaVersion() const noexcept = 0;

protected:
    ~ResourceReader() = default;
};

class IResourceData {
public:
    [[nodiscard]] virtual TypeId Type() const noexcept = 0;
    [[nodiscard]] virtual ResourceSchemaView Schema() const noexcept = 0;
    [[nodiscard]] virtual std::size_t Size() const noexcept = 0;
    [[nodiscard]] virtual std::size_t Alignment() const noexcept = 0;
    virtual std::uint32_t Serialize(
        const void* object,
        ResourceWriter& writer,
        ResourceModuleError* error) const noexcept = 0;
    virtual std::uint32_t Deserialize(
        ResourceReader& reader,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept = 0;
    virtual std::uint32_t CopyConstruct(
        const void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept = 0;
    virtual std::uint32_t MoveConstruct(
        void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept = 0;
    virtual void Destroy(void* object) const noexcept = 0;

protected:
    ~IResourceData() = default;
};

}  // namespace tye

#endif  // TYE_RESOURCE_RESOURCE_MODULE_API_HPP

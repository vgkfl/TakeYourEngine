#ifndef TYE_RESOURCE_IMPORTER_AUTHOR_HPP
#define TYE_RESOURCE_IMPORTER_AUTHOR_HPP

#include <vector>
#include <cmath>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::resource_author {

inline std::string_view Text(TyeResourceString value) noexcept {
    return resource_boundary::Text(value) ? resource_boundary::View(value) : std::string_view{};
}

inline bool Cancelled(const TyeResourceImportRequestV1& request) noexcept {
    return request.IsCancellationRequested != nullptr &&
        request.IsCancellationRequested(request.CancellationContext) != 0;
}

// The Host owns the metadata bytes and their source observation. Each importer
// owns its option schema; no resource/asset identity is issued by this parser.
inline Result<json::Json::Object> ImportSettings(const TyeResourceImportRequestV1& request,
        std::string_view importer,std::initializer_list<std::string_view> fields)noexcept{
    using Output=Result<json::Json::Object>;
    try{
    const auto fail=[](std::string_view message){return Output::Failure("resource.import_settings_invalid",message);};
    if(request.StructSize<sizeof(request) || request.InterfaceVersion!=TYE_RESOURCE_IMPORTER_VERSION || request.Reserved0 || request.SourceMetadataPresent>1 ||
        request.SourceMetadata.Size>65536 || (request.SourceMetadata.Size && !request.SourceMetadata.Data) ||
        (!request.SourceMetadataPresent && (request.SourceMetadata.Size || request.SourceMetadata.Data)))return fail("Import settings require the complete original Host metadata record.");
    if(!request.SourceMetadataPresent)return Output::Success({});
    const std::string_view text(request.SourceMetadata.Size?static_cast<const char*>(request.SourceMetadata.Data):"",request.SourceMetadata.Size);
    auto limits=CheckJsonInputLimits(text,"import metadata",{.Bytes=65536,.Depth=8,.Nodes=128,.StringBytes=4096,.ContainerEntries=32});if(!limits)return Output::Failure(limits.GetError());
    json::Json value(nullptr);std::string error;
    if(!json::Parser(text).Parse(value,error) || !value.AsObject() || !json::Schema(*value.AsObject(),1))return fail("Import metadata must be a complete versioned JSON object.");
    const auto* options=json::Find(*value.AsObject(),"importSettings");if(!options)return Output::Success({});
    const auto* object=options->AsObject();std::string provider;
    if(!object || !json::Schema(*object,1) || !json::Only(*object,{"schemaVersion","importer","values"}) || !json::RequiredString(*object,"importer",provider) || provider!=importer)
        return fail("Import settings belong to a different importer or option schema.");
    const auto* raw=json::Find(*object,"values");const auto* values=raw?raw->AsObject():nullptr;
    if(!values || !json::Only(*values,fields))return fail("Import settings contain unknown or unsupported option fields.");
    return Output::Success(*values);
    }catch(...){return Output::Failure("resource.import_settings_allocation_failed","Could not prepare the bounded original import settings.");}
}
inline Result<double> ImportNumber(const json::Json::Object& settings,std::string_view key,double fallback,double minimum,double maximum){
    const auto* value=json::Find(settings,key);if(!value)return Result<double>::Success(fallback);
    const auto* number=value->AsNumber();
    if(!number || !std::isfinite(*number) || *number<minimum || *number>maximum)return Result<double>::Failure("resource.import_option_invalid","An import option is outside its finite numeric range.");
    return Result<double>::Success(*number);
}
inline Result<bool> ImportBoolean(const json::Json::Object& settings,std::string_view key,bool fallback){
    const auto* value=json::Find(settings,key);if(!value)return Result<bool>::Success(fallback);
    const auto* flag=value->AsBool();return flag?Result<bool>::Success(*flag):Result<bool>::Failure("resource.import_option_invalid","An import option requires an explicit boolean.");
}

// Local author utility. Neither the writer, codec nor object crosses the C ABI.
class EncodedWriter final : public ResourceWriter {
public:
    bool WriteBytes(const void* data, std::size_t size) noexcept override {
        if (size == 0) return true;
        if (data == nullptr) return false;
        try {
            const auto* begin = static_cast<const std::byte*>(data);
            Bytes.insert(Bytes.end(), begin, begin + size);
            return true;
        } catch (...) { return false; }
    }
    std::vector<std::byte> Bytes;
};

inline std::uint32_t AddEncoded(
    const TyeResourceImportSinkV1& sink, std::string_view name,
    const IResourceData& localCodec, const void* localObject,
    ResourceModuleError* error) noexcept {
    if (sink.StructSize < sizeof(sink) ||
        sink.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        sink.AddEncoded == nullptr) {
        SetResourceModuleError(error, "resource.import_sink_invalid",
                               "The encoded output sink is unavailable.");
        return 0;
    }
    EncodedWriter writer;
    if (localCodec.Serialize(localObject, writer, error) == 0) return 0;
    const auto schema = localCodec.Schema();
    const TyeResourceEncodedOutputV1 output{
        sizeof(TyeResourceEncodedOutputV1), 0, {name.data(), name.size()},
        {sizeof(TyeResourceEncodingV1), schema.Version, localCodec.Type(), schema.LayoutHash,
        schema.Serialization.FormatVersion,
        static_cast<std::uint32_t>(schema.Serialization.Portability),
        schema.Serialization.ContractHash, schema.Serialization.RuntimeLayoutHash},
        {writer.Bytes.data(), writer.Bytes.size()}};
    return sink.AddEncoded(sink.Context, &output, error);
}

}  // namespace tye::resource_author
#endif

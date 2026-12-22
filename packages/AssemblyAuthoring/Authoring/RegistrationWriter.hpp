#pragma once
#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <span>
#include <stdexcept>

extern "C" std::uint32_t TYE_GetResourceImporterV1(TyeResourceImporterV1*,TyeResourceError*) noexcept;
extern "C" std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1*,TyeResourceError*) noexcept;

namespace tye::package_author {
inline std::string Text(TyeResourceString text){return {text.Data,static_cast<std::size_t>(text.Size)};}
inline std::string Hex(std::uint64_t id){std::ostringstream out;out<<std::hex<<std::setw(16)<<std::setfill('0')<<id;return out.str();}
// The author reads actual ABI tables/registrations. No second field/layout
// schema is maintained in a package JSON file.
inline int Write(const std::filesystem::path& output,std::string_view importerBinary,
    std::string_view provider,std::span<const TyeAbiResourceViewRegistrationV1> views={}) {
    TyeResourceImporterV1 importer{};importer.StructSize=sizeof(importer);
    TyeResourceCatalogV1 catalog{};catalog.StructSize=sizeof(catalog);TyeResourceError error{};
    if(!TYE_GetResourceImporterV1(&importer,&error))return 1;
    struct ReleaseImporter {TyeResourceImporterV1& Value;
        ~ReleaseImporter(){if(Value.Release)Value.Release(Value.Context);}} releaseImporter{importer};
    if(!TYE_GetResourceCatalogV1(&catalog,&error))return 1;
    struct ReleaseCatalog {TyeResourceCatalogV1& Value;
        ~ReleaseCatalog(){if(Value.Release)Value.Release(Value.Context);}} releaseCatalog{catalog};
    std::ofstream file(output,std::ios::binary);
    file<<"{\"schemaVersion\":1,\"resources\":{\"dataCatalogs\":[{\"id\":"<<std::quoted(Text(catalog.CatalogId))
        <<",\"buildId\":"<<std::quoted(Text(catalog.BuildId))<<",\"library\":"<<std::quoted(std::string(importerBinary))
        <<"}],\"importers\":[{\"id\":"<<std::quoted(Text(importer.ModuleId))<<",\"buildId\":"<<std::quoted(Text(importer.BuildId))
        <<",\"version\":"<<std::quoted(Text(importer.Version))<<",\"library\":"<<std::quoted(std::string(importerBinary))<<",\"extensions\":[";
    for(std::uint32_t i=0;i<importer.ExtensionCount;++i){if(i)file<<',';file<<std::quoted(Text(importer.Extensions[i]));}
    file<<"]}],\"representations\":[";
    bool first=true;
    for(const auto& view:views) {
        const auto& codec=view.Codec;
        if(!first)file<<',';first=false;
        file<<"{\"stableType\":"<<std::quoted(Hex(codec.Codec.Encoding.StableType))
            <<",\"representation\":"<<std::quoted(Hex(codec.Representation))<<",\"recipe\":"<<std::quoted(Hex(codec.Recipe))
            <<",\"catalogId\":"<<std::quoted(Text(catalog.CatalogId))<<",\"providerModuleId\":"<<std::quoted(std::string(provider))
            <<",\"codecId\":"<<std::quoted(Hex(codec.CodecId))<<'}';
    }
    if(views.empty())for(std::uint32_t i=0;i<catalog.EntryCount;++i) {
        const auto& codec=catalog.Entries[i];
        if(!first)file<<',';first=false;
        const auto name=Text(codec.StableName);
        file<<"{\"stableType\":"<<std::quoted(Hex(codec.Encoding.StableType))
            <<",\"representation\":"<<std::quoted(Hex(MakeTypeId(name+".native")))
            <<",\"recipe\":"<<std::quoted(Hex(MakeTypeId(name+".native.v"+std::to_string(codec.Encoding.SchemaVersion))))
            <<",\"catalogId\":"<<std::quoted(Text(catalog.CatalogId))<<",\"providerModuleId\":\"\",\"codecId\":\"0000000000000000\"}";
    }
    file<<"]}}\n";return file?0:1;
}
}

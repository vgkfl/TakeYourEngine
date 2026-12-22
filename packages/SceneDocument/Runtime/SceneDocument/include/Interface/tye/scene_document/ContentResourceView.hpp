#pragma once
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::scene_document {
struct ContentResource final {static constexpr const char* TyeStableTypeName="tye.content.document";};
struct DataAssetResource final {static constexpr const char* TyeStableTypeName="tye.data_asset.document";};
inline constexpr TypeId ContentViewId=MakeTypeId("tye.content.document.text.view");
inline constexpr TypeId ContentViewLayout=MakeTypeId("tye.content.document.text.view.v1;canonical-utf8;stride1");
inline constexpr TypeId ContentTextArray=MakeTypeId("tye.content.document.text");
inline constexpr TypeId ContentTextFormat=MakeTypeId("tye.content.utf8.byte");
inline constexpr TypeId ContentCodecId=MakeTypeId("tye.content.document.codec");
inline constexpr TypeId ContentRepresentation=MakeTypeId("tye.content.document.text");
inline constexpr TypeId ContentRecipe=MakeTypeId("tye.content.document.text.v1");
inline constexpr TypeId DataAssetViewId=MakeTypeId("tye.data_asset.document.text.view");
inline constexpr TypeId DataAssetViewLayout=MakeTypeId("tye.data_asset.document.text.view.v1;portable-value-record;canonical-utf8;stride1");
inline constexpr TypeId DataAssetTextArray=MakeTypeId("tye.data_asset.document.text");
inline constexpr TypeId DataAssetCodecId=MakeTypeId("tye.data_asset.document.codec");
inline constexpr TypeId DataAssetRepresentation=MakeTypeId("tye.data_asset.document.text");
inline constexpr TypeId DataAssetRecipe=MakeTypeId("tye.data_asset.document.text.v1");
} // namespace tye::scene_document

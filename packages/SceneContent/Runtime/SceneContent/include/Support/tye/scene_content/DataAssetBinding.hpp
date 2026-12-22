#pragma once
#include <SceneDocument/include/Support/tye/scene_document/DataAssetDocument.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/ContentResourceView.hpp>
#include <SceneContent/include/Support/tye/scene_content/ComponentAdapter.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <ProjectManager/include/Support/tye/project/AuthoringBinding.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <optional>

namespace tye::scene_content {struct DataAssetByte final {char Value;};}
namespace tye {template<>struct ResourceViewElementTraits<scene_content::DataAssetByte>{static constexpr auto ElementFormat=scene_document::ContentTextFormat;};}
namespace tye::scene_content {
// Typed author data, copied from the original managed View. It has no entity,
// ECS registration or World instance and retains no borrowed resource pointer.
template<class T,class Definition>class DataAssetBinding final {
    ResourcePreparedViewBinding<scene_document::DataAssetResource> _view;
    std::vector<scene_document::FieldContract> _fields;
    std::optional<T> _accepted;
    TyeAbiHandle _resource{};
    Revision _revision=0;
public:
    Result<void> Bind(CommandBindContext& context,const project::AuthoringAccess& access,project::abi::ProjectAssetId asset){
        project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        if(!access.Assets.Resolve || !access.Assets.Resolve(access.Assets.Context,access.Session,&asset,1,&location,1,&error))return Result<void>::Failure(FileError(error,"The original data asset identity is unavailable."));
        if(location.Asset!=asset || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)) || !std::string_view(location.ResourcePath).ends_with(".tyedata"))return Result<void>::Failure("data_asset.location_invalid","Select a complete data asset inside the original project asset root.");
        auto load=context.DeclareLoadToRead<scene_document::DataAssetResource>(std::string(location.ResourcePath)+"#Data");if(!load)return Result<void>::Failure(load.GetError());
        auto view=context.DeclareView(load.Value(),{scene_document::DataAssetViewId,scene_document::DataAssetViewLayout,1,0});if(!view)return Result<void>::Failure(view.GetError());
        auto fields=ComponentAdapter<T,Definition>::Fields();_fields=std::move(fields);_view=std::move(view).Value();
        _accepted.reset();_resource={};_revision=0;return Result<void>::Success();
    }
    Result<T> Read(CommandRunContext& context){
        auto borrowed=context.BorrowView(_view);if(!borrowed)return Result<T>::Failure(borrowed.GetError());auto view=std::move(borrowed).Value();
        auto identity=view.Identity();auto revision=view.Revision();if(!identity || !revision)return Result<T>::Failure(!identity?identity.GetError():revision.GetError());
        if(_accepted && identity.Value().Index==_resource.Index && identity.Value().Generation==_resource.Generation && revision.Value()==_revision){auto released=view.Release();return released?Result<T>::Success(*_accepted):Result<T>::Failure(released.GetError());}
        auto text=view.template Array<DataAssetByte>(scene_document::DataAssetTextArray,scene_document::ContentTextFormat);if(!text)return Result<T>::Failure(text.GetError());auto count=text.Value().Count();
        if(!count || !count.Value() || count.Value()>scene_document::MaxRecordBytes*4)return Result<T>::Failure("data_asset.view_extent_invalid","The original data asset text View exceeds its bounded value capacity.");
        std::string bytes(count.Value(),'\0');auto copied=text.Value().CopyBytesTo(std::as_writable_bytes(std::span(bytes)));if(!copied)return Result<T>::Failure(copied.GetError());
        auto document=scene_document::DecodeDataAsset(bytes);if(!document)return Result<T>::Failure(document.GetError());const auto contract=ComponentAdapter<T,Definition>::Contract(_fields);
        auto valid=scene_document::ValidateDataAssetType(document.Value(),std::span(&contract,1));if(!valid)return Result<T>::Failure(valid.GetError());
        auto value=ComponentAdapter<T,Definition>::Decode(document.Value().Value);if(!value)return Result<T>::Failure(value.GetError());auto released=view.Release();if(!released)return Result<T>::Failure(released.GetError());
        _resource=identity.Value();_revision=revision.Value();_accepted=value.Value();return value;
    }
    const std::optional<T>& Accepted()const noexcept{return _accepted;}
};
}

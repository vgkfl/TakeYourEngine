#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorContextApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorFileApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Interface/tye/world/WorldBindingKey.hpp>
#include <WorldManager/include/Interface/tye/world/WorldInstanceContext.hpp>
#include <cstring>

namespace tye::project {
struct AuthoringAccess final {
    abi::ProjectAuthorFileApi Files;
    abi::ProjectAssetApi Assets;
    abi::ProjectSessionHandle Session;
    std::shared_ptr<const void> FileLifetime,AssetLifetime;
    bool RuntimeInstance=false;
};
class AuthoringBinding final {
    abi::ProjectAuthorContextV1 _context;
    CapabilityLeaseData _files,_assets;
    bool _runtimeInstance=false;
public:
    Result<void> Bind(CommandBindContext& bind){
        const auto* context=static_cast<const abi::ProjectAuthorContextV1*>(bind.Resolve(StableTypeIdOf<abi::ProjectAuthorContextV1>()));
        auto* capabilities=static_cast<CapabilityContext*>(bind.Resolve(StableTypeIdOf<CapabilityContext>()));
        if(!context || !capabilities)return Result<void>::Failure("project.author_context_missing","Content authoring needs the Host's copied project session context.");
        auto bound=BindContext(*context,*capabilities);if(!bound)return bound;
        if(const auto* instance=static_cast<const WorldInstanceContextV1*>(bind.Resolve(StableTypeIdOf<WorldInstanceContextV1>()))){
            const auto* key=static_cast<const WorldBindingKeyV1*>(bind.Resolve(StableTypeIdOf<WorldBindingKeyV1>()));
            if(instance->StructSize!=sizeof(*instance) || instance->Version!=1 || instance->ContractHash!=WorldInstanceContextV1::Contract ||
                instance->Reserved || instance->Transient!=1 || !key || key->StructSize!=sizeof(*key) || key->Version!=1 || key->ContractHash!=WorldBindingKeyV1::Contract || instance->World!=key->World)
                return Result<void>::Failure("project.author_world_instance_invalid","The transient execution identity does not belong to this original author route.");
            _runtimeInstance=true;
        }
        return Result<void>::Success();
    }
    Result<void> BindContext(const abi::ProjectAuthorContextV1& authorContext,CapabilityContext& capabilityContext){
        const auto* context=&authorContext;auto* capabilities=&capabilityContext;
        if(!context || context->StructSize!=sizeof(*context) || context->Version!=1 ||
            context->ContractHash!=abi::ProjectAuthorContextV1::Contract || !context->Session.IsValid() || !context->Manager.IsValid() || !capabilities)
            return Result<void>::Failure("project.author_context_missing","Content authoring needs the Host's copied project session context.");
        auto files=capabilities->AcquireDataForOwner({abi::ProjectAuthorFileApi::TyeCapabilityId,abi::ProjectAuthorFileApi::TyeCapabilityVersion,
            sizeof(abi::ProjectAuthorFileApi),abi::ProjectAuthorFileApi::TyeCapabilityContractHash},context->Manager);
        if(!files)return Result<void>::Failure(files.GetError());
        auto assets=capabilities->AcquireDataForOwner({abi::ProjectAssetApi::TyeCapabilityId,abi::ProjectAssetApi::TyeCapabilityVersion,
            sizeof(abi::ProjectAssetApi),abi::ProjectAssetApi::TyeCapabilityContractHash},context->Manager);
        if(!assets)return Result<void>::Failure(assets.GetError());
        if(files.Value().Owner!=context->Manager || assets.Value().Owner!=context->Manager || !files.Value().Lifetime || !assets.Value().Lifetime ||
            !files.Value().Interface || !assets.Value().Interface || files.Value().InterfaceSize<sizeof(abi::ProjectAuthorFileApi) || assets.Value().InterfaceSize<sizeof(abi::ProjectAssetApi) ||
            files.Value().Version<abi::ProjectAuthorFileApi::TyeCapabilityVersion || files.Value().ContractHash!=abi::ProjectAuthorFileApi::TyeCapabilityContractHash ||
            assets.Value().Version<abi::ProjectAssetApi::TyeCapabilityVersion || assets.Value().ContractHash!=abi::ProjectAssetApi::TyeCapabilityContractHash)
            return Result<void>::Failure("project.author_provider_mismatch","Author capabilities differ from the Host's session provider.");
        const auto& file=*static_cast<const abi::ProjectAuthorFileApi*>(files.Value().Interface);
        const auto& asset=*static_cast<const abi::ProjectAssetApi*>(assets.Value().Interface);
        if(file.StructSize<sizeof(file) || file.Reserved || !file.Context || !file.Read || !file.Prepare || !file.Commit || !file.Cancel || !file.Release || !file.ApplyBatch || !file.Describe ||
            asset.StructSize<sizeof(asset) || asset.Reserved || !asset.Context || !asset.Resolve || !asset.Generate || !asset.LocatePath || !asset.EnsureIdentity)
            return Result<void>::Failure("project.author_provider_invalid","Incomplete project author capability table.");
        _context=*context;_files=std::move(files).Value();_assets=std::move(assets).Value();_runtimeInstance=false;return Result<void>::Success();
    }
    const abi::ProjectAuthorFileApi& Files() const noexcept{return *static_cast<const abi::ProjectAuthorFileApi*>(_files.Interface);}
    const abi::ProjectAssetApi& Assets() const noexcept{return *static_cast<const abi::ProjectAssetApi*>(_assets.Interface);}
    abi::ProjectSessionHandle Session()const noexcept{return _context.Session;}
    bool RuntimeInstance()const noexcept{return _runtimeInstance;}
    AuthoringAccess Access()const{return {Files(),Assets(),Session(),_files.Lifetime,_assets.Lifetime,_runtimeInstance};}
    Result<std::string> WorldPath(CommandBindContext& bind,WorldHandle world)const{
        const auto* key=static_cast<const WorldBindingKeyV1*>(bind.Resolve(StableTypeIdOf<WorldBindingKeyV1>()));
        if(!key || key->StructSize!=sizeof(*key) || key->Version!=1 || key->ContractHash!=WorldBindingKeyV1::Contract || key->World!=world ||
            !std::memchr(key->Key,0,sizeof(key->Key)) || !*key->Key || !Assets().WorldFile)
            return Result<std::string>::Failure("project.world_route_missing","The runtime did not supply a valid immutable World binding key.");
        abi::ProjectWorldFileRoute route;::tye::abi::ModuleError error{};
        if(!Assets().WorldFile(Assets().Context,Session(),{},{key->Key,std::strlen(key->Key)},&route,&error))return Result<std::string>::Failure(error.Code,error.Message);
        const auto* end=static_cast<const char*>(std::memchr(route.Path,0,sizeof(route.Path)));
        if(!end || end==route.Path)return Result<std::string>::Failure("project.world_route_invalid","The World file route is empty or unterminated.");
        return Result<std::string>::Success(std::string(route.Path,static_cast<std::size_t>(end-route.Path)));
    }
};
} // namespace tye::project

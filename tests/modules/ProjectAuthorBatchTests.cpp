#define main ProjectAuthorBatchFixtureMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#include <sys/wait.h>

void CheckAssetRelocation(){
    IdentityFixture fixture;const auto session=fixture.Open();auto api=AuthorFileProvider;api.Context=&fixture.Owner;
    const auto read=[&](std::string_view path){project_abi::AuthorFileObservation observation;project_abi::AuthorFileSink sink;
        sink.Capture=[](void*,const project_abi::AuthorFileInfo*,const std::uint8_t*,std::uint64_t,tye::abi::ModuleError*)noexcept{return 1u;};
        RequireIdentity(api.Read(api.Context,session,View(path),&sink,&observation,&fixture.Error),"observe relocation input");return observation;};
    const auto contents=[&](const std::string& path){std::ifstream input(fixture.Root/path,std::ios::binary);return std::string(std::istreambuf_iterator<char>(input),{});};
    for(const auto* extension:{".scene",".prefab",".material",".shader"}){
        const std::string from="Assets/Original"+std::string(extension),to="Assets/Moved/Renamed"+std::string(extension);
        const project_abi::ProjectAssetId id{0x3999,tye::MakeTypeId(extension)};const auto metadata=tye::project::EncodeProjectAssetMetadata(id).Value();
        const std::string source=extension==std::string_view(".scene") || extension==std::string_view(".prefab")?R"({"entities":[]})":"opaque domain-owned original bytes";
        fixture.Write(from,source);fixture.Write(from+".tyemeta",metadata);
        const std::string referring="Assets/Reference"+std::string(extension)+".scene";
        const std::string reference="{\"asset\":\""+tye::project::AssetIdText(id)+"\"}";fixture.Write(referring,reference);
        std::array changes{
            project_abi::AuthorFileChange{read(from),project_abi::AuthorFileChangeKind::Remove},
            project_abi::AuthorFileChange{read(from+".tyemeta"),project_abi::AuthorFileChangeKind::Remove},
            project_abi::AuthorFileChange{read(to),project_abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(source.data()),source.size()},
            project_abi::AuthorFileChange{read(to+".tyemeta"),project_abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(metadata.data()),metadata.size()}};
        project_abi::AuthorFileCommit result;
        project_abi::AuthorFileObservationInfo description;
        RequireIdentity(api.Describe(api.Context,session,changes[0].Expected,&description,&fixture.Error) && std::string_view(description.ProjectPath)==from && description.Exists && description.Bytes==source.size(),
            "original observation description lost its source path or retained extent");
        const auto retained=description;auto staleInput=changes[0].Expected;staleInput.Session+=1;
        RequireIdentity(!api.Describe(api.Context,session,staleInput,&description,&fixture.Error) && description.StructSize==retained.StructSize && description.Exists==retained.Exists &&
            description.Bytes==retained.Bytes && std::memcmp(description.ProjectPath,retained.ProjectPath,sizeof(description.ProjectPath))==0,
            "foreign observation description modified the caller output");
        const auto release=[&]{for(const auto& change:changes)RequireIdentity(api.Release(api.Context,session,change.Expected,&fixture.Error),"release relocation observations");};
        const auto refresh=[&]{release();changes[0].Expected=read(from);changes[1].Expected=read(from+".tyemeta");changes[2].Expected=read(to);changes[3].Expected=read(to+".tyemeta");};
        const std::string modified=source+" edited";changes[2].Bytes=reinterpret_cast<const std::uint8_t*>(modified.data());changes[2].Count=modified.size();
        RequireIdentity(!api.ApplyBatch(api.Context,session,changes.data(),changes.size(),&result,&fixture.Error) &&
            contents(from)==source && !std::filesystem::exists(fixture.Root/to),"relocation changed source bytes while reusing an identity");
        changes[2].Bytes=reinterpret_cast<const std::uint8_t*>(source.data());changes[2].Count=source.size();
        if(extension==std::string_view(".material") || extension==std::string_view(".shader"))RequireIdentity(
            !api.ApplyBatch(api.Context,session,changes.data(),2,&result,&fixture.Error) && std::string_view(fixture.Error.Code)=="project.asset_relocation_required" && contents(from)==source,
            "render asset removal bypassed identity reference preservation");
        fixture.Write(to,"late destination");
        RequireIdentity(!api.ApplyBatch(api.Context,session,changes.data(),changes.size(),&result,&fixture.Error) &&
            std::string_view(fixture.Error.Code)=="project.author_input_changed" && contents(from)==source && contents(to)=="late destination","relocation overwrote a late destination");
        std::filesystem::remove(fixture.Root/to);refresh();
        if(extension==std::string_view(".scene"))for(unsigned interrupted=1;interrupted<=4;++interrupted){
            const auto child=::fork();RequireIdentity(child>=0,"fork original relocation publication");
            if(!child){tye::project::detail::AuthorBatchPublicationTestHook=+[](std::uint32_t phase){const auto* selected=std::getenv("TYE_TEST_BATCH_STOP");if(selected && phase==static_cast<unsigned>(std::atoi(selected)))::_exit(88);};
                const auto phase=std::to_string(interrupted);::setenv("TYE_TEST_BATCH_STOP",phase.c_str(),1);
                api.ApplyBatch(api.Context,session,changes.data(),changes.size(),&result,&fixture.Error);::_exit(5);}
            int status=0;RequireIdentity(::waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==88,"relocation did not reach original file publication");
            const auto recovered=read(from);
            RequireIdentity(contents(from)==source && contents(from+".tyemeta")==metadata && !std::filesystem::exists(fixture.Root/to) &&
                !std::filesystem::exists(fixture.Root/(to+".tyemeta")) && contents(referring)==reference,"interrupted relocation lost original pair or identity reference");
            RequireIdentity(api.Release(api.Context,session,recovered,&fixture.Error),"release recovered relocation observation");refresh();
        }
        if(extension==std::string_view(".scene")){
            const auto child=::fork();RequireIdentity(child>=0,"fork committed relocation");
            if(!child){tye::project::detail::AuthorBatchPublicationTestHook=+[](std::uint32_t phase){if(!phase)::_exit(89);};
                api.ApplyBatch(api.Context,session,changes.data(),changes.size(),&result,&fixture.Error);::_exit(6);}
            int status=0;RequireIdentity(::waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==89,"relocation did not publish its original commit marker");
            const auto recovered=read(to);RequireIdentity(api.Release(api.Context,session,recovered,&fixture.Error),"release committed relocation recovery");
        }else RequireIdentity(api.ApplyBatch(api.Context,session,changes.data(),changes.size(),&result,&fixture.Error) && result.Status==project_abi::AuthorFileWriteStatus::Committed,
            "identity-preserving relocation refused a complete referenced source/metadata pair");
        RequireIdentity(!std::filesystem::exists(fixture.Root/from) && !std::filesystem::exists(fixture.Root/(from+".tyemeta")) && contents(to)==source && contents(to+".tyemeta")==metadata &&
            contents(referring)==reference,"identity-preserving relocation refused a complete referenced source/metadata pair");
        project_abi::ProjectAssetLocation location;auto assets=AssetProvider;assets.Context=&fixture.Owner;
        RequireIdentity(assets.Resolve(assets.Context,session,&id,1,&location,1,&fixture.Error) && location.Asset==id && std::string_view(location.ProjectPath)==to,
            "original asset owner did not resolve relocated identity in the same session");
        project_abi::AuthorFileDraft stale;
        RequireIdentity(!api.Prepare(api.Context,session,changes[0].Expected,reinterpret_cast<const std::uint8_t*>(source.data()),source.size(),&stale,&fixture.Error) &&
            std::string_view(fixture.Error.Code)=="project.author_input_changed" && !std::filesystem::exists(fixture.Root/from),"pre-relocation source observation revived the old path");release();
    }
    RequireIdentity(CloseProject(&fixture.Owner,session,&fixture.Error),"relocation owner retained original observations on exit");
}

int main(){
    IdentityFixture fixture;const auto session=fixture.Open();auto api=AuthorFileProvider;api.Context=&fixture.Owner;
    constexpr project_abi::ProjectAssetId id{0x1999,0x2888};
    const auto metadata=tye::project::EncodeProjectAssetMetadata(id).Value();const std::string source=R"({"entities":[]})";
    fixture.Write("Assets/Created.scene",source);fixture.Write("Assets/Created.scene.tyemeta",metadata);
    std::filesystem::create_directories(fixture.Root/".tye/Backups/Authoring");
    std::filesystem::create_directory_symlink(fixture.Root/"Assets",fixture.Root/".tye/Backups/Authoring/Pending");
    project_abi::AuthorFileSink aliasSink;aliasSink.Capture=[](void*,const project_abi::AuthorFileInfo*,const std::uint8_t*,std::uint64_t,tye::abi::ModuleError*)noexcept{return 1u;};
    project_abi::AuthorFileObservation aliasObservation;
    RequireIdentity(!api.Read(api.Context,session,View("Assets/Created.scene"),&aliasSink,&aliasObservation,&fixture.Error) &&
        std::string_view(fixture.Error.Code)=="project.author_batch_recovery_path" && std::filesystem::exists(fixture.Root/"Assets/Created.scene"),
        "recovery followed an unrelated project directory and moved author content");
    std::filesystem::remove(fixture.Root/".tye/Backups/Authoring/Pending");
    const auto read=[&](std::string_view path){project_abi::AuthorFileObservation observation;project_abi::AuthorFileSink sink;
        sink.Capture=[](void*,const project_abi::AuthorFileInfo*,const std::uint8_t*,std::uint64_t,tye::abi::ModuleError*)noexcept{return 1u;};
        RequireIdentity(api.Read(api.Context,session,View(path),&sink,&observation,&fixture.Error),"observe original batch path");return observation;};
    auto sourceInput=read("Assets/Created.scene"),metadataInput=read("Assets/Created.scene.tyemeta");
    std::array remove{project_abi::AuthorFileChange{sourceInput,project_abi::AuthorFileChangeKind::Remove},project_abi::AuthorFileChange{metadataInput,project_abi::AuthorFileChangeKind::Remove}};
    project_abi::AuthorFileCommit result;
    {
        auto owner=AuthorFileSession(&fixture.Owner,session);RequireIdentity(bool(owner),"locate original session author owner");
        auto reader=owner.Value()->AcquireOperation();RequireIdentity(bool(reader),"hold original shared author operation");
        const auto concurrent=read("Assets/Created.scene");
        RequireIdentity(!api.ApplyBatch(api.Context,session,remove.data(),remove.size(),&result,&fixture.Error) &&
            std::string_view(fixture.Error.Code)=="project.author_busy" && api.Release(api.Context,session,concurrent,&fixture.Error),
            "author batch bypassed a real active reader or ordinary reads became mutually exclusive");
    }
    RequireIdentity(!api.ApplyBatch(api.Context,session,remove.data(),1,&result,&fixture.Error) && std::string_view(fixture.Error.Code)=="project.author_batch_pair_required" &&
        std::filesystem::exists(fixture.Root/"Assets/Created.scene"),"unpaired deletion retired a content source");
    fixture.Write("Assets/Referencer.scene","{\"asset\":\""+tye::project::AssetIdText(id)+"\"}");
    RequireIdentity(!api.ApplyBatch(api.Context,session,remove.data(),remove.size(),&result,&fixture.Error) && std::string_view(fixture.Error.Code)=="project.asset_referenced" &&
        std::filesystem::exists(fixture.Root/"Assets/Created.scene.tyemeta"),"asset removal ignored another author file reference");
    auto referenceInput=read("Assets/Referencer.scene");const std::string cleared=R"({"asset":null})";
    std::array unreference{remove[0],remove[1],project_abi::AuthorFileChange{referenceInput,project_abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(cleared.data()),cleared.size()}};
    for(unsigned interrupted=1;interrupted<=3;++interrupted){
        const auto child=::fork();RequireIdentity(child>=0,"fork real interrupted author batch");
        if(!child){tye::project::detail::AuthorBatchPublicationTestHook=+[](std::uint32_t count){
            const auto* step=std::getenv("TYE_TEST_BATCH_STOP");if(step && count==static_cast<unsigned>(std::atoi(step)))::_exit(86);};
            const auto step=std::to_string(interrupted);::setenv("TYE_TEST_BATCH_STOP",step.c_str(),1);
            const auto accepted=api.ApplyBatch(api.Context,session,unreference.data(),unreference.size(),&result,&fixture.Error);::_exit(accepted?2:3);
        }
        int status=0;RequireIdentity(::waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==86,"real author batch did not reach its selected interruption point");
        const auto recovered=read("Assets/Created.scene");
        RequireIdentity(std::filesystem::exists(fixture.Root/"Assets/Created.scene") && std::filesystem::exists(fixture.Root/"Assets/Created.scene.tyemeta"),"interrupted batch did not restore its source/metadata pair before admitting reads");
        RequireIdentity(api.Release(api.Context,session,recovered,&fixture.Error),"release recovery observation");
        // Restoring bytes changes file versions; a pre-interruption observer
        // must not overwrite the restored generation.
        RequireIdentity(!api.ApplyBatch(api.Context,session,unreference.data(),unreference.size(),&result,&fixture.Error) &&
            std::string_view(fixture.Error.Code)=="project.author_input_changed","recovery revived an obsolete file observation");
        for(const auto change:unreference)RequireIdentity(api.Release(api.Context,session,change.Expected,&fixture.Error),"release stale batch input");
        unreference[0].Expected=read("Assets/Created.scene");unreference[1].Expected=read("Assets/Created.scene.tyemeta");unreference[2].Expected=read("Assets/Referencer.scene");
    }
    RequireIdentity(api.ApplyBatch(api.Context,session,unreference.data(),unreference.size(),&result,&fixture.Error) && result.Status==project_abi::AuthorFileWriteStatus::Committed &&
        !std::filesystem::exists(fixture.Root/"Assets/Created.scene") && !std::filesystem::exists(fixture.Root/"Assets/Created.scene.tyemeta"),
        "corrected batch did not commit reference removal and paired retirement together");
    for(const auto change:unreference)RequireIdentity(api.Release(api.Context,session,change.Expected,&fixture.Error),"release committed batch input");
    sourceInput=read("Assets/Created.scene");metadataInput=read("Assets/Created.scene.tyemeta");
    const std::array restore{project_abi::AuthorFileChange{sourceInput,project_abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(source.data()),source.size()},
        project_abi::AuthorFileChange{metadataInput,project_abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(metadata.data()),metadata.size()}};
    RequireIdentity(api.ApplyBatch(api.Context,session,restore.data(),restore.size(),&result,&fixture.Error) && std::filesystem::exists(fixture.Root/"Assets/Created.scene"),"redo did not restore original source and asset metadata");
    RequireIdentity(api.Release(api.Context,session,sourceInput,&fixture.Error) && api.Release(api.Context,session,metadataInput,&fixture.Error),"release restored pair observations");
    remove[0].Expected=read("Assets/Created.scene");remove[1].Expected=read("Assets/Created.scene.tyemeta");
    const auto committedChild=::fork();RequireIdentity(committedChild>=0,"fork committed batch retirement");
    if(!committedChild){tye::project::detail::AuthorBatchPublicationTestHook=+[](std::uint32_t phase){if(!phase)::_exit(87);};
        api.ApplyBatch(api.Context,session,remove.data(),remove.size(),&result,&fixture.Error);::_exit(4);}
    int committedStatus=0;RequireIdentity(::waitpid(committedChild,&committedStatus,0)==committedChild && WIFEXITED(committedStatus) && WEXITSTATUS(committedStatus)==87,
        "committed batch did not reach its original completion marker");
    const auto afterCommit=read("Assets/Created.scene");
    RequireIdentity(!std::filesystem::exists(fixture.Root/"Assets/Created.scene") && !std::filesystem::exists(fixture.Root/"Assets/Created.scene.tyemeta") &&
        api.Release(api.Context,session,afterCommit,&fixture.Error),"committed recovery rolled back an already completed file pair");
    for(const auto change:remove)RequireIdentity(api.Release(api.Context,session,change.Expected,&fixture.Error),"release postcommit original observations");
    RequireIdentity(
        CloseProject(&fixture.Owner,session,&fixture.Error),"batch owner retained observations on exit");
    CheckAssetRelocation();
    return 0;
}

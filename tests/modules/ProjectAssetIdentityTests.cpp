#define main ProjectAssetFixtureMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

int main(){
    IdentityFixture f;const auto session=f.Open();auto api=AssetProvider;api.Context=&f.Owner;
    project_abi::ProjectAssetPath candidate;
    RequireIdentity(api.LocatePath(api.Context,session,View("Assets/New/Sub/未来.scene"),&candidate,&f.Error) &&
        std::string_view(candidate.ProjectPath)=="Assets/New/Sub/未来.scene" && std::string_view(candidate.ResourcePath)=="New/Sub/未来.scene" &&
        !std::filesystem::exists(f.Root/"Assets/New"),"asset path location created files or lost its committed root mapping");
    std::strcpy(candidate.ProjectPath,"sentinel");
    RequireIdentity(!api.LocatePath(api.Context,session,View("AssetsSibling/Outside.scene"),&candidate,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_path_outside_root" && std::string_view(candidate.ProjectPath)=="sentinel",
        "candidate asset path accepted a sibling prefix or changed refused output");
    RequireIdentity(!api.LocatePath(api.Context,session,View("Assets/.hidden/Inside.scene"),&candidate,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_path_unindexed","candidate asset path can never enter the metadata resolver");
    const char nulPath[]="Assets/Nul\0.scene";
    RequireIdentity(!api.LocatePath(api.Context,session,{nulPath,sizeof(nulPath)-1},&candidate,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_path_invalid","asset candidate path accepted embedded NUL bytes");
    std::filesystem::create_directories(f.Root/"Elsewhere");std::filesystem::create_directory_symlink(f.Root/"Elsewhere",f.Root/"Assets/Alias");
    RequireIdentity(!api.LocatePath(api.Context,session,View("Assets/Alias/Escaped.scene"),&candidate,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_path_outside_root","asset candidate followed a symlink outside its configured asset root");
    std::filesystem::remove(f.Root/"Assets/Alias");
    project_abi::ProjectAssetId id;
    RequireIdentity(api.Generate(api.Context,session,&id,&f.Error)==1 && id.IsValid(),"propose asset identity");
    const auto metadata=tye::project::EncodeProjectAssetMetadata(id);
    RequireIdentity(bool(metadata),"encode asset metadata");
    for(const auto* suffix:{".png",".fbx",".wav"}){
        const std::string path="Assets/Imported"+std::string(suffix);f.Write(path,"original importer source bytes");project_abi::ProjectAssetLocation imported;
        RequireIdentity(api.EnsureIdentity(api.Context,session,View(path),&imported,&f.Error) && imported.Asset.IsValid() && std::string_view(imported.ProjectPath)==path,"explicit import source registration lost its asset root or identity");
        const auto registered=imported.Asset;const auto metaPath=f.Root/(path+".tyemeta");const auto modified=std::filesystem::last_write_time(metaPath);
        RequireIdentity(api.EnsureIdentity(api.Context,session,View(path),&imported,&f.Error) && imported.Asset==registered && std::filesystem::last_write_time(metaPath)==modified,"idempotent identity registration replaced an existing metadata identity");
        std::ifstream bytes(f.Root/path,std::ios::binary);RequireIdentity(std::string(std::istreambuf_iterator<char>(bytes),{})=="original importer source bytes","identity registration changed original import bytes");
        std::filesystem::remove(f.Root/path);std::filesystem::remove(metaPath);
    }
    project_abi::ProjectAssetLocation registrationSentinel;std::strcpy(registrationSentinel.ProjectPath,"registration sentinel");
    RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Assets/Missing.png"),&registrationSentinel,&f.Error) &&
        std::string_view(registrationSentinel.ProjectPath)=="registration sentinel" && !std::filesystem::exists(f.Root/"Assets/Missing.png.tyemeta"),"missing import source created metadata or overwrote rejected output");
    f.Write("Outside.png","outside");RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Outside.png"),&registrationSentinel,&f.Error) && !std::filesystem::exists(f.Root/"Outside.png.tyemeta"),"import registration escaped its committed asset root");
    std::filesystem::create_directory(f.Root/"Assets/Directory.png");
    RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Assets/Directory.png"),&registrationSentinel,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_source_unavailable" && std::string_view(registrationSentinel.ProjectPath)=="registration sentinel" &&
        !std::filesystem::exists(f.Root/"Assets/Directory.png.tyemeta"),"directory import source gained metadata or changed rejected output");
    std::filesystem::remove(f.Root/"Assets/Directory.png");
    RequireIdentity(::mkfifo((f.Root/"Assets/Pipe.png").c_str(),0600)==0,"create special import source fixture");
    RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Assets/Pipe.png"),&registrationSentinel,&f.Error) &&
        std::string_view(f.Error.Code)=="project.asset_source_unavailable" && std::string_view(registrationSentinel.ProjectPath)=="registration sentinel" &&
        !std::filesystem::exists(f.Root/"Assets/Pipe.png.tyemeta"),"special import source blocked registration, gained metadata or changed rejected output");
    std::filesystem::remove(f.Root/"Assets/Pipe.png");
    f.Write("Assets/Bad.png","source");f.Write("Assets/Bad.png.tyemeta","invalid original metadata");
    RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Assets/Bad.png"),&registrationSentinel,&f.Error),"import registration replaced malformed existing metadata");
    std::ifstream bad(f.Root/"Assets/Bad.png.tyemeta");RequireIdentity(std::string(std::istreambuf_iterator<char>(bad),{})=="invalid original metadata","rejected identity registration changed malformed metadata");std::filesystem::remove(f.Root/"Assets/Bad.png.tyemeta");
    tye::project::detail::AssetIdentityBeforeCommitTestHook=+[](const std::filesystem::path& path){std::ofstream file(path,std::ios::app);file<<" changed";};
    const bool changed=api.EnsureIdentity(api.Context,session,View("Assets/Bad.png"),&registrationSentinel,&f.Error);tye::project::detail::AssetIdentityBeforeCommitTestHook=nullptr;
    RequireIdentity(!changed && std::string_view(f.Error.Code)=="project.asset_source_changed" && !std::filesystem::exists(f.Root/"Assets/Bad.png.tyemeta"),"changed original import source gained metadata from a stale operation");
    RequireIdentity(api.EnsureIdentity(api.Context,session,View("Assets/Bad.png"),&registrationSentinel,&f.Error),"unchanged current import source could not register after rejected preparation");
    std::filesystem::remove(f.Root/"Assets/Bad.png");std::filesystem::remove(f.Root/"Assets/Bad.png.tyemeta");
    f.Write("Assets/Upper.png","source");f.Write("Assets/Upper.png.TYEMETA",metadata.Value());
    const auto upperMetadata=f.Root/"Assets/Upper.png.TYEMETA";
    const auto upperMetadataTime=std::filesystem::last_write_time(upperMetadata);
    RequireIdentity(api.EnsureIdentity(api.Context,session,View("Assets/Upper.png"),&registrationSentinel,&f.Error) && registrationSentinel.Asset==id,
        "registration failed to reuse a pre-existing case-insensitive metadata extension");
    std::size_t upperMetadataCount=0;std::filesystem::path upperMetadataEntry;std::string upperMetadataBytes;
    for(const auto& entry:std::filesystem::directory_iterator(f.Root/"Assets")) {
        auto name=entry.path().filename().string();for(char& c:name)if(c>='A'&&c<='Z')c+=char('a'-'A');
        if(name!="upper.png.tyemeta")continue;
        ++upperMetadataCount;upperMetadataEntry=entry.path();std::ifstream file(entry.path(),std::ios::binary);
        upperMetadataBytes.assign(std::istreambuf_iterator<char>(file),{});
    }
    RequireIdentity(upperMetadataCount==1 && upperMetadataEntry.filename().string()=="Upper.png.TYEMETA" && upperMetadataBytes==metadata.Value() &&
        std::filesystem::last_write_time(upperMetadataEntry)==upperMetadataTime,
        "registration duplicated or replaced a pre-existing case-insensitive metadata extension");
    f.Write("Assets/Duplicate.png","source");f.Write("Assets/Duplicate.png.tyemeta",metadata.Value());
    RequireIdentity(!api.EnsureIdentity(api.Context,session,View("Assets/Duplicate.png"),&registrationSentinel,&f.Error) && std::string_view(f.Error.Code)=="project.asset_identity_duplicate","registration accepted a duplicated existing identity");
    std::filesystem::remove(f.Root/"Assets/Duplicate.png");std::filesystem::remove(f.Root/"Assets/Duplicate.png.tyemeta");std::filesystem::remove(f.Root/"Assets/Upper.png");std::filesystem::remove(f.Root/"Assets/Upper.png.TYEMETA");
    f.Write("Assets/a.scene","source");f.Write("Assets/a.scene.tyemeta",metadata.Value());
    project_abi::ProjectAssetLocation location;
    RequireIdentity(api.Resolve(api.Context,session,&id,1,&location,1,&f.Error)==1 &&
        location.Asset==id && std::string_view(location.ProjectPath)=="Assets/a.scene" && std::string_view(location.ResourcePath)=="a.scene","resolve identity to logical source");
    auto index=AssetIndexProvider;index.Context=&f.Owner;project_abi::ProjectAssetIndexPage page;
    RequireIdentity(index.Read(index.Context,session,0,0,nullptr,0,&page,&f.Error) && page.Total==1 && page.Count==0 && page.Revision,
        "asset index count query did not use the original metadata projection");
    const auto firstRevision=page.Revision;std::array<project_abi::ProjectAssetLocation,2> indexed{};
    RequireIdentity(index.Read(index.Context,session,firstRevision,0,indexed.data(),1,&page,&f.Error) && page.Count==1 && indexed[0].Asset==id &&
        std::string_view(indexed[0].ProjectPath)=="Assets/a.scene","asset index row lost its persistent identity or copied locator");
    std::filesystem::rename(f.Root/"Assets/a.scene",f.Root/"Assets/renamed.scene");
    std::filesystem::rename(f.Root/"Assets/a.scene.tyemeta",f.Root/"Assets/renamed.scene.TYEMETA");
    RequireIdentity(api.Resolve(api.Context,session,&id,1,&location,1,&f.Error)==1 && std::string_view(location.ResourcePath)=="renamed.scene","renaming asset and metadata broke identity");
    std::strcpy(indexed[0].ProjectPath,"index sentinel");page.Total=77;
    RequireIdentity(!index.Read(index.Context,session,firstRevision,0,indexed.data(),1,&page,&f.Error) && std::string_view(f.Error.Code)=="project.asset_index_changed" &&
        page.Total==77 && std::string_view(indexed[0].ProjectPath)=="index sentinel","stale asset index pages mixed a new location projection or changed refused outputs");
    RequireIdentity(index.Read(index.Context,session,0,0,indexed.data(),1,&page,&f.Error) && page.Revision!=firstRevision && indexed[0].Asset==id &&
        std::string_view(indexed[0].ResourcePath)=="renamed.scene","asset relocation did not refresh the same metadata identity in the index");
    const auto renamedRevision=page.Revision;f.Write("Assets/renamed.scene","changed contents");
    RequireIdentity(index.Read(index.Context,session,renamedRevision,0,indexed.data(),1,&page,&f.Error) && page.Revision==renamedRevision,
        "asset index invented another source content revision authority");
    f.Write("Assets/duplicate.scene","duplicate");f.Write("Assets/duplicate.scene.tyemeta",metadata.Value());
    std::strcpy(location.ResourcePath,"sentinel");
    RequireIdentity(api.Resolve(api.Context,session,&id,1,&location,1,&f.Error)==0 && std::string_view(f.Error.Code)=="project.asset_identity_duplicate" &&
        std::string_view(location.ResourcePath)=="sentinel","duplicate identity selected a first match or changed output");
    page.Total=78;RequireIdentity(!index.Read(index.Context,session,0,0,indexed.data(),1,&page,&f.Error) && page.Total==78 &&
        std::string_view(f.Error.Code)=="project.asset_identity_duplicate","asset index accepted duplicated persistent identities");
    std::filesystem::remove(f.Root/"Assets/duplicate.scene");std::filesystem::remove(f.Root/"Assets/duplicate.scene.tyemeta");
    project_abi::ProjectAssetId secondId;RequireIdentity(api.Generate(api.Context,session,&secondId,&f.Error),"generate second index member");
    f.Write("Assets/Second.scene","second");f.Write("Assets/Second.scene.tyemeta",tye::project::EncodeProjectAssetMetadata(secondId).Value());
    RequireIdentity(index.Read(index.Context,session,0,0,indexed.data(),1,&page,&f.Error) && page.Total==2 && page.First==0 && page.Count==1,"asset index first page lost its total");
    const auto indexedFirst=indexed[0].Asset;const auto secondRevision=page.Revision;
    RequireIdentity(index.Read(index.Context,session,secondRevision,1,indexed.data(),1,&page,&f.Error) && page.First==1 && page.Count==1 && indexed[0].Asset!=indexedFirst,
        "asset index pagination duplicated or skipped its identity order");
    page.Total=79;RequireIdentity(!index.Read(index.Context,session,secondRevision,3,indexed.data(),1,&page,&f.Error) && page.Total==79 &&
        std::string_view(f.Error.Code)=="project.asset_index_range","asset index accepted an out-of-range continuation or changed refused output");
    std::filesystem::remove(f.Root/"Assets/Second.scene");page.Total=80;
    RequireIdentity(!index.Read(index.Context,session,0,0,indexed.data(),1,&page,&f.Error) && page.Total==80 && std::string_view(f.Error.Code)=="project.asset_source_unavailable",
        "asset index silently listed an orphaned metadata identity");f.Write("Assets/Second.scene","second");
    auto fileApi=AuthorFileProvider;fileApi.Context=&f.Owner;std::string bytes;
    project_abi::AuthorFileSink sink; sink.Context=&bytes;
    sink.Capture=[](void* p,const project_abi::AuthorFileInfo*,const std::uint8_t* data,std::uint64_t size,tye::abi::ModuleError*) noexcept->std::uint32_t{
        try{static_cast<std::string*>(p)->assign(reinterpret_cast<const char*>(data),size);return 1;}catch(...){return 0;}
    };
    project_abi::AuthorFileObservation observation;project_abi::AuthorFileDraft draft;
    RequireIdentity(fileApi.Read(fileApi.Context,session,View("Assets/renamed.scene.TYEMETA"),&sink,&observation,&f.Error)==1,"read identity author observation");
    project_abi::ProjectAssetId proposed;RequireIdentity(api.Generate(api.Context,session,&proposed,&f.Error)==1 && proposed!=id,"propose independent identity");
    auto replacement=tye::project::EncodeProjectAssetMetadata(proposed).Value();
    RequireIdentity(fileApi.Prepare(fileApi.Context,session,observation,reinterpret_cast<const std::uint8_t*>(replacement.data()),replacement.size(),&draft,&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.asset_identity_changed","ordinary metadata save replaced persistent asset identity");
    RequireIdentity(fileApi.Release(fileApi.Context,session,observation,&f.Error)==1 && CloseProject(&f.Owner,session,&f.Error)==1,"release asset author session");
    std::strcpy(candidate.ProjectPath,"retired sentinel");
    RequireIdentity(!api.LocatePath(api.Context,session,View("Assets/Retired.scene"),&candidate,&f.Error) &&
        std::string_view(candidate.ProjectPath)=="retired sentinel","retired asset path query reused a closed project session or changed refused output");
    page.Total=81;RequireIdentity(!index.Read(index.Context,session,0,0,indexed.data(),1,&page,&f.Error) && page.Total==81,"asset index revived a retired session or modified refused output");
    return 0;
}

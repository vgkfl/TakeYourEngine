#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorFileApi.hpp>
#include <ProjectManager/include/Support/tye/project/WorldDocument.hpp>
#include <ProjectManager/include/Support/tye/project/AssetMetadata.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetIndexApi.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>
#include <cerrno>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <cstring>
#include <vector>
#include <system_error>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tye::project::detail {
inline void (*AuthorBatchPublicationTestHook)(std::uint32_t)=nullptr;
inline void (*AssetIdentityBeforeCommitTestHook)(const std::filesystem::path&)=nullptr;
struct AuthorFileVersion final {
    std::uint64_t Device=0,Inode=0,Size=0;
    std::int64_t ModifiedSeconds=0,ModifiedNanos=0,ChangedSeconds=0,ChangedNanos=0;
    std::uint32_t Mode=0;
    friend bool operator==(const AuthorFileVersion&,const AuthorFileVersion&)=default;
};
inline AuthorFileVersion AuthorVersion(const struct stat& info) noexcept {
#if defined(__APPLE__)
    const auto modified=info.st_mtimespec,changed=info.st_ctimespec;
#else
    const auto modified=info.st_mtim,changed=info.st_ctim;
#endif
    return {static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino),static_cast<std::uint64_t>(info.st_size),
        modified.tv_sec,modified.tv_nsec,changed.tv_sec,changed.tv_nsec,static_cast<std::uint32_t>(info.st_mode)};
}
class AuthorFiles final {
public:
    struct OperationLock final {int Descriptor=-1;~OperationLock(){if(Descriptor>=0)::close(Descriptor);}};
private:
    struct Disk {
        bool Exists=false;
        AuthorFileVersion Version{};
        std::string Bytes;
        friend bool operator==(const Disk&,const Disk&)=default;
    };
    struct Observation {
        std::filesystem::path Path;
        Disk Original;
        std::size_t Drafts=0;
        bool Borrowed=false;
    };
    struct Draft {
        std::uint64_t ObservationId=0;
        std::filesystem::path Temporary;
        int Lock=-1;
        ~Draft(){if(!Temporary.empty())::unlink(Temporary.c_str());if(Lock>=0)::close(Lock);}
    };
    std::filesystem::path _root,_cache;
    std::uint64_t _session;
    mutable std::mutex _mutex;
    bool _live=true;
    std::uint64_t _nextObservation=1,_nextDraft=1,_bytes=0;
    std::map<std::uint64_t,std::shared_ptr<Observation>> _observations;
    std::map<std::uint64_t,std::unique_ptr<Draft>> _drafts;
    static constexpr std::size_t MaxObservations=32,MaxDrafts=8;
    static constexpr std::uint64_t MaxRetainedBytes=64ull*1024*1024;
    using AssetCatalog=std::map<std::pair<std::uint64_t,std::uint64_t>,std::filesystem::path>;

    static Result<Disk> ReadDisk(const std::filesystem::path& path,std::uint64_t capacity=abi::MaxAuthorFileBytes) {
        const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW);
        if(fd<0){if(errno==ENOENT)return Result<Disk>::Success({});return Result<Disk>::Failure("project.author_read_failed","Could not open the author file.");}
        struct Close{int Descriptor;~Close(){::close(Descriptor);}}close{fd};
        struct stat before{},after{},named{};
        if(::fstat(fd,&before)!=0 || !S_ISREG(before.st_mode) || before.st_size<0 || static_cast<std::uint64_t>(before.st_size)>abi::MaxAuthorFileBytes)
            return Result<Disk>::Failure("project.author_file_extent","Author file is not a bounded regular file.");
        if(static_cast<std::uint64_t>(before.st_size)>capacity)return Result<Disk>::Failure("project.author_capacity","Author retained-byte capacity is full.");
        Disk disk;disk.Exists=true;disk.Version=AuthorVersion(before);disk.Bytes.resize(before.st_size);
        std::size_t at=0;
        while(at<disk.Bytes.size()) {
            const auto n=::read(fd,disk.Bytes.data()+at,disk.Bytes.size()-at);
            if(n<0 && errno==EINTR)continue;
            if(n<=0)return Result<Disk>::Failure("project.author_read_failed","Author file changed or could not be read completely.");
            at+=static_cast<std::size_t>(n);
        }
        if(::fstat(fd,&after)!=0 || ::lstat(path.c_str(),&named)!=0 || AuthorVersion(after)!=disk.Version || AuthorVersion(named)!=disk.Version)
            return Result<Disk>::Failure("project.author_input_changed","Author input changed during the read.");
        return Result<Disk>::Success(std::move(disk));
    }
    Result<std::filesystem::path> Resolve(std::string_view logical) const {
        auto path=ResolveExistingPathWithinRoot(_root,logical);
        if(!path)path=ResolveCreatablePathWithinRoot(_root,logical);
        if(!path)return path;
        auto extension=path.Value().extension().string();
        for(char& c:extension)if(c>='A' && c<='Z')c+=char('a'-'A');
        if(logical.starts_with("Source/Assets/Rendering/") &&
           (logical.ends_with(".pass.json") || logical.ends_with(".pipeline.json") ||
            logical.ends_with(".probe.json") || logical.ends_with(".mesh.json") || logical.ends_with(".fullscreen.json") ||
            logical.ends_with(".compute.json") || logical.ends_with(".rendertexture.json") ||
            logical.ends_with(".gpubuffer.json") || logical.ends_with(".metalbin.json") || logical.ends_with(".metal")))return path;
        if(extension!=".world" && extension!=".scene" && extension!=".prefab" && extension!=".material" && extension!=".shader" && extension!=".tyedata" && extension!=".tyemeta")
            return Result<std::filesystem::path>::Failure("project.author_extension","This writer accepts World/content/material/shader files and asset metadata.");
        return path;
    }
    void CancelLocked(std::map<std::uint64_t,std::unique_ptr<Draft>>::iterator draft) {
        const auto observation=_observations.find(draft->second->ObservationId);
        if(observation!=_observations.end() && observation->second->Drafts)--observation->second->Drafts;
        _drafts.erase(draft);
    }
    Result<AssetCatalog> ScanAssets(const std::filesystem::path& assets) const {
        auto approved=CanonicalizeApprovedRoot(assets);
        if(!approved)return Result<AssetCatalog>::Failure(approved.GetError());
        AssetCatalog catalog;std::size_t entries=0;
        for(std::filesystem::recursive_directory_iterator it(approved.Value()),end;it!=end;++it) {
            if(++entries>32768)return Result<AssetCatalog>::Failure("project.asset_capacity","Asset metadata scan exceeds its entry capacity.");
            const auto name=it->path().filename().string();
            if(name.starts_with('.')){if(it->is_directory())it.disable_recursion_pending();continue;}
            auto extension=it->path().extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
            if(extension!=".tyemeta" || !it->is_regular_file())continue;
            auto metadata=ResolveExistingPathWithinRoot(approved.Value(),it->path().lexically_relative(approved.Value()).generic_string());
            if(!metadata)return Result<AssetCatalog>::Failure(metadata.GetError());
            auto disk=ReadDisk(metadata.Value(),65536);
            if(!disk || !disk.Value().Exists)return Result<AssetCatalog>::Failure("project.asset_metadata_changed","Asset metadata changed or could not be read: "+it->path().string());
            auto id=DecodeProjectAssetMetadata(disk.Value().Bytes);
            if(!id)return Result<AssetCatalog>::Failure(id.GetError().Code(),"Invalid asset metadata: "+it->path().string());
            auto source=it->path();source.replace_extension();
            if(!catalog.emplace(std::pair{id.Value().High,id.Value().Low},std::move(source)).second)
                return Result<AssetCatalog>::Failure("project.asset_identity_duplicate","Duplicate persistent asset identity: "+AssetIdText(id.Value()));
        }
        return Result<AssetCatalog>::Success(std::move(catalog));
    }
#include "AuthorFileBatch.inl"
public:
    AuthorFiles(std::filesystem::path root,std::uint64_t session):_root(std::move(root)),_cache(_root/".tye"/"Cache"),_session(session){}
    AuthorFiles(const AuthorFiles&)=delete;
    Result<std::unique_ptr<OperationLock>> AcquireOperation(bool exclusive=false){
        using Output=Result<std::unique_ptr<OperationLock>>;
        auto path=ResolveExistingPathWithinRoot(_root,".tye/Cache/Authoring/transaction.lock");if(!path)path=ResolveCreatablePathWithinRoot(_root,".tye/Cache/Authoring/transaction.lock");if(!path)return Output::Failure(path.GetError());
        std::filesystem::create_directories(path.Value().parent_path());
        auto lock=std::make_unique<OperationLock>();lock->Descriptor=::open(path.Value().c_str(),O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
        if(lock->Descriptor<0 || ::flock(lock->Descriptor,(exclusive?LOCK_EX:LOCK_SH)|LOCK_NB)!=0)return Output::Failure("project.author_busy","Another author file operation is active; retry this original operation.");
        auto pending=BatchDirectory();if(!pending)return Output::Failure(pending.GetError());
        if(std::filesystem::exists(pending.Value())){
            if(!exclusive && ::flock(lock->Descriptor,LOCK_EX|LOCK_NB)!=0)return Output::Failure("project.author_busy","Original author file recovery is waiting for current readers.");
            auto recovered=RecoverBatch();if(!recovered)return Output::Failure(recovered.GetError());
            if(!exclusive && ::flock(lock->Descriptor,LOCK_SH|LOCK_NB)!=0)return Output::Failure("project.author_busy","Author file recovery completed; retry its read admission.");
        }
        return Output::Success(std::move(lock));
    }
    void Retire(){std::lock_guard lock(_mutex);_live=false;_drafts.clear();_observations.clear();_bytes=0;}
    Result<abi::AuthorFileObservation> Read(std::string_view logical,abi::AuthorFileSink& sink,::tye::abi::ModuleError* error) {
        if(sink.StructSize<sizeof(sink) || sink.Reserved || !sink.Capture)
            return Result<abi::AuthorFileObservation>::Failure("project.author_sink_invalid","A complete copied-byte sink is required.");
        std::shared_ptr<Observation> observation;std::uint64_t identity=0;
        {
            std::lock_guard lock(_mutex);
            if(!_live)return Result<abi::AuthorFileObservation>::Failure("project.author_session_retired","The author session is closed.");
            if(_observations.size()>=MaxObservations)return Result<abi::AuthorFileObservation>::Failure("project.author_capacity","Author observation capacity is full.");
            auto path=Resolve(logical);if(!path)return Result<abi::AuthorFileObservation>::Failure(path.GetError());
            auto input=ReadDisk(path.Value(),MaxRetainedBytes-_bytes);if(!input)return Result<abi::AuthorFileObservation>::Failure(input.GetError());
            if(input.Value().Bytes.size()>MaxRetainedBytes-_bytes)return Result<abi::AuthorFileObservation>::Failure("project.author_capacity","Author retained-byte capacity is full.");
            identity=TakeIdentity(_nextObservation);if(!identity)return Result<abi::AuthorFileObservation>::Failure("project.author_identity_exhausted","Author observation identity is exhausted.");
            observation=std::make_shared<Observation>();observation->Path=std::move(path).Value();observation->Original=std::move(input).Value();observation->Borrowed=true;
            _observations.emplace(identity,observation);_bytes+=observation->Original.Bytes.size();
        }
        const abi::AuthorFileInfo info{sizeof(abi::AuthorFileInfo),observation->Original.Exists?1u:0u,observation->Original.Bytes.size()};
        const auto accepted=sink.Capture(sink.Context,&info,reinterpret_cast<const std::uint8_t*>(observation->Original.Bytes.data()),info.Bytes,error);
        std::lock_guard lock(_mutex);observation->Borrowed=false;
        if(!accepted || !_live) {
            const auto found=_observations.find(identity);
            if(found!=_observations.end()){_bytes-=observation->Original.Bytes.size();_observations.erase(found);}
            return Result<abi::AuthorFileObservation>::Failure("project.author_capture_rejected","The author sink rejected the snapshot or its session closed.");
        }
        return Result<abi::AuthorFileObservation>::Success({identity,_session});
    }
    Result<abi::AuthorFileObservationInfo> Describe(abi::AuthorFileObservation handle)const {
        using Output=Result<abi::AuthorFileObservationInfo>;std::lock_guard lock(_mutex);const auto found=_observations.find(handle.Value);
        if(!_live || !handle.Value || handle.Session!=_session || found==_observations.end())return Output::Failure("project.author_observation_stale","The original author observation is not live in this session.");
        const auto& value=*found->second;const auto path=value.Path.lexically_relative(_root).generic_string();abi::AuthorFileObservationInfo info;
        if(path.empty() || path.size()>=sizeof(info.ProjectPath))return Output::Failure("project.author_path_capacity","The original observation path exceeds its copied contract.");
        info.Exists=value.Original.Exists?1u:0u;info.Bytes=value.Original.Bytes.size();std::memcpy(info.ProjectPath,path.data(),path.size());return Output::Success(info);
    }
    Result<abi::AuthorFileDraft> Prepare(abi::AuthorFileObservation handle,const std::uint8_t* bytes,std::uint64_t size) {
        if(!handle.Value || handle.Session!=_session || size>abi::MaxAuthorFileBytes || (size && !bytes))return Result<abi::AuthorFileDraft>::Failure("project.author_write_invalid","A live observation from this session and bounded candidate bytes are required.");
        std::lock_guard lock(_mutex);const auto found=_observations.find(handle.Value);
        if(!_live || found==_observations.end())return Result<abi::AuthorFileDraft>::Failure("project.author_observation_stale","The author observation is no longer live.");
        if(_drafts.size()>=MaxDrafts || found->second->Drafts)return Result<abi::AuthorFileDraft>::Failure("project.author_busy","A write is already pending or author draft capacity is full.");
        auto& observation=*found->second;
        auto path=Resolve(observation.Path.lexically_relative(_root).generic_string());
        if(!path || path.Value()!=observation.Path)return Result<abi::AuthorFileDraft>::Failure("project.author_input_changed","Author path ownership changed.");
        auto extension=path.Value().extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
        if(extension==".world") {
            auto valid=ParseWorldDocument({reinterpret_cast<const char*>(bytes),static_cast<std::size_t>(size)});
            if(!valid)return Result<abi::AuthorFileDraft>::Failure(valid.GetError());
        }
        if(extension==".tyemeta") {
            auto valid=DecodeProjectAssetMetadata({reinterpret_cast<const char*>(bytes),static_cast<std::size_t>(size)});
            if(!valid)return Result<abi::AuthorFileDraft>::Failure(valid.GetError());
            if(observation.Original.Exists){auto original=DecodeProjectAssetMetadata(observation.Original.Bytes);
                if(!original || original.Value()!=valid.Value())return Result<abi::AuthorFileDraft>::Failure("project.asset_identity_changed","An existing asset identity cannot be replaced by an ordinary save.");}
        }
        auto draft=std::make_unique<Draft>();draft->ObservationId=handle.Value;
        const auto locks=_cache/"Authoring"/"Locks";std::filesystem::create_directories(locks);
        const auto lockPath=locks/(std::to_string(MakeTypeId(observation.Path.generic_string()))+".lock");
        draft->Lock=::open(lockPath.c_str(),O_CREAT|O_RDWR|O_NOFOLLOW,0600);
        if(draft->Lock<0 || ::flock(draft->Lock,LOCK_EX|LOCK_NB)!=0)return Result<abi::AuthorFileDraft>::Failure("project.author_busy","Another writer owns this author file.");
        auto current=ReadDisk(observation.Path);
        if(!current)return Result<abi::AuthorFileDraft>::Failure(current.GetError());
        if(current.Value()!=observation.Original)return Result<abi::AuthorFileDraft>::Failure("project.author_input_changed","Author file changed after it was opened.");
        std::filesystem::create_directories(observation.Path.parent_path());
        auto pattern=(observation.Path.parent_path()/("."+observation.Path.filename().string()+".tye-author-XXXXXX")).string();
        const int fd=::mkstemp(pattern.data());
        if(fd<0)return Result<abi::AuthorFileDraft>::Failure("project.author_write_failed","Could not prepare an author temporary file.");
        draft->Temporary=pattern;struct Close{int Descriptor;~Close(){if(Descriptor>=0)::close(Descriptor);}}close{fd};
        std::size_t at=0;
        while(at<size){const auto n=::write(fd,bytes+at,size-at);if(n<0 && errno==EINTR)continue;if(n<=0)return Result<abi::AuthorFileDraft>::Failure("project.author_write_failed","Could not write complete author candidate.");at+=static_cast<std::size_t>(n);}
        if((observation.Original.Exists && ::fchmod(fd,observation.Original.Version.Mode&07777)!=0) || ::fsync(fd)!=0)
            return Result<abi::AuthorFileDraft>::Failure("project.author_write_failed","Could not flush the author candidate.");
        const auto closed=::close(fd);close.Descriptor=-1;
        if(closed!=0)return Result<abi::AuthorFileDraft>::Failure("project.author_write_failed","Could not close the author candidate.");
        const auto identity=TakeIdentity(_nextDraft);if(!identity)return Result<abi::AuthorFileDraft>::Failure("project.author_identity_exhausted","Author draft identity is exhausted.");
        _drafts.emplace(identity,std::move(draft));++observation.Drafts;
        return Result<abi::AuthorFileDraft>::Success({identity,_session});
    }
    Result<abi::AuthorFileCommit> Commit(abi::AuthorFileDraft handle) {
        if(handle.Session!=_session)return Result<abi::AuthorFileCommit>::Failure("project.author_draft_stale","The author draft belongs to another session.");
        std::lock_guard lock(_mutex);const auto found=_drafts.find(handle.Value);
        if(!_live || found==_drafts.end())return Result<abi::AuthorFileCommit>::Failure("project.author_draft_stale","The author draft is no longer live.");
        const auto& observation=*_observations.at(found->second->ObservationId);
        auto path=Resolve(observation.Path.lexically_relative(_root).generic_string());auto current=ReadDisk(observation.Path);
        if(!current && current.GetError().Code()=="project.author_read_failed")
            return Result<abi::AuthorFileCommit>::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::RetryableFailure,1,0});
        if(!path || path.Value()!=observation.Path || !current || current.Value()!=observation.Original) {
            CancelLocked(found);return Result<abi::AuthorFileCommit>::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::Conflict,0,0});
        }
        auto& draft=*found->second;
        const auto code=observation.Original.Exists?::rename(draft.Temporary.c_str(),observation.Path.c_str()):
            ::link(draft.Temporary.c_str(),observation.Path.c_str());
        if(code!=0) {
            if(!observation.Original.Exists && errno==EEXIST){CancelLocked(found);return Result<abi::AuthorFileCommit>::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::Conflict,0,0});}
            return Result<abi::AuthorFileCommit>::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::RetryableFailure,1,0});
        }
        CancelLocked(found);return Result<abi::AuthorFileCommit>::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::Committed,0,0});
    }
    Result<void> Cancel(abi::AuthorFileDraft handle){if(handle.Session!=_session)return Result<void>::Failure("project.author_draft_stale","The author draft belongs to another session.");std::lock_guard lock(_mutex);const auto found=_drafts.find(handle.Value);if(found!=_drafts.end())CancelLocked(found);return Result<void>::Success();}
    Result<void> Release(abi::AuthorFileObservation handle){
        if(handle.Session!=_session)return Result<void>::Failure("project.author_observation_stale","The author observation belongs to another session.");
        std::lock_guard lock(_mutex);const auto found=_observations.find(handle.Value);
        if(found==_observations.end())return Result<void>::Failure("project.author_observation_stale","The author observation is already released.");
        if(found->second->Drafts || found->second->Borrowed)return Result<void>::Failure("project.author_busy","The author observation still has a write or borrowed sink.");
        _bytes-=found->second->Original.Bytes.size();_observations.erase(found);return Result<void>::Success();
    }
    Result<abi::ProjectAssetPath> LocateAssetPath(const std::filesystem::path& assets,std::string_view logical){
        using Output=Result<abi::ProjectAssetPath>;std::lock_guard lock(_mutex);
        if(!_live)return Output::Failure("project.author_session_retired","The project asset session is closed.");
        auto path=ResolveExistingPathWithinRoot(_root,logical);if(!path)path=ResolveCreatablePathWithinRoot(_root,logical);
        if(!path)return Output::Failure(path.GetError());
        auto approved=CanonicalizeApprovedRoot(assets);if(!approved)return Output::Failure(approved.GetError());
        if(path.Value()==approved.Value() || !path_contract_detail::IsWithin(approved.Value(),path.Value()))
            return Output::Failure("project.asset_path_outside_root","Choose a file inside this project's committed asset root.");
        const auto resource=path.Value().lexically_relative(approved.Value());
        for(const auto& part:resource)if(part.native().starts_with('.'))
            return Output::Failure("project.asset_path_unindexed","Asset metadata under a hidden path is not indexed; choose a visible asset path.");
        const auto projectPath=path.Value().lexically_relative(_root).generic_string(),resourcePath=resource.generic_string();
        abi::ProjectAssetPath output;
        if(projectPath.size()>=sizeof(output.ProjectPath) || resourcePath.size()>=sizeof(output.ResourcePath))
            return Output::Failure("project.asset_path_extent","Asset path exceeds copied interface capacity.");
        std::memcpy(output.ProjectPath,projectPath.data(),projectPath.size());std::memcpy(output.ResourcePath,resourcePath.data(),resourcePath.size());
        return Output::Success(output);
    }
    Result<abi::ProjectAssetLocation> EnsureAssetIdentity(const std::filesystem::path& assets,std::string_view logical){
        using Output=Result<abi::ProjectAssetLocation>;
        auto located=LocateAssetPath(assets,logical);if(!located)return Output::Failure(located.GetError());
        const auto path=_root/located.Value().ProjectPath;const auto extension=LowerExtension(path);
        if(extension!=".png" && extension!=".fbx" && extension!=".wav")return Output::Failure("project.asset_registration_type","Explicit identity registration accepts existing PNG, FBX or WAV sources.");
        auto catalog=ScanAssets(assets);if(!catalog)return Output::Failure(catalog.GetError());std::optional<abi::ProjectAssetId> existingIdentity;
        for(const auto& [identity,source]:catalog.Value())if(source==path){
            if(existingIdentity)return Output::Failure("project.asset_source_identity_ambiguous","The source already has more than one metadata identity; retain them for explicit repair.");existingIdentity=abi::ProjectAssetId{identity.first,identity.second};}
        // Inspect special files without waiting for a FIFO writer/device. The
        // descriptor must prove a regular source before registration proceeds.
        const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
        if(fd<0)return Output::Failure("project.asset_source_unavailable","The selected import source is unavailable.");
        struct SourceGuard {int Descriptor;~SourceGuard(){::close(Descriptor);}}sourceGuard{fd};struct stat before{},after{},named{};
        if(::fstat(fd,&before)!=0 || !S_ISREG(before.st_mode) || before.st_size<0)return Output::Failure("project.asset_source_unavailable","Identity registration requires an existing regular source.");
        std::string metadata;bool exists=false;abi::AuthorFileObservation observation;abi::AuthorFileSink sink;
        struct Capture {std::string* Bytes;bool* Exists;};Capture capture{&metadata,&exists};sink.Context=&capture;
        sink.Capture=+[](void* raw,const abi::AuthorFileInfo* info,const std::uint8_t* bytes,std::uint64_t size,::tye::abi::ModuleError*)noexcept->std::uint32_t{
            try{auto& value=*static_cast<Capture*>(raw);if(size>65536)return 0;value.Bytes->assign(reinterpret_cast<const char*>(bytes),size);*value.Exists=info->Exists!=0;return 1;}catch(...){return 0;}};
        ::tye::abi::ModuleError error{};auto read=Read(std::string(located.Value().ProjectPath)+".tyemeta",sink,&error);if(!read)return Output::Failure(read.GetError());observation=read.Value();
        struct ObservationGuard {AuthorFiles& Owner;abi::AuthorFileObservation Observation;abi::AuthorFileDraft Draft;~ObservationGuard(){if(Draft.Value)(void)Owner.Cancel(Draft);(void)Owner.Release(Observation);}}guard{*this,observation,{}};
        abi::ProjectAssetId id;
        if(exists){auto parsed=DecodeProjectAssetMetadata(metadata);if(!parsed)return Output::Failure(parsed.GetError());id=parsed.Value();}
        else if(existingIdentity){id=*existingIdentity;exists=true;}
        else {
            auto generated=GenerateAssetId(assets);if(!generated)return Output::Failure(generated.GetError());id=generated.Value();auto encoded=EncodeProjectAssetMetadata(id);if(!encoded)return Output::Failure(encoded.GetError());
            auto prepared=Prepare(observation,reinterpret_cast<const std::uint8_t*>(encoded.Value().data()),encoded.Value().size());if(!prepared)return Output::Failure(prepared.GetError());guard.Draft=prepared.Value();
        }
        if(AssetIdentityBeforeCommitTestHook)AssetIdentityBeforeCommitTestHook(path);
        if(::fstat(fd,&after)!=0 || ::lstat(path.c_str(),&named)!=0 || AuthorVersion(before)!=AuthorVersion(after) || AuthorVersion(before)!=AuthorVersion(named))return Output::Failure("project.asset_source_changed","The original import source changed during identity registration; retry its current source.");
        if(!exists){auto committed=Commit(guard.Draft);if(!committed)return Output::Failure(committed.GetError());if(!committed.Value().DraftLive)guard.Draft={};
            if(committed.Value().Status!=abi::AuthorFileWriteStatus::Committed)return Output::Failure("project.asset_metadata_conflict","Another metadata writer won; the original metadata is retained.");}
        const std::array ids{id};auto resolved=ResolveAssets(assets,ids);if(!resolved)return Output::Failure(resolved.GetError());
        if(std::string_view(resolved.Value().front().ProjectPath)!=located.Value().ProjectPath)return Output::Failure("project.asset_location_changed","The registered identity moved from its selected source; refresh the selection.");
        return Output::Success(resolved.Value().front());
    }
    Result<std::vector<abi::ProjectAssetLocation>> ResolveAssets(const std::filesystem::path& assets,std::span<const abi::ProjectAssetId> requested){
        if(requested.size()>4096)return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.asset_capacity","Asset query exceeds batch capacity.");
        std::lock_guard lock(_mutex);
        if(!_live)return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.author_session_retired","The project asset session is closed.");
        for(auto id:requested)if(!id.IsValid())return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.asset_id_invalid","Asset query requires nonzero identities.");
        auto catalog=ScanAssets(assets);if(!catalog)return Result<std::vector<abi::ProjectAssetLocation>>::Failure(catalog.GetError());
        std::vector<abi::ProjectAssetLocation> output;output.reserve(requested.size());
        for(auto id:requested){
            const auto found=catalog.Value().find({id.High,id.Low});
            if(found==catalog.Value().end())return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.asset_missing","Asset identity was not found: "+AssetIdText(id));
            auto resolved=ResolveExistingPathWithinRoot(assets,found->second.lexically_relative(assets).generic_string());
            if(!resolved || !std::filesystem::is_regular_file(resolved.Value()))return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.asset_source_unavailable","Asset source is unavailable: "+found->second.string());
            const auto projectPath=found->second.lexically_relative(_root).generic_string(),resourcePath=found->second.lexically_relative(assets).generic_string();
            abi::ProjectAssetLocation location;location.Asset=id;
            if(projectPath.size()>=sizeof(location.ProjectPath) || resourcePath.size()>=sizeof(location.ResourcePath))return Result<std::vector<abi::ProjectAssetLocation>>::Failure("project.asset_path_extent","Asset path exceeds copied interface capacity.");
            std::memcpy(location.ProjectPath,projectPath.data(),projectPath.size());std::memcpy(location.ResourcePath,resourcePath.data(),resourcePath.size());output.push_back(location);
        }
        return Result<std::vector<abi::ProjectAssetLocation>>::Success(std::move(output));
    }
    Result<abi::ProjectAssetId> GenerateAssetId(const std::filesystem::path& assets){
        std::lock_guard lock(_mutex);
        if(!_live)return Result<abi::ProjectAssetId>::Failure("project.author_session_retired","The project asset session is closed.");
        auto catalog=ScanAssets(assets);if(!catalog)return Result<abi::ProjectAssetId>::Failure(catalog.GetError());
        std::random_device random;
        for(unsigned attempt=0;attempt<32;++attempt){abi::ProjectAssetId id{(std::uint64_t(random())<<32)^random(),(std::uint64_t(random())<<32)^random()};
            if(id.IsValid() && !catalog.Value().contains({id.High,id.Low}))return Result<abi::ProjectAssetId>::Success(id);}
        return Result<abi::ProjectAssetId>::Failure("project.asset_identity_unavailable","Could not propose an unused asset identity.");
    }
    struct IndexResult {std::vector<abi::ProjectAssetLocation> Rows;abi::ProjectAssetIndexPage Page;};
    Result<IndexResult> ReadAssetIndex(const std::filesystem::path& assets,std::uint64_t expected,std::uint32_t first,std::uint32_t capacity){
        using Output=Result<IndexResult>;std::lock_guard lock(_mutex);
        if(!_live)return Output::Failure("project.author_session_retired","The project asset session is closed.");
        if(capacity>abi::MaxAssetIndexPage)return Output::Failure("project.asset_index_capacity","Asset index pages exceed their copied row capacity.");
        auto catalog=ScanAssets(assets);if(!catalog)return Output::Failure(catalog.GetError());
        std::uint64_t revision=MakeTypeId("tye.project.asset_index.projection.v1");
        const auto append=[&](std::string_view value){for(unsigned char byte:value){revision^=byte;revision*=1099511628211ull;}revision^=255;revision*=1099511628211ull;};
        for(const auto& [identity,path]:catalog.Value()){
            auto source=ResolveExistingPathWithinRoot(assets,path.lexically_relative(assets).generic_string());
            if(!source || !std::filesystem::is_regular_file(source.Value()))return Output::Failure("project.asset_source_unavailable","An indexed asset has no regular source: "+path.lexically_relative(_root).generic_string());
            append(AssetIdText({identity.first,identity.second}));append(path.lexically_relative(_root).generic_string());
        }
        if(!revision)revision=1;
        if(expected && expected!=revision)return Output::Failure("project.asset_index_changed","Asset identities or locations changed; restart the original index observation.");
        if(first>catalog.Value().size())return Output::Failure("project.asset_index_range","Asset index offset exceeds its current projection.");
        IndexResult result;result.Page.First=first;result.Page.Total=static_cast<std::uint32_t>(catalog.Value().size());result.Page.Revision=revision;
        result.Page.Count=std::min<std::uint32_t>(capacity,result.Page.Total-first);result.Rows.reserve(result.Page.Count);
        auto at=catalog.Value().begin();std::advance(at,first);
        for(std::uint32_t i=0;i<result.Page.Count;++i,++at){abi::ProjectAssetLocation row;row.Asset={at->first.first,at->first.second};
            const auto logical=at->second.lexically_relative(_root).generic_string(),resource=at->second.lexically_relative(assets).generic_string();
            if(logical.size()>=sizeof(row.ProjectPath) || resource.size()>=sizeof(row.ResourcePath))return Output::Failure("project.asset_path_extent","Asset index path exceeds its copied row contract.");
            std::memcpy(row.ProjectPath,logical.data(),logical.size());std::memcpy(row.ResourcePath,resource.data(),resource.size());result.Rows.push_back(row);
        }
        return Output::Success(std::move(result));
    }
};
} // namespace tye::project::detail

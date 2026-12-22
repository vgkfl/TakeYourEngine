// Private portion of AuthorFiles. The original session/file owner holds its
// operation flock across recovery, validation and publication.
struct BatchEntry {
    std::shared_ptr<Observation> Input;
    Disk After;
};
static Result<void> WriteBatchBytes(const std::filesystem::path& path,std::string_view bytes,std::uint32_t mode=0600){
    const int fd=::open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,mode);
    if(fd<0)return Result<void>::Failure("project.author_batch_io","Could not create a complete author batch file.");
    struct Close {int Value;~Close(){if(Value>=0)::close(Value);}} close{fd};
    std::size_t at=0;while(at<bytes.size()){
        const auto n=::write(fd,bytes.data()+at,bytes.size()-at);if(n<0 && errno==EINTR)continue;
        if(n<=0)return Result<void>::Failure("project.author_batch_io","Could not write a complete author batch file.");at+=static_cast<std::size_t>(n);
    }
    if(::fchmod(fd,mode&07777)!=0 || ::fsync(fd)!=0)return Result<void>::Failure("project.author_batch_io","Could not flush an author batch file.");
    const auto closed=::close(fd);close.Value=-1;
    return closed==0?Result<void>::Success():Result<void>::Failure("project.author_batch_io","Could not close an author batch file.");
}
static bool SameBatchValue(const Disk& a,const Disk& b){return a.Exists==b.Exists && (!a.Exists || a.Bytes==b.Bytes);}
static std::string LowerExtension(const std::filesystem::path& path){
    auto extension=path.extension().string();for(char& c:extension)if(c>='A' && c<='Z')c+=char('a'-'A');return extension;
}
Result<std::filesystem::path> BatchDirectory()const{
    constexpr std::string_view logical=".tye/Backups/Authoring/Pending";
    auto path=ResolveExistingPathWithinRoot(_root,logical);if(!path)path=ResolveCreatablePathWithinRoot(_root,logical);
    if(path && path.Value()!=(_root/logical).lexically_normal())return Result<std::filesystem::path>::Failure("project.author_batch_recovery_path","The author recovery directory must retain its original project-owned path.");
    return path;
}
Result<void> ReplaceBatchValue(const std::filesystem::path& target,const Disk& value,bool noOverwrite=false){
    if(!value.Exists){if(::unlink(target.c_str())==0 || errno==ENOENT)return Result<void>::Success();return Result<void>::Failure("project.author_batch_io","Could not retire the original author file.");}
    std::filesystem::create_directories(target.parent_path());
    auto scratch=(target.parent_path()/("."+target.filename().string()+".tye-batch-XXXXXX")).string();
    const int fd=::mkstemp(scratch.data());if(fd<0)return Result<void>::Failure("project.author_batch_io","Could not reserve an atomic author replacement.");
    ::close(fd);
    struct Cleanup {std::string Path;~Cleanup(){::unlink(Path.c_str());}} cleanup{scratch};
    if(::unlink(scratch.c_str())!=0)return Result<void>::Failure("project.author_batch_io","Could not prepare an atomic author replacement.");
    auto written=WriteBatchBytes(scratch,value.Bytes,value.Version.Mode?value.Version.Mode:0644);if(!written)return written;
    const auto published=noOverwrite ? ::link(scratch.c_str(),target.c_str()) : ::rename(scratch.c_str(),target.c_str());
    if(published!=0)return Result<void>::Failure("project.author_batch_io","Could not publish an atomic author replacement.");
    return Result<void>::Success();
}
Result<void> FinishBatchDirectory(const std::filesystem::path& directory){
    // Keep before/after copies recoverable. Only this exact transaction folder
    // is moved; no project/asset tree is recursively removed.
    auto archived=(directory.parent_path()/"Saved-XXXXXX").string();
    if(!::mkdtemp(archived.data()))return Result<void>::Failure("project.author_batch_recovery","Could not retain the completed author transaction backup.");
    if(::rename(directory.c_str(),archived.c_str())!=0){::rmdir(archived.c_str());return Result<void>::Failure("project.author_batch_recovery","Could not archive the completed author transaction.");}
    return Result<void>::Success();
}
Result<void> RecoverBatch(){
    auto resolved=BatchDirectory();if(!resolved)return Result<void>::Failure(resolved.GetError());const auto& directory=resolved.Value();
    if(!std::filesystem::exists(directory))return Result<void>::Success();
    auto journal=ReadDisk(directory/"journal.json",65536);if(!journal)return Result<void>::Failure(journal.GetError());
    if(!journal.Value().Exists){
        // Preparation never touched targets before publishing its journal.
        // Preserve any interrupted prepared bytes for inspection/recovery.
        return FinishBatchDirectory(directory);
    }
    json::Json input(nullptr);std::string error;
    if(!json::Parser(journal.Value().Bytes).Parse(input,error) || !input.AsObject() || !json::Schema(*input.AsObject(),1))return Result<void>::Failure("project.author_batch_recovery","Invalid author recovery journal; retained backups require explicit repair.");
    const auto* value=json::Find(*input.AsObject(),"files");const auto* files=value?value->AsArray():nullptr;
    if(!files || files->empty() || files->size()>4)return Result<void>::Failure("project.author_batch_recovery","Invalid author recovery extent.");
    const bool committed=std::filesystem::exists(directory/"committed");
    struct Recovery {std::filesystem::path Target;Disk Before,After;};std::vector<Recovery> recovery;recovery.reserve(files->size());
    std::set<std::filesystem::path> unique;
    for(std::size_t i=0;i<files->size();++i){const auto* row=(*files)[i].AsObject();std::string path;
        if(!row || !json::Only(*row,{"path","before","after"}) || !json::RequiredString(*row,"path",path))return Result<void>::Failure("project.author_batch_recovery","Invalid author recovery path.");
        const auto* before=json::Find(*row,"before");const auto* after=json::Find(*row,"after");
        if(!before || !after || !before->AsBool() || !after->AsBool())return Result<void>::Failure("project.author_batch_recovery","Invalid author recovery presence.");
        auto target=Resolve(path);if(!target || !unique.insert(target.Value()).second)return Result<void>::Failure("project.author_batch_recovery","Author recovery path ownership changed.");
        Recovery entry;entry.Target=target.Value();
        if(*before->AsBool()){auto disk=ReadDisk(directory/(std::to_string(i)+".before"));if(!disk || !disk.Value().Exists)return Result<void>::Failure("project.author_batch_recovery","Missing original author recovery bytes.");entry.Before=std::move(disk).Value();}
        if(*after->AsBool()){auto disk=ReadDisk(directory/(std::to_string(i)+".after"));if(!disk || !disk.Value().Exists)return Result<void>::Failure("project.author_batch_recovery","Missing candidate author recovery bytes.");entry.After=std::move(disk).Value();}
        auto actual=ReadDisk(entry.Target);if(!actual || (!SameBatchValue(actual.Value(),entry.Before) && !SameBatchValue(actual.Value(),entry.After)))
            return Result<void>::Failure("project.author_batch_recovery_conflict","Author recovery found an external edit; original and candidate backups are retained.");
        recovery.push_back(std::move(entry));
    }
    for(auto it=recovery.rbegin();it!=recovery.rend();++it){const auto& desired=committed?it->After:it->Before;auto current=ReadDisk(it->Target);
        if(!current)return Result<void>::Failure(current.GetError());
        if(!SameBatchValue(current.Value(),desired)){auto replaced=ReplaceBatchValue(it->Target,desired);if(!replaced)return replaced;}
    }
    return FinishBatchDirectory(directory);
}
static bool ContainsAssetIdentity(const json::Json& value,const std::set<std::string>& ids){
    if(const auto* text=value.AsString()){auto parsed=ParseAssetId(*text);return parsed && ids.contains(AssetIdText(parsed.Value()));}
    if(const auto* array=value.AsArray())for(const auto& item:*array)if(ContainsAssetIdentity(item,ids))return true;
    if(const auto* object=value.AsObject())for(const auto& [key,item]:*object){(void)key;if(ContainsAssetIdentity(item,ids))return true;}
    return false;
}
Result<void> ValidateBatchReferences(const std::vector<BatchEntry>& entries,const std::set<std::string>& removed){
    if(removed.empty())return Result<void>::Success();
    std::map<std::filesystem::path,const Disk*> candidates;for(const auto& entry:entries)candidates.emplace(entry.Input->Path,&entry.After);
    std::size_t count=0;std::uint64_t bytes=0;
    for(std::filesystem::recursive_directory_iterator it(_root),end;it!=end;++it){
        if(++count>32768)return Result<void>::Failure("project.author_reference_capacity","Reference validation exceeds its bounded project inventory.");
        const auto relative=it->path().lexically_relative(_root);const auto name=it->path().filename().string();const auto logical=relative.generic_string();
        // Other author routes may be hidden. Exclude only derived data and
        // owner backups, never an arbitrary explicit World directory.
        if(it->is_directory() && (name==".git" || name==".build" || logical==".tye/Cache" || logical==".tye/Build" || logical==".tye/Backups" || logical==".tye/Index")){
            it.disable_recursion_pending();continue;
        }
        const auto extension=LowerExtension(it->path());
        // Content removal checks World/Scene/Prefab identities. Render assets
        // can only relocate unchanged pairs here, so their identity survives
        // without interpreting another domain owner's binary format.
        if(extension!=".world" && extension!=".scene" && extension!=".prefab" && extension!=".tyedata")continue;
        if(!it->is_regular_file())continue;
        auto resolved=ResolveExistingPathWithinRoot(_root,it->path().lexically_relative(_root).generic_string());if(!resolved)return Result<void>::Failure(resolved.GetError());
        Disk current;const auto replacement=candidates.find(resolved.Value());
        if(replacement!=candidates.end())current=*replacement->second;else {auto disk=ReadDisk(resolved.Value(),MaxRetainedBytes-bytes);if(!disk)return Result<void>::Failure(disk.GetError());current=std::move(disk).Value();}
        if(!current.Exists)continue;
        if(current.Bytes.size()>MaxRetainedBytes-bytes)return Result<void>::Failure("project.author_reference_capacity","Reference validation exceeds its retained-byte capacity.");bytes+=current.Bytes.size();
        json::Json document(nullptr);std::string error;
        if(!json::Parser(current.Bytes).Parse(document,error))return Result<void>::Failure("project.author_reference_invalid","Cannot prove asset removal safe while another author file is invalid: "+it->path().string());
        if(ContainsAssetIdentity(document,removed))return Result<void>::Failure("project.asset_referenced","The content asset is still referenced by "+it->path().lexically_relative(_root).generic_string());
    }
    return Result<void>::Success();
}
public:
Result<abi::AuthorFileCommit> ApplyBatch(std::span<const abi::AuthorFileChange> changes){
    using Output=Result<abi::AuthorFileCommit>;std::lock_guard lock(_mutex);
    if(!_live || changes.empty() || changes.size()>4)return Output::Failure("project.author_batch_invalid","A live session and one to four author file changes are required.");
    std::vector<BatchEntry> entries;entries.reserve(changes.size());std::set<std::filesystem::path> paths;std::uint64_t bytes=0;
    std::vector<std::unique_ptr<OperationLock>> pathLocks;pathLocks.reserve(changes.size());
    std::set<std::string> removed;
    for(const auto& change:changes){const auto found=_observations.find(change.Expected.Value);
        if(change.Expected.Session!=_session || found==_observations.end() || found->second->Drafts || found->second->Borrowed || change.Reserved ||
            change.Count>abi::MaxAuthorFileBytes || (change.Count && !change.Bytes) || (change.Kind!=abi::AuthorFileChangeKind::Write && change.Kind!=abi::AuthorFileChangeKind::Remove))
            return Output::Failure("project.author_batch_invalid","A batch needs distinct, idle original observations and complete bounded candidates.");
        const auto& observation=found->second;if(!paths.insert(observation->Path).second)return Output::Failure("project.author_batch_invalid","An author path occurs twice in the batch.");
        auto path=Resolve(observation->Path.lexically_relative(_root).generic_string());auto actual=ReadDisk(observation->Path);
        if(!path || path.Value()!=observation->Path || !actual || actual.Value()!=observation->Original)return Output::Failure("project.author_input_changed","An author batch input changed after it was observed.");
        const auto logicalLock=".tye/Cache/Authoring/Locks/"+std::to_string(MakeTypeId(observation->Path.generic_string()))+".lock";
        auto lockPath=ResolveExistingPathWithinRoot(_root,logicalLock);if(!lockPath)lockPath=ResolveCreatablePathWithinRoot(_root,logicalLock);if(!lockPath)return Output::Failure(lockPath.GetError());
        std::filesystem::create_directories(lockPath.Value().parent_path());auto pathLock=std::make_unique<OperationLock>();
        pathLock->Descriptor=::open(lockPath.Value().c_str(),O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
        if(pathLock->Descriptor<0 || ::flock(pathLock->Descriptor,LOCK_EX|LOCK_NB)!=0)return Output::Failure("project.author_busy","Another writer owns an author batch path.");pathLocks.push_back(std::move(pathLock));
        BatchEntry entry;entry.Input=observation;const auto extension=LowerExtension(observation->Path);
        if(change.Kind==abi::AuthorFileChangeKind::Write){entry.After.Exists=true;entry.After.Version.Mode=observation->Original.Exists?observation->Original.Version.Mode:0644;
            if(change.Count)entry.After.Bytes.assign(reinterpret_cast<const char*>(change.Bytes),change.Count);
            if(extension==".world"){auto valid=ParseWorldDocument(entry.After.Bytes);if(!valid)return Output::Failure(valid.GetError());}
            if(extension==".tyemeta"){auto id=DecodeProjectAssetMetadata(entry.After.Bytes);if(!id)return Output::Failure(id.GetError());
                if(observation->Original.Exists){auto old=DecodeProjectAssetMetadata(observation->Original.Bytes);if(!old || old.Value()!=id.Value())return Output::Failure("project.asset_identity_changed","Batch writes cannot replace an asset identity.");}}
        }else if(change.Bytes || change.Count || !observation->Original.Exists || (extension!=".scene" && extension!=".prefab" && extension!=".material" && extension!=".shader" && extension!=".tyedata" && extension!=".tyemeta"))return Output::Failure("project.author_batch_remove_invalid","Removal requires an original supported source and its metadata.");
        const auto retained=observation->Original.Bytes.size()+entry.After.Bytes.size();if(retained>MaxRetainedBytes-bytes)return Output::Failure("project.author_capacity","Author batch before/after values exceed capacity.");bytes+=retained;entries.push_back(std::move(entry));
    }
    std::map<std::string,const BatchEntry*> retiring;
    for(const auto& entry:entries)if(!entry.After.Exists){const auto extension=LowerExtension(entry.Input->Path);const auto meta=extension==".tyemeta"?entry.Input->Path:std::filesystem::path(entry.Input->Path.string()+".tyemeta");
        auto source=meta;source.replace_extension();
        const auto metadata=std::find_if(entries.begin(),entries.end(),[&](const auto& value){return value.Input->Path==meta && !value.After.Exists;});
        const auto content=std::find_if(entries.begin(),entries.end(),[&](const auto& value){return value.Input->Path==source && !value.After.Exists;});
        if(metadata==entries.end() || content==entries.end())return Output::Failure("project.author_batch_pair_required","Source and metadata must retire in the same author transaction.");
        auto id=DecodeProjectAssetMetadata(metadata->Input->Original.Bytes);if(!id)return Output::Failure(id.GetError());const auto text=AssetIdText(id.Value());removed.insert(text);retiring.emplace(text,&*content);
    }
    std::set<std::string> proposedIds,relocated;
    for(auto& entry:entries)if(entry.After.Exists && !entry.Input->Original.Exists && LowerExtension(entry.Input->Path)==".tyemeta"){
        auto source=entry.Input->Path;source.replace_extension();
        const auto content=std::find_if(entries.begin(),entries.end(),[&](const auto& value){return value.Input->Path==source && value.After.Exists;});
        if(content==entries.end())return Output::Failure("project.author_batch_pair_required","New metadata must publish with its complete content source.");
        auto catalog=ScanAssets(_root);if(!catalog)return Output::Failure(catalog.GetError());
        auto id=DecodeProjectAssetMetadata(entry.After.Bytes);if(!id)return Output::Failure(id.GetError());
        const auto text=AssetIdText(id.Value());
        if(!proposedIds.insert(text).second)return Output::Failure("project.asset_identity_duplicate","The same asset identity occurs twice in an author batch.");
        const auto existing=catalog.Value().find({id.Value().High,id.Value().Low});
        if(existing!=catalog.Value().end()){
            const auto original=retiring.find(text);
            if(original==retiring.end() || original->second->Input->Path!=existing->second)return Output::Failure("project.asset_identity_duplicate","The restored asset identity is already present at another path.");
            const auto oldMeta=std::find_if(entries.begin(),entries.end(),[&](const auto& value){return value.Input->Path==std::filesystem::path(original->second->Input->Path.string()+".tyemeta") && !value.After.Exists;});
            if(content->Input->Original.Exists || LowerExtension(content->Input->Path)!=LowerExtension(original->second->Input->Path) ||
                content->After.Bytes!=original->second->Input->Original.Bytes || oldMeta==entries.end() || entry.After.Bytes!=oldMeta->Input->Original.Bytes)
                return Output::Failure("project.asset_relocation_invalid","Relocation requires an unused destination with the same source type, exact original bytes and unchanged metadata.");
            content->After.Version.Mode=original->second->Input->Original.Version.Mode;entry.After.Version.Mode=oldMeta->Input->Original.Version.Mode;
            relocated.insert(text);
        }
    }
    for(const auto& [id,source]:retiring)if(!relocated.contains(id) && (LowerExtension(source->Input->Path)==".material" || LowerExtension(source->Input->Path)==".shader"))
        return Output::Failure("project.asset_relocation_required","Render source removal requires its unchanged identity-preserving destination pair in the same author transaction.");
    for(const auto& id:relocated)removed.erase(id);
    auto references=ValidateBatchReferences(entries,removed);if(!references)return Output::Failure(references.GetError());
    auto directory=BatchDirectory();if(!directory)return Output::Failure(directory.GetError());std::filesystem::create_directories(directory.Value());
    json::Json::Array files;
    for(std::size_t i=0;i<entries.size();++i){const auto& entry=entries[i];
        if(entry.Input->Original.Exists){auto written=WriteBatchBytes(directory.Value()/(std::to_string(i)+".before"),entry.Input->Original.Bytes,entry.Input->Original.Version.Mode);if(!written)return Output::Failure(written.GetError());}
        if(entry.After.Exists){auto written=WriteBatchBytes(directory.Value()/(std::to_string(i)+".after"),entry.After.Bytes,entry.After.Version.Mode);if(!written)return Output::Failure(written.GetError());}
        files.emplace_back(json::Json::Object{{"path",json::Json(entry.Input->Path.lexically_relative(_root).generic_string())},{"before",json::Json(entry.Input->Original.Exists)},{"after",json::Json(entry.After.Exists)}});
    }
    std::string text;json::AppendJson(text,json::Json(json::Json::Object{{"schemaVersion",json::Json(json::Json::Number{1,"1"})},{"files",json::Json(std::move(files))}}));
    auto written=WriteBatchBytes(directory.Value()/"journal.preparing",text);if(!written)return Output::Failure(written.GetError());
    if(::rename((directory.Value()/"journal.preparing").c_str(),(directory.Value()/"journal.json").c_str())!=0)return Output::Failure("project.author_batch_io","Could not publish the prepared author journal.");
    const auto rollback=[&](const Error& error)->Output{auto recovered=RecoverBatch();return Output::Failure(recovered?error:recovered.GetError());};
    try{
    std::uint32_t published=0;
    for(const auto& entry:entries){auto current=ReadDisk(entry.Input->Path);if(!current || current.Value()!=entry.Input->Original)return rollback({"project.author_input_changed","An author batch target changed before publication."});
        auto adopted=ReplaceBatchValue(entry.Input->Path,entry.After,!entry.Input->Original.Exists);if(!adopted)return rollback(adopted.GetError());
        ++published;if(AuthorBatchPublicationTestHook)AuthorBatchPublicationTestHook(published);
    }
    auto committed=WriteBatchBytes(directory.Value()/"commit.preparing","");if(!committed)return rollback(committed.GetError());
    if(::rename((directory.Value()/"commit.preparing").c_str(),(directory.Value()/"committed").c_str())!=0)return rollback({"project.author_batch_io","Could not publish the author batch commit marker."});
    }catch(const std::bad_alloc&){return rollback({"project.author_allocation_failed","Author batch publication could not retain its prepared operation."});}
    catch(const std::exception& failure){return rollback({"project.author_batch_io",failure.what()});}
    if(AuthorBatchPublicationTestHook)AuthorBatchPublicationTestHook(0);
    // The marker makes recovery roll forward. Backup archival can retry on
    // the next operation without changing this successful commit receipt.
    try{(void)FinishBatchDirectory(directory.Value());}catch(...){/* The committed journal retains original cleanup responsibility. */}
    return Output::Success({sizeof(abi::AuthorFileCommit),abi::AuthorFileWriteStatus::Committed,0,0});
}
private:

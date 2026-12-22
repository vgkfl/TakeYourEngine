#define main ProjectAuthorFixtureMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

namespace {
std::uint32_t CaptureAuthorBytes(void* p,const project_abi::AuthorFileInfo* info,const std::uint8_t* bytes,std::uint64_t size,tye::abi::ModuleError*) noexcept {
    try {auto& text=*static_cast<std::string*>(p);if(info->Bytes!=size)return 0;text.assign(reinterpret_cast<const char*>(bytes),size);return 1;}catch(...){return 0;}
}
}
int main(){
    IdentityFixture f;const auto session=f.Open();auto api=AuthorFileProvider;api.Context=&f.Owner;
    std::string bytes;project_abi::AuthorFileSink sink{sizeof(project_abi::AuthorFileSink),0,&bytes,&CaptureAuthorBytes};
    project_abi::AuthorFileObservation observation;
    RequireIdentity(api.Read(api.Context,session,View("Assets/new.scene"),&sink,&observation,&f.Error)==1 && bytes.empty(),"read non-existing creation snapshot");
    const std::string candidate="new content\n";
    project_abi::AuthorFileDraft draft;
    RequireIdentity(api.Prepare(api.Context,session,observation,reinterpret_cast<const std::uint8_t*>(candidate.data()),candidate.size(),&draft,&f.Error)==1,"prepare complete new source");
    RequireIdentity(!std::filesystem::exists(f.Root/"Assets/new.scene"),"preparation published source");
    RequireIdentity(api.Release(api.Context,session,observation,&f.Error)==0,"released observation with a live write");
    project_abi::AuthorFileCommit committed;
    RequireIdentity(api.Commit(api.Context,session,draft,&committed,&f.Error)==1 && committed.Status==project_abi::AuthorFileWriteStatus::Committed && !committed.DraftLive,"publish new source");
    RequireIdentity(api.Release(api.Context,session,observation,&f.Error)==1,"release first observation");
    RequireIdentity(api.Read(api.Context,session,View("Assets/new.scene"),&sink,&observation,&f.Error)==1 && bytes==candidate,"read saved source");
    const auto secondSession=f.Open();project_abi::AuthorFileObservation other;
    RequireIdentity(api.Read(api.Context,secondSession,View("Assets/new.scene"),&sink,&other,&f.Error)==1,"read second session snapshot");
    const std::string update="replacement\n";
    RequireIdentity(api.Prepare(api.Context,session,observation,reinterpret_cast<const std::uint8_t*>(update.data()),update.size(),&draft,&f.Error)==1,"prepare replacement");
    project_abi::AuthorFileDraft competing;
    RequireIdentity(api.Prepare(api.Context,secondSession,other,reinterpret_cast<const std::uint8_t*>(update.data()),update.size(),&competing,&f.Error)==0 && std::string_view(f.Error.Code)=="project.author_busy","other session bypassed the stable file lock");
    f.Write("Assets/new.scene","external\n");
    RequireIdentity(api.Commit(api.Context,session,draft,&committed,&f.Error)==1 && committed.Status==project_abi::AuthorFileWriteStatus::Conflict && !committed.DraftLive,"external modification was overwritten");
    RequireIdentity(api.Release(api.Context,session,observation,&f.Error)==1 && api.Release(api.Context,secondSession,other,&f.Error)==1,"release conflicting snapshots");
    RequireIdentity(api.Read(api.Context,session,View("Assets/new.scene"),&sink,&observation,&f.Error)==1 && bytes=="external\n","conflict lost external content");
    RequireIdentity(api.Prepare(api.Context,session,observation,reinterpret_cast<const std::uint8_t*>(update.data()),update.size(),&draft,&f.Error)==1 && api.Cancel(api.Context,session,draft,&f.Error)==1,"cancel prepared replacement");
    RequireIdentity(api.Release(api.Context,session,observation,&f.Error)==1,"release canceled snapshot");
    RequireIdentity(api.Read(api.Context,session,View("../escape.scene"),&sink,&observation,&f.Error)==0,"path escaped author root");
    RequireIdentity(api.Read(api.Context,session,View(".tye/project.json"),&sink,&observation,&f.Error)==0,"opaque author writer bypassed project settings owner");
    RequireIdentity(api.Read(api.Context,session,View("Assets/invalid.WORLD"),&sink,&observation,&f.Error)==1,"uppercase World creation observation");
    const std::string bad="{}";
    RequireIdentity(api.Prepare(api.Context,session,observation,reinterpret_cast<const std::uint8_t*>(bad.data()),bad.size(),&draft,&f.Error)==0,"uppercase World bypassed domain validation");
    RequireIdentity(api.Release(api.Context,session,observation,&f.Error)==1,"release invalid World snapshot");
    RequireIdentity(api.Read(api.Context,session,View("Assets/new.scene"),&sink,&observation,&f.Error)==1 &&
        api.Prepare(api.Context,session,observation,reinterpret_cast<const std::uint8_t*>(update.data()),update.size(),&draft,&f.Error)==1,"prepare close cleanup");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"close source owner");
    RequireIdentity(api.Commit(api.Context,session,draft,&committed,&f.Error)==0,"closed session committed source");
    RequireIdentity(CloseProject(&f.Owner,secondSession,&f.Error)==1,"close other session");
    for(const auto& entry:std::filesystem::directory_iterator(f.Root/"Assets"))
        RequireIdentity(entry.path().filename().string().find(".tye-author-")==std::string::npos,"owned temporary leaked on cancellation/close");
    return 0;
}

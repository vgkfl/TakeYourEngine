// Compile the actual provider in this test translation unit. Internal counters
// are seeded here without adding a production hook or exporting private state.
#include "../../modules/ordinary/ProjectManager/module.cpp"
using tye::package::detail::InstallLocalPlugin;
using tye::package::detail::PathWithin;
#include <iostream>
#include <stdexcept>

namespace {
void RequireIdentity(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}
template<class... Args>
std::uint32_t AcceptIdentityPlan(Args...) noexcept { return 1; }

struct IdentityFixture final {
    static constexpr const char* WorldText =
        R"({"schemaVersion":2,"name":"Main","validation":"debug","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
    std::filesystem::path Root;
    ProjectManagerState Owner;
    std::string RootText;
    std::string Profile = R"({"schemaVersion":3,"id":"default","resources":{"assetRoot":"Assets","updates":{"watch":false,"pollMilliseconds":1,"maxPendingMiB":8,"maxPendingMiBPerSource":4,"maxConcurrentPrepares":1,"dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},"modules":[],"staticInstall":[],"worlds":[{"key":"main","name":"Main","validation":"debug","install":[]}]})";
    project_abi::ProjectPlanSink Sink;
    project_abi::ProjectOpenRequest Request;
    tye::abi::ModuleError Error{};

    IdentityFixture() {
        auto pattern = (std::filesystem::temp_directory_path()/"tye-project-identity-XXXXXX").string();
        auto* created = ::mkdtemp(pattern.data());
        RequireIdentity(created != nullptr, "create isolated fixture");
        Root = std::filesystem::canonical(created);
        RootText = Root.string();
        std::filesystem::create_directories(Root/"Assets");
        Write(".tye/project.json", R"({"schemaVersion":1,"id":"identity.test","name":"Identity","defaultLaunchProfile":"launch_profiles/default.json"})");
        Write("launch_profiles/default.json", Profile);
        Sink.Context = this;
        Sink.SetIdentity = &AcceptIdentityPlan<void*,project_abi::StringView,project_abi::StringView,tye::abi::ModuleError*>;
        Sink.SetCacheRoot = &AcceptIdentityPlan<void*,project_abi::StringView,tye::abi::ModuleError*>;
        Sink.AddInputDependency = Sink.SetCacheRoot;
        Sink.SetResourceRoots = Sink.SetIdentity;
        Sink.SetResourceUpdatePolicy = &AcceptIdentityPlan<void*,const project_abi::ProjectResourceUpdateView*,tye::abi::ModuleError*>;
        Sink.AddDataCatalog = &AcceptIdentityPlan<void*,project_abi::StringView,project_abi::StringView,project_abi::StringView,tye::abi::ModuleError*>;
        Sink.AddImporter = &AcceptIdentityPlan<void*,project_abi::StringView,project_abi::StringView,project_abi::StringView,project_abi::StringView,const project_abi::StringView*,std::uint32_t,tye::abi::ModuleError*>;
        Sink.AddModule = &AcceptIdentityPlan<void*,project_abi::StringView,std::uint32_t,tye::abi::ModuleError*>;
        Sink.AddStaticInstall = Sink.SetCacheRoot;
        Sink.AddWorld = &AcceptIdentityPlan<void*,project_abi::StringView,project_abi::StringView,project_abi::ProjectValidationMode,tye::abi::ModuleError*>;
        Sink.AddWorldInstall = Sink.SetIdentity;
        Sink.AddResourceRepresentation = &AcceptIdentityPlan<void*,const project_abi::ProjectResourceRepresentationView*,tye::abi::ModuleError*>;
        Sink.AddWorldCommandPortDependency = &AcceptIdentityPlan<void*,project_abi::StringView,project_abi::StringView,project_abi::StringView,project_abi::StringView,project_abi::StringView,project_abi::StringView,tye::abi::ModuleError*>;
        Sink.SetWorldStartActive = &AcceptIdentityPlan<void*,project_abi::StringView,std::uint8_t,tye::abi::ModuleError*>;
        Sink.AddWorldOptionalCommand = Sink.SetIdentity;
        Request.ProjectRoot = View(RootText);
    }
    ~IdentityFixture() { std::error_code ignored; std::filesystem::remove_all(Root, ignored); }
    void Write(const std::filesystem::path& name, const std::string& value) {
        std::filesystem::create_directories((Root/name).parent_path());
        std::ofstream file(Root/name, std::ios::binary|std::ios::trunc);
        file << value;
        RequireIdentity(file.good(), "write isolated fixture");
    }
    project_abi::ProjectSessionHandle Open() {
        project_abi::ProjectSessionHandle handle;
        RequireIdentity(OpenProject(&Owner,&Request,&handle,&Sink,&Error) == 1 && handle.IsValid(), "open fixture session");
        return handle;
    }
    void Changed(unsigned sequence) {
        Write(".tye/project.json", "{\"schemaVersion\":1,\"id\":\"identity.test\",\"name\":\"Changed"+std::string(sequence,'x')+"\",\"defaultLaunchProfile\":\"launch_profiles/default.json\"}");
    }
};
constexpr auto LastIdentity = std::numeric_limits<std::uint64_t>::max();

void SessionExhaustion() {
    IdentityFixture f;
    f.Owner.NextSession = LastIdentity-1;
    const auto first=f.Open(), last=f.Open();
    RequireIdentity(first.Value==LastIdentity-1 && last.Value==LastIdentity, "last session identities exact");
    for (unsigned i=0;i<2;++i) {
        project_abi::ProjectSessionHandle denied{123};
        RequireIdentity(OpenProject(&f.Owner,&f.Request,&denied,&f.Sink,&f.Error)==0 && !denied.IsValid() && f.Owner.NextSession==0 && f.Owner.Sessions.size()==2 && std::string_view(f.Error.Code)=="project.session_identity_exhausted", "session exhaustion must stay rejected without a zero record or reused identity");
    }
    RequireIdentity(CloseProject(&f.Owner,first,&f.Error)==1 && CloseProject(&f.Owner,last,&f.Error)==1 && f.Owner.Sessions.empty(), "original sessions remain closeable after exhaustion");
}
void RefreshExhaustion(bool generation) {
    IdentityFixture f; const auto session=f.Open();
    f.Owner.NextCandidate=LastIdentity;
    auto& live=f.Owner.Sessions.at(session.Value);
    live.ObservedGeneration=generation ? LastIdentity-1 : 1;
    f.Changed(1);
    project_abi::ProjectRefreshResult ready;
    RequireIdentity(PrepareRefresh(&f.Owner,session,&ready,&f.Sink,&f.Error)==1 && ready.Candidate.Value==LastIdentity, "last candidate must be valid");
    if (generation) f.Owner.NextCandidate=42; // Isolate the independent generation boundary.
    const auto originalGeneration=live.ObservedGeneration;
    const auto originalObservations=live.LastObserved;
    f.Changed(2);
    for(unsigned i=0;i<2;++i) {
        project_abi::ProjectRefreshResult denied;
        RequireIdentity(PrepareRefresh(&f.Owner,session,&denied,&f.Sink,&f.Error)==0 && !denied.Candidate.IsValid() && live.ObservedGeneration==originalGeneration && live.LastObserved==originalObservations && live.Candidate && live.Candidate->Handle.Value==LastIdentity && std::string_view(f.Error.Code)=="project.refresh_identity_exhausted", "refresh exhaustion must preserve original candidate and observed identity");
    }
    CancelRefresh(&f.Owner,session,ready.Candidate);
    RequireIdentity(!live.Candidate && CloseProject(&f.Owner,session,&f.Error)==1, "exhausted refresh remains cancellable and closeable");
}
void EditExhaustion(bool prepare) {
    IdentityFixture f; f.Owner.NextProfileEdit=LastIdentity;
    project_abi::ProjectProfileEditHandle last;
    const auto opened=prepare ? PrepareProfileEdit(&f.Owner,&f.Request,View(f.Profile),&last,&f.Sink,&f.Error) : BeginProfileEdit(&f.Owner,&f.Request,&last,&f.Sink,&f.Error);
    RequireIdentity(opened==1 && last.Value==LastIdentity, "last edit identity must be exact");
    for(unsigned i=0;i<2;++i) {
        project_abi::ProjectProfileEditHandle denied{123};
        const auto accepted=i==0 ? PrepareProfileEdit(&f.Owner,&f.Request,View(f.Profile),&denied,&f.Sink,&f.Error) : BeginProfileEdit(&f.Owner,&f.Request,&denied,&f.Sink,&f.Error);
        RequireIdentity(accepted==0 && !denied.IsValid() && f.Owner.NextProfileEdit==0 && f.Owner.ProfileEdits.size()==1 && std::string_view(f.Error.Code)=="project.edit_identity_exhausted", "both edit entrances must preserve sticky exhaustion");
    }
    CancelProfileEdit(&f.Owner,last);
    RequireIdentity(f.Owner.ProfileEdits.empty(), "last edit remains cancellable");
}
void RevisionExhaustion() {
    IdentityFixture f; project_abi::ProjectProfileEditHandle edit;
    RequireIdentity(BeginProfileEdit(&f.Owner,&f.Request,&edit,&f.Sink,&f.Error)==1,"begin revision fixture");
    auto& live=f.Owner.ProfileEdits.at(edit.Value); live.Revision=LastIdentity;
    const auto original=live.Replacement; const auto originalInputs=live.Inputs;
    project_abi::ProjectProfileEditOperation op;
    op.Kind=project_abi::ProjectProfileEditOperationKind::WorldStartActive; op.WorldKey=View("main"); op.Enabled=1;
    for(unsigned i=0;i<2;++i)
        RequireIdentity(ApplyProfileEdit(&f.Owner,edit,&op,&f.Sink,&f.Error)==0 && live.Revision==LastIdentity && live.Replacement==original && live.Inputs==originalInputs && std::string_view(f.Error.Code)=="project.edit_revision_exhausted", "exhausted revision must reject before committing replacement");
    CancelProfileEdit(&f.Owner,edit);
    RequireIdentity(f.Owner.ProfileEdits.empty(),"exhausted revision remains cancellable");
}
void ArtifactExhaustion() {
    IdentityFixture f; const auto session=f.Open(); auto& live=f.Owner.Sessions.at(session.Value);
    live.ActiveArtifactGeneration=LastIdentity; live.ActiveArtifact="original"; live.ActiveBuild=1;
    const auto directory = live.CacheRoot / "build-candidates" /
        (std::to_string(session.Value) + "-1-exhaustion");
    f.Write(directory / "output.bin", "artifact");
    ProjectBuild build; build.Session=session.Value; build.Phase=project_abi::ProjectBuildPhase::Running;
    build.CandidateDirectory=directory; build.OutputArtifact=directory/"output.bin";
    f.Owner.Builds.emplace(1,std::move(build));
    project_abi::ProjectBuildCompletionReport report;
    report.Completion=project_abi::ProjectBuildCompletion::Succeeded; report.HasExitCode=1; report.ExitCode=0;
    for(unsigned i=0;i<2;++i)
        RequireIdentity(ReportBuildResult(&f.Owner,{1},&report,&f.Error)==0 && live.ActiveArtifactGeneration==LastIdentity && live.ActiveArtifact=="original" && f.Owner.Builds.at(1).Phase==project_abi::ProjectBuildPhase::Running && std::string_view(f.Error.Code)=="project.build_generation_exhausted", "artifact exhaustion must reject before publication");
    RequireIdentity(CancelBuild(&f.Owner,{1},&f.Error)==1,"exhausted build remains cancellable");
    report.Completion=project_abi::ProjectBuildCompletion::Cancelled;
    RequireIdentity(ReportBuildResult(&f.Owner,{1},&report,&f.Error)==1, "report cancelled exhausted build");
    RequireIdentity(ReleaseBuild(&f.Owner,{1},&f.Error)==1 && !std::filesystem::exists(directory),
        "releasing the cancelled build must remove its owned candidate");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"cancelled exhausted build must close");
}
}
int main(int argc,char** argv) {
    try {
        const std::string_view selected=argc==2 ? argv[1] : "all";
        if(selected=="all" || selected=="session") SessionExhaustion();
        if(selected=="all" || selected=="candidate") RefreshExhaustion(false);
        if(selected=="all" || selected=="generation") RefreshExhaustion(true);
        if(selected=="all" || selected=="edit_begin") EditExhaustion(false);
        if(selected=="all" || selected=="edit_prepare") EditExhaustion(true);
        if(selected=="all" || selected=="revision") RevisionExhaustion();
        if(selected=="all" || selected=="artifact") ArtifactExhaustion();
        std::cout << "ProjectManager identity boundary passed: " << selected << '\n';
        return 0;
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

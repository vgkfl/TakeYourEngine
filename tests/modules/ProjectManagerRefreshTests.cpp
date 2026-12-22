// Use the actual provider and the existing isolated fixture, without a new
// production hook. Sink callbacks make a file change at a deterministic point.
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

namespace {
struct RefreshProbe final {
    IdentityFixture Fixture;
    std::string Mutation;
    std::string SeenName;
    bool Changed = false;

    static std::uint32_t Identity(void* context, project_abi::StringView,
        project_abi::StringView name, tye::abi::ModuleError*) noexcept {
        auto& probe = *static_cast<RefreshProbe*>(context);
        try {
            probe.SeenName.assign(name.Data, name.Size);
            if (!probe.Changed && probe.Mutation != "world") {
                probe.Changed = true;
                if (probe.Mutation == "manifest") probe.Fixture.Changed(9);
                else probe.Fixture.Write("launch_profiles/default.json", probe.Fixture.Profile+"\n\n\n");
            }
            return 1;
        } catch (...) { return 0; }
    }
    static std::uint32_t World(void* context, project_abi::StringView,
        project_abi::StringView, project_abi::ProjectValidationMode,
        tye::abi::ModuleError*) noexcept {
        auto& probe = *static_cast<RefreshProbe*>(context);
        try {
            if (!probe.Changed && probe.Mutation == "world") {
                probe.Changed = true;
                probe.Fixture.Write("scenes/new.world", "{\"schemaVersion\":1,\"controls\":[{}]}");
            }
            return 1;
        } catch (...) { return 0; }
    }
};

void DuringPreparation(const std::string& input) {
    RefreshProbe probe;
    auto& f = probe.Fixture;
    const auto session = f.Open();
    f.Changed(1);
    if (input == "world") {
        auto profile=f.Profile;
        const auto position=profile.find("\"install\":[]");
        RequireIdentity(position!=std::string::npos,"world fixture marker");
        profile.insert(position,"\"content\":\"scenes/new.world\",");
        f.Write("scenes/new.world", IdentityFixture::WorldText);
        f.Write("launch_profiles/default.json",profile);
    }
    probe.Mutation=input;
    f.Sink.Context=&probe;
    f.Sink.SetIdentity=&RefreshProbe::Identity;
    f.Sink.AddWorld=&RefreshProbe::World;
    project_abi::ProjectRefreshResult result;
    const auto success=PrepareRefresh(&f.Owner,session,&result,&f.Sink,&f.Error);
    RequireIdentity(probe.Changed,"deterministic file mutation was reached");
    RequireIdentity(success==0 && !result.Candidate.IsValid() &&
        std::string_view(f.Error.Code)=="project.refresh_inputs_changed" &&
        !f.Owner.Sessions.at(session.Value).Candidate,
        "preparation must reject an input version changed after its validation");
    project_abi::ProjectRefreshResult retry;
    const auto retried=PrepareRefresh(&f.Owner,session,&retry,&f.Sink,&f.Error);
    if (input=="world") {
        RequireIdentity(retried==0 && std::string_view(f.Error.Code)=="project.world_content_invalid",
            "the newer invalid World generation must be validated on retry");
        f.Write("scenes/new.world", std::string(IdentityFixture::WorldText) + "\n\n");
        RequireIdentity(PrepareRefresh(&f.Owner,session,&retry,&f.Sink,&f.Error)==1,
            "a corrected World input must recover");
    } else {
        RequireIdentity(retried==1,"a changed valid input must be retried");
    }
    RequireIdentity(retry.Kind==project_abi::ProjectRefreshKind::CandidateReady &&
        retry.Candidate.IsValid(),"newer generation must not be swallowed as unchanged");
    project_abi::ProjectCommitResult committed;
    RequireIdentity(CommitRefresh(&f.Owner,session,retry.Candidate,&committed,&f.Error)==1 &&
        committed.Status==project_abi::ProjectCommitStatus::Committed &&
        committed.Candidate.Value==retry.Candidate.Value &&
        committed.CandidateFingerprint==retry.CandidateFingerprint,
        "retry must commit its exact validated identity");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"original session remains closeable");
}

void MissingProfile() {
    IdentityFixture f;
    const auto session=f.Open();
    f.Write(".tye/project.json", R"({"schemaVersion":1,"id":"identity.test","name":"Missing profile","defaultLaunchProfile":"launch_profiles/new.json"})");
    project_abi::ProjectRefreshResult failed;
    RequireIdentity(PrepareRefresh(&f.Owner,session,&failed,&f.Sink,&f.Error)==0,
        "the new missing profile must first be rejected");
    f.Write("launch_profiles/new.json",f.Profile);
    project_abi::ProjectRefreshResult restored;
    RequireIdentity(PrepareRefresh(&f.Owner,session,&restored,&f.Sink,&f.Error)==1 &&
        restored.Kind==project_abi::ProjectRefreshKind::CandidateReady && restored.Candidate.IsValid(),
        "creating only the newly selected missing profile must recover refresh");
    CancelRefresh(&f.Owner,session,restored.Candidate);
    RequireIdentity(!f.Owner.Sessions.at(session.Value).Candidate && CloseProject(&f.Owner,session,&f.Error)==1,
        "recovered candidate and original session must be releasable");
}

void DuringOpen(const std::string& input) {
    RefreshProbe probe;
    auto& f=probe.Fixture;
    if (input=="world") {
        auto profile=f.Profile;
        const auto position=profile.find("\"install\":[]");
        RequireIdentity(position!=std::string::npos,"open World fixture marker");
        profile.insert(position,"\"content\":\"scenes/new.world\",");
        f.Write("scenes/new.world", IdentityFixture::WorldText);
        f.Write("launch_profiles/default.json",profile);
    }
    probe.Mutation=input;
    f.Sink.Context=&probe; f.Sink.SetIdentity=&RefreshProbe::Identity;
    f.Sink.AddWorld=&RefreshProbe::World;
    project_abi::ProjectSessionHandle opened;
    RequireIdentity(OpenProject(&f.Owner,&f.Request,&opened,&f.Sink,&f.Error)==0 &&
        probe.Changed && !opened.IsValid() && f.Owner.Sessions.empty() &&
        std::string_view(f.Error.Code)=="project.open_inputs_changed",
        "Open must reject an input version changed after its validation");
    if (input=="world") f.Write("scenes/new.world", std::string(IdentityFixture::WorldText) + "\n");
    RequireIdentity(OpenProject(&f.Owner,&f.Request,&opened,&f.Sink,&f.Error)==1 && opened.IsValid() &&
        CloseProject(&f.Owner,opened,&f.Error)==1,"Open retry must adopt and return its original owner");
}

void PreservedTimestamp() {
    IdentityFixture f;
    const auto session=f.Open();
    const auto path=f.Root/"launch_profiles/default.json";
    const auto stamp=std::filesystem::last_write_time(path);
    auto profile=f.Profile;
    const auto at=profile.find("\"name\":\"Main\"");
    RequireIdentity(at!=std::string::npos,"find equal-length profile name");
    profile.replace(at,13,"\"name\":\"Next\"");
    RequireIdentity(profile.size()==f.Profile.size(),"profile mutation must preserve byte count");
    f.Write("launch_profiles/default.json",profile);
    std::filesystem::last_write_time(path,stamp);
    project_abi::ProjectRefreshResult ready;
    RequireIdentity(PrepareRefresh(&f.Owner,session,&ready,&f.Sink,&f.Error)==1 &&
        ready.Kind==project_abi::ProjectRefreshKind::CandidateReady && ready.Candidate.IsValid(),
        "equal-length profile rewrite with restored mtime was swallowed");
    // A second write between Prepare and Commit must invalidate this candidate,
    // even when all old stat-only observation fields remain identical.
    auto newer=profile;newer.replace(at,13,"\"name\":\"Last\"");
    f.Write("launch_profiles/replacement.json",newer);
    std::filesystem::last_write_time(f.Root/"launch_profiles/replacement.json",stamp);
    std::filesystem::rename(f.Root/"launch_profiles/replacement.json",path);
    project_abi::ProjectCommitResult committed;
    RequireIdentity(CommitRefresh(&f.Owner,session,ready.Candidate,&committed,&f.Error)==1 &&
        committed.Status==project_abi::ProjectCommitStatus::Stale && !f.Owner.Sessions.at(session.Value).Candidate,
        "atomic profile replacement with preserved mtime committed an old candidate");
    project_abi::ProjectRefreshResult retry;
    RequireIdentity(PrepareRefresh(&f.Owner,session,&retry,&f.Sink,&f.Error)==1 &&
        retry.Kind==project_abi::ProjectRefreshKind::CandidateReady &&
        CommitRefresh(&f.Owner,session,retry.Candidate,&committed,&f.Error)==1 &&
        committed.Status==project_abi::ProjectCommitStatus::Committed &&
        f.Owner.Sessions.at(session.Value).ProfileContent==newer,
        "new content could not recover after a stale profile candidate");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"close preserved timestamp fixture");
}

void OverlappingPluginSource() {
    IdentityFixture f;
    const auto manifest=R"({"schemaVersion":1,"id":"overlap.plugin","version":"1.0.0","requiredModules":[]})";
    f.Write("plugin.json",manifest);
    RequireIdentity(InstallLocalPlugin(&f.Owner,View(f.RootText),View(f.RootText),&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.plugin_install_invalid" &&
        !std::filesystem::exists(f.Root/"Source/Assets/Packages"),
        "ancestor source must be rejected before creating or copying destination directories");
    f.Write("Source/Assets/Packages/source/plugin.json",manifest);
    const auto source=(f.Root/"Source/Assets/Packages/source").string();
    RequireIdentity(InstallLocalPlugin(&f.Owner,View(f.RootText),View(source),&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.plugin_install_invalid" &&
        !std::filesystem::exists(f.Root/".tye/Packages/installed.json"),
        "descendant source was copied into its own installation tree");
    f.Write("independent-source/plugin.json",manifest);
    const auto independent=(f.Root/"independent-source").string();
    RequireIdentity(InstallLocalPlugin(&f.Owner,View(f.RootText),View(independent),&f.Error)==1 &&
        std::filesystem::is_regular_file(f.Root/"independent-source/plugin.json"),
        "disjoint plugin source within the project must remain installable");
    f.Write("Plugins/installed.json",R"({"schemaVersion":1,"plugins":[]})");
    RequireIdentity(InstallLocalPlugin(&f.Owner,View(f.RootText),View(independent),&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.package_layout_conflict",
        "two active package catalogs must not be selected implicitly");
    std::filesystem::remove(f.Root/".tye/Packages/installed.json");
    RequireIdentity(InstallLocalPlugin(&f.Owner,View(f.RootText),View(independent),&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.package_layout_migration_required",
        "a legacy catalog must require explicit migration");
}

void PackageProviderOrder() {
    IdentityFixture f;
    f.Write("Modules/domain.json",R"({"id":"order.domain","version":"1.0.0","dependencies":[]})");
    f.Write("Modules/adapter.json",R"({"id":"order.adapter","version":"1.0.0","dependencies":[{"id":"order.domain"}]})");
    f.Write("Modules/consumer.json",R"({"id":"order.consumer","version":"1.0.0","dependencies":[{"id":"order.domain"}]})");
    f.Write(".tye/Packages/installed.json",R"({"schemaVersion":2,"plugins":[{"manifest":"order/plugin.json"}]})");
    f.Write("Source/Assets/Packages/order/plugin.json",R"({"schemaVersion":1,"id":"order.package","version":"1.0.0","requiredModules":[{"id":"order.adapter","version":"1.0.0","scope":"world"},{"id":"order.domain","version":"1.0.0","scope":"world"}]})");
    auto profile=f.Profile;
    profile.replace(profile.find("\"schemaVersion\":3"),17,"\"schemaVersion\":4");
    profile.replace(profile.find("\"modules\":[]"),12,R"("modules":[{"manifest":"Modules/domain.json"},{"manifest":"Modules/adapter.json"},{"manifest":"Modules/consumer.json"}])");
    profile.replace(profile.find("\"install\":[]"),12,R"("install":["order.consumer"],"commandPortDependencies":[{"firstModule":"order.adapter","firstPort":"adapter.ready","secondModule":"order.consumer","secondPort":"consumer.run","activationModule":"order.consumer"}])");
    profile.insert(profile.size()-1,R"(,"enabledPlugins":[{"id":"order.package","worlds":["main"]}])");
    f.Write("launch_profiles/default.json",profile);
    std::vector<std::string> installed;f.Sink.Context=&installed;
    f.Sink.AddWorldInstall=[](void* context,project_abi::StringView,project_abi::StringView id,tye::abi::ModuleError*)noexcept->std::uint32_t{
        try{static_cast<std::vector<std::string>*>(context)->emplace_back(id.Data,id.Size);return 1;}catch(...){return 0;}};
    const auto session=f.Open();
    RequireIdentity(installed==std::vector<std::string>{"order.domain","order.adapter","order.consumer"},
        "implicit package providers must precede their command activation consumer");
    f.Write("Modules/adapter.json",R"({"id":"order.adapter","version":"1.0.0","dependencies":[{"id":"order.consumer"}]})");
    project_abi::ProjectSessionHandle rejected;
    RequireIdentity(OpenProject(&f.Owner,&f.Request,&rejected,&f.Sink,&f.Error)==0 &&
        std::string_view(f.Error.Code)=="project.world_install_dependency_cycle" && !rejected.IsValid() &&
        CloseProject(&f.Owner,session,&f.Error)==1,"installation cycles must reject without consuming the original Session");
}

void TemporarySinkFailure() {
    IdentityFixture f;
    const auto session = f.Open();
    f.Changed(1);
    const auto accept = f.Sink.AddWorld;
    f.Sink.AddWorld = [](void*, project_abi::StringView, project_abi::StringView,
        project_abi::ProjectValidationMode, tye::abi::ModuleError* error) noexcept -> std::uint32_t {
        tye::abi::SetModuleError(error, "test.sink_unavailable", "Temporary sink refusal.");
        return 0;
    };
    const auto original = f.Owner.Sessions.at(session.Value).ProfileContent;
    std::uint64_t generation = 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        project_abi::ProjectRefreshResult failed;
        RequireIdentity(PrepareRefresh(&f.Owner, session, &failed, &f.Sink, &f.Error) == 0 &&
            std::string_view(f.Error.Code) == "test.sink_unavailable" && !failed.Candidate.IsValid() &&
            f.Owner.Sessions.at(session.Value).ProfileContent == original,
            "temporary sink failure was swallowed as unchanged or changed the active plan");
        const auto current = f.Owner.Sessions.at(session.Value).ObservedGeneration;
        RequireIdentity(!attempt || current == generation,
            "retrying unchanged inputs consumed another observation generation");
        generation = current;
    }
    f.Sink.AddWorld = accept;
    project_abi::ProjectRefreshResult retry;
    RequireIdentity(PrepareRefresh(&f.Owner, session, &retry, &f.Sink, &f.Error) == 1 &&
        retry.Kind == project_abi::ProjectRefreshKind::CandidateReady && retry.Candidate.IsValid() &&
        retry.ObservedGeneration == generation, "unchanged input could not recover after sink failure");
    project_abi::ProjectCommitResult committed;
    RequireIdentity(CommitRefresh(&f.Owner, session, retry.Candidate, &committed, &f.Error) == 1 &&
        committed.Status == project_abi::ProjectCommitStatus::Committed, "recovered candidate did not commit");
    project_abi::ProjectRefreshResult unchanged;
    RequireIdentity(PrepareRefresh(&f.Owner, session, &unchanged, &f.Sink, &f.Error) == 1 &&
        unchanged.Kind == project_abi::ProjectRefreshKind::Unchanged &&
        CloseProject(&f.Owner, session, &f.Error) == 1, "successful recovery did not restore normal polling");
}
}

int main(int argc,char** argv) {
    try {
        RequireIdentity(argc==2,"one refresh selector required");
        const std::string selector=argv[1];
        if (selector=="missing_profile") MissingProfile();
        else if(selector=="temporary_sink") TemporarySinkFailure();
        else if(selector=="preserved_timestamp") PreservedTimestamp();
        else if(selector=="plugin_overlap") {OverlappingPluginSource();PackageProviderOrder();}
        else if(selector=="manifest" || selector=="profile" || selector=="world") DuringPreparation(selector);
        else if(selector=="open_manifest" || selector=="open_profile" || selector=="open_world") DuringOpen(selector.substr(5));
        else throw std::runtime_error("unknown refresh selector");
        std::cout<<"ProjectManager refresh passed: "<<selector<<'\n'; return 0;
    } catch(const std::exception& error) {
        std::cerr<<error.what()<<'\n'; return 1;
    }
}

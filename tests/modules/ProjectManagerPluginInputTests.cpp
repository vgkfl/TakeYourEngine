// Exercise the real provider with deterministic changes after plugin parsing.
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

namespace {
std::string ReadPluginInput(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    RequireIdentity(stream.good(), "read actual module manifest fixture");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

struct PluginInputFixture final {
    IdentityFixture F;
    std::string Source;
    std::filesystem::path Input;
    std::string Relative;
    std::string Original;
    std::string Profile;
    std::vector<std::string> Dependencies;
    bool Armed = false;
    bool Mutated = false;

    explicit PluginInputFixture(std::string source) : Source(std::move(source)) {
        const auto module = ReadPluginInput(std::filesystem::path(__FILE__)
            .parent_path().parent_path().parent_path() / "modules/ordinary/ProjectManager/module.json");
        F.Write("modules/probe.module.json", module);
        F.Write(".tye/Packages/installed.json", Source == "unselected"
            ? R"({"schemaVersion":2,"plugins":[{"manifest":"probe/plugin.json"},{"manifest":"unused/plugin.json"}]})"
            : R"({"schemaVersion":2,"plugins":[{"manifest":"probe/plugin.json"}]})");
        F.Write("Source/Assets/Packages/probe/plugin.json", R"({"schemaVersion":1,"id":"probe.plugin","version":"1.0.0","requiredModules":[{"id":"tye.project.default","version":"2.0.0","scope":"world"}]})");
        if (Source == "unselected")
            F.Write("Source/Assets/Packages/unused/plugin.json", R"({"schemaVersion":1,"id":"unused.plugin","version":"1.0.0","requiredModules":[]})");
        Profile = F.Profile;
        const auto schema = Profile.find("\"schemaVersion\":3");
        const auto modules = Profile.find("\"modules\":[]");
        RequireIdentity(schema != std::string::npos && modules != std::string::npos,
            "original profile fixture markers");
        Profile.replace(schema, std::string("\"schemaVersion\":3").size(), "\"schemaVersion\":4");
        Profile.replace(modules, std::string("\"modules\":[]").size(),
            "\"modules\":[{\"manifest\":\"modules/probe.module.json\"}]");
        Profile.insert(Profile.size()-1,
            ",\"enabledPlugins\":[{\"id\":\"probe.plugin\",\"worlds\":[\"main\"]}]");
        if (Source == "catalog") Relative = ".tye/Packages/installed.json";
        else if (Source == "plugin") Relative = "Source/Assets/Packages/probe/plugin.json";
        else if (Source == "module") Relative = "modules/probe.module.json";
        else if (Source == "unselected") Relative = "Source/Assets/Packages/unused/plugin.json";
        else throw std::runtime_error("unknown plugin input source");
        Input = F.Root / Relative;
        Original = ReadPluginInput(Input);
        F.Sink.Context = this;
        F.Sink.AddWorld = &World;
        F.Sink.AddInputDependency = &Dependency;
    }

    void Enable() { F.Write("launch_profiles/default.json", Profile); }
    void Change() {
        if (Source == "catalog")
            F.Write(Relative, R"({"schemaVersion":2,"plugins":[]})");
        else if (Source == "unselected")
            F.Write(Relative, R"({"schemaVersion":999})");
        else {
            auto changed = Original;
            const auto version = changed.find("2.0.0");
            RequireIdentity(version != std::string::npos, "exact module version fixture");
            changed.replace(version, 5, "2.0.0-incompatible");
            F.Write(Relative, changed);
        }
        Mutated = true;
    }
    static std::uint32_t World(void* context, project_abi::StringView,
        project_abi::StringView, project_abi::ProjectValidationMode,
        tye::abi::ModuleError*) noexcept {
        try {
            auto& f = *static_cast<PluginInputFixture*>(context);
            if (f.Armed && !f.Mutated) f.Change();
            return 1;
        } catch (...) { return 0; }
    }
    static std::uint32_t Dependency(void* context, project_abi::StringView path,
        tye::abi::ModuleError*) noexcept {
        try {
            static_cast<PluginInputFixture*>(context)->Dependencies.emplace_back(path.Data, path.Size);
            return 1;
        } catch (...) { return 0; }
    }
    void Close(project_abi::ProjectSessionHandle session) {
        if (session.IsValid()) RequireIdentity(CloseProject(&F.Owner, session, &F.Error) == 1,
            "original session must remain closeable");
        RequireIdentity(F.Owner.Sessions.empty(), "all session owners returned");
    }
    bool Tracked() const {
        return std::count(Dependencies.begin(), Dependencies.end(), Input.string()) == 1;
    }
};

void CheckPluginMutation(const std::string& mode, const std::string& source) {
    PluginInputFixture p(source);
    auto& f = p.F;
    p.Enable();
    project_abi::ProjectSessionHandle session;
    project_abi::ProjectRefreshResult prepared;
    const auto before = Observe({p.Input});
    std::uint32_t accepted;
    if (mode == "open") {
        p.Armed = true;
        accepted = OpenProject(&f.Owner, &f.Request, &session, &f.Sink, &f.Error);
    } else {
        session = f.Open();
        p.Dependencies.clear();
        f.Changed(1);
        p.Armed = mode == "refresh";
        accepted = PrepareRefresh(&f.Owner, session, &prepared, &f.Sink, &f.Error);
    }
    const auto failure = std::string(f.Error.Code);
    const bool tracked = p.Tracked();
    if (mode == "commit") {
        RequireIdentity(accepted == 1 && prepared.Candidate.IsValid(), "prepare valid plugin candidate");
        p.Change();
        project_abi::ProjectCommitResult committed;
        RequireIdentity(CommitRefresh(&f.Owner, session, prepared.Candidate, &committed, &f.Error) == 1,
            "inspect structured commit result");
        const bool stale = committed.Status == project_abi::ProjectCommitStatus::Stale &&
            !f.Owner.Sessions.at(session.Value).Candidate;
        p.Close(session);
        RequireIdentity(stale && tracked, "changed plugin input must make Commit stale");
        return;
    }
    const bool rejected = accepted == 0 && !prepared.Candidate.IsValid() &&
        failure == (mode == "open" ? "project.open_inputs_changed" : "project.refresh_inputs_changed");
    RequireIdentity(p.Mutated && Observe({p.Input}) != before, "sink mutation must change observed stat");
    p.Armed = false;
    project_abi::ProjectSessionHandle fresh;
    RequireIdentity(OpenProject(&f.Owner, &f.Request, &fresh, &f.Sink, &f.Error) == 0 && !fresh.IsValid(),
        "fresh parsing must reject the changed plugin environment");
    if (rejected) {
        // A failed attempt must observe the changed content again, not swallow it.
        if (mode == "refresh") {
            project_abi::ProjectRefreshResult invalid;
            RequireIdentity(PrepareRefresh(&f.Owner, session, &invalid, &f.Sink, &f.Error) == 0 &&
                !invalid.Candidate.IsValid(), "retry must validate incompatible plugin input");
        }
        f.Write(p.Relative, p.Original);
        if (mode == "open") session = f.Open();
        else {
            project_abi::ProjectRefreshResult retry;
            project_abi::ProjectCommitResult committed;
            RequireIdentity(PrepareRefresh(&f.Owner, session, &retry, &f.Sink, &f.Error) == 1 &&
                retry.Candidate.IsValid() && CommitRefresh(&f.Owner, session, retry.Candidate, &committed, &f.Error) == 1 &&
                committed.Status == project_abi::ProjectCommitStatus::Committed &&
                committed.Candidate.Value == retry.Candidate.Value &&
                committed.CandidateFingerprint == retry.CandidateFingerprint,
                "restored plugin input must commit its exact candidate identity");
        }
    }
    p.Close(session);
    RequireIdentity(rejected && tracked, "Open/Refresh must reject changed plugin validation inputs");
}

void CheckMissingPluginInput(const std::string& source) {
    PluginInputFixture p(source);
    auto& f = p.F;
    const auto session = f.Open(); // Original schema 3 has no plugin dependencies.
    RequireIdentity(std::filesystem::remove(p.Input), "remove only this isolated fixture input");
    p.Enable();
    project_abi::ProjectRefreshResult failed;
    RequireIdentity(PrepareRefresh(&f.Owner, session, &failed, &f.Sink, &f.Error) == 0 &&
        !failed.Candidate.IsValid(), "newly selected missing input must first be rejected");
    f.Write(p.Relative, p.Original);
    project_abi::ProjectRefreshResult retry;
    const auto accepted = PrepareRefresh(&f.Owner, session, &retry, &f.Sink, &f.Error);
    const bool recovered = accepted == 1 && retry.Kind == project_abi::ProjectRefreshKind::CandidateReady &&
        retry.Candidate.IsValid();
    CancelRefresh(&f.Owner, session, retry.Candidate);
    p.Close(session);
    RequireIdentity(recovered, "creating only the newly selected missing plugin input must recover");
}
}

int main(int argc, char** argv) {
    try {
        RequireIdentity(argc == 2, "one plugin input selector required");
        const std::string selector = argv[1];
        const auto split = selector.find('_');
        RequireIdentity(split != std::string::npos, "mode/source selector required");
        const auto mode = selector.substr(0, split), source = selector.substr(split+1);
        if (mode == "missing") CheckMissingPluginInput(source);
        else if (mode == "open" || mode == "refresh" || mode == "commit") CheckPluginMutation(mode, source);
        else throw std::runtime_error("unknown plugin input mode");
        std::cout << "ProjectManager plugin input passed: " << selector << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

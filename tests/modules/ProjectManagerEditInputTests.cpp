// Run the actual provider and mutate inputs from its existing plan sink.
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

namespace {
std::string ReadEditInput(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    RequireIdentity(file.good(), "read isolated edit input");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct EditInputFixture final {
    IdentityFixture F;
    std::string Source;
    std::filesystem::path Input;
    std::string Original;
    bool Armed = false;
    bool Changed = false;

    explicit EditInputFixture(std::string source) : Source(std::move(source)) {
        if (Source == "world") {
            F.Write("worlds/main.world", IdentityFixture::WorldText);
            const auto at = F.Profile.find("\"validation\":\"debug\"");
            F.Profile.insert(at, "\"content\":\"worlds/main.world\",");
            Input = F.Root / "worlds/main.world";
        } else if (Source == "project") {
            Input = F.Root / ".tye/project.json";
        } else {
            const auto module = ReadEditInput(std::filesystem::path(__FILE__)
                .parent_path().parent_path().parent_path() / "modules/ordinary/ProjectManager/module.json");
            F.Write("modules/probe.module.json", module);
            F.Write(".tye/Packages/installed.json", R"({"schemaVersion":2,"plugins":[{"manifest":"probe/plugin.json"}]})");
            F.Write("Source/Assets/Packages/probe/plugin.json", R"({"schemaVersion":1,"id":"probe.plugin","version":"1.0.0","requiredModules":[{"id":"tye.project.default","version":"2.0.0","scope":"world"}]})");
            F.Profile.replace(F.Profile.find("\"schemaVersion\":3"), 17, "\"schemaVersion\":4");
            F.Profile.replace(F.Profile.find("\"modules\":[]"), 12,
                "\"modules\":[{\"manifest\":\"modules/probe.module.json\"}]");
            F.Profile.insert(F.Profile.size() - 1,
                ",\"enabledPlugins\":[{\"id\":\"probe.plugin\",\"worlds\":[\"main\"]}]");
            if (Source == "catalog") Input = F.Root / ".tye/Packages/installed.json";
            else if (Source == "plugin") Input = F.Root / "Source/Assets/Packages/probe/plugin.json";
            else if (Source == "module") Input = F.Root / "modules/probe.module.json";
            else throw std::runtime_error("unknown edit input source");
        }
        F.Write("launch_profiles/default.json", F.Profile);
        Original = ReadEditInput(Input);
        F.Sink.Context = this;
        F.Sink.AddWorld = &World;
    }
    static std::uint32_t World(void* context, project_abi::StringView,
        project_abi::StringView, project_abi::ProjectValidationMode,
        tye::abi::ModuleError*) noexcept {
        try {
            auto& fixture = *static_cast<EditInputFixture*>(context);
            if (fixture.Armed && !fixture.Changed) {
                fixture.F.Write(fixture.Input.lexically_relative(fixture.F.Root),
                    R"({"schemaVersion":999})");
                fixture.Changed = true;
            }
            return 1;
        } catch (...) { return 0; }
    }
};

void CheckEditReadWindow(const std::string& mode, const std::string& source) {
    EditInputFixture fixture(source);
    auto& f = fixture.F;
    fixture.Armed = true;
    project_abi::ProjectProfileEditHandle edit;
    const auto accepted = mode == "begin"
        ? BeginProfileEdit(&f.Owner, &f.Request, &edit, &f.Sink, &f.Error)
        : PrepareProfileEdit(&f.Owner, &f.Request, View(f.Profile), &edit, &f.Sink, &f.Error);
    const bool rejected = accepted == 0 && !edit.IsValid() &&
        f.Owner.ProfileEdits.empty() && std::string_view(f.Error.Code) == "project.edit_input_changed";
    RequireIdentity(fixture.Changed, "existing sink must mutate the parsed input");
    if (accepted) {
        project_abi::ProjectProfileEditStatus status{};
        RequireIdentity(CommitProfileEdit(&f.Owner, edit, &status, &f.Error) == 1,
            "inspect the accepted edit commit");
        std::cout << "accepted=1 committed=" << (status == project_abi::ProjectProfileEditStatus::Committed) << '\n';
    }
    CancelProfileEdit(&f.Owner, edit);
    project_abi::ProjectSessionHandle invalid;
    fixture.Armed = false;
    RequireIdentity(OpenProject(&f.Owner, &f.Request, &invalid, &f.Sink, &f.Error) == 0 && !invalid.IsValid(),
        "fresh parsing must reject the changed input");
    f.Write(fixture.Input.lexically_relative(f.Root), fixture.Original);
    project_abi::ProjectProfileEditHandle retry;
    RequireIdentity(BeginProfileEdit(&f.Owner, &f.Request, &retry, &f.Sink, &f.Error) == 1 && retry.IsValid(),
        "restoring the input must permit another edit");
    CancelProfileEdit(&f.Owner, retry);
    RequireIdentity(f.Owner.ProfileEdits.empty(), "all edit owners must return");
    RequireIdentity(rejected, "Begin/Prepare must reject an input changed after validation");
}

void CheckWorldApply(bool mutate, bool withModule = false) {
    EditInputFixture fixture("world");
    auto& f = fixture.F;
    if (withModule) {
        f.Write("modules/probe.module.json", ReadEditInput(std::filesystem::path(__FILE__)
            .parent_path().parent_path().parent_path() / "modules/ordinary/ProjectManager/module.json"));
        f.Profile.replace(f.Profile.find("\"modules\":[]"), 12,
            "\"modules\":[{\"manifest\":\"modules/probe.module.json\"}]");
        f.Write("launch_profiles/default.json", f.Profile);
    }
    project_abi::ProjectProfileEditHandle edit;
    RequireIdentity(BeginProfileEdit(&f.Owner, &f.Request, &edit, &f.Sink, &f.Error) == 1,
        "begin an edit with World content");
    const auto original = f.Owner.ProfileEdits.at(edit.Value);
    project_abi::ProjectProfileEditOperation operation;
    operation.Kind = project_abi::ProjectProfileEditOperationKind::WorldStartActive;
    operation.WorldKey = View("main");
    operation.Enabled = 1;
    fixture.Armed = mutate;
    const auto applied = ApplyProfileEdit(&f.Owner, edit, &operation, &f.Sink, &f.Error);
    const auto& live = f.Owner.ProfileEdits.at(edit.Value);
    if (mutate) {
        RequireIdentity(fixture.Changed && applied == 0 && live.Revision == original.Revision &&
            live.Replacement == original.Replacement && live.Inputs == original.Inputs,
            "failed World validation must preserve the original edit");
        f.Write("worlds/main.world", fixture.Original);
        const auto observed = std::find_if(original.Inputs.begin(), original.Inputs.end(),
            [&](const auto& input) { return input.Path == fixture.Input; });
        RequireIdentity(observed != original.Inputs.end(), "World content must have an original observation");
        std::filesystem::last_write_time(fixture.Input, observed->Modified);
        fixture.Armed = false;
        RequireIdentity(ApplyProfileEdit(&f.Owner, edit, &operation, &f.Sink, &f.Error) == 1,
            "restored World input must permit the same edit retry");
    } else {
        RequireIdentity(applied == 1 && live.Revision == original.Revision + 1,
            "unchanged World content must permit a profile operation");
    }
    project_abi::ProjectProfileEditStatus status{};
    RequireIdentity(CommitProfileEdit(&f.Owner, edit, &status, &f.Error) == 1 &&
        status == project_abi::ProjectProfileEditStatus::Committed && f.Owner.ProfileEdits.empty(),
        "validated World edit must commit and release its owner");
}
}

int main(int argc, char** argv) {
    try {
        RequireIdentity(argc == 2, "one edit input selector required");
        const std::string selector = argv[1];
        if (selector == "apply_world" || selector == "apply_world_changed")
            CheckWorldApply(selector == "apply_world_changed");
        else if (selector == "apply_world_module" || selector == "apply_world_module_changed")
            CheckWorldApply(selector == "apply_world_module_changed", true);
        else {
            const auto split = selector.find('_');
            RequireIdentity(split != std::string::npos, "mode/source selector required");
            const auto mode = selector.substr(0, split);
            RequireIdentity(mode == "begin" || mode == "prepare", "unknown edit mode");
            CheckEditReadWindow(mode, selector.substr(split + 1));
        }
        std::cout << "ProjectManager edit input passed: " << selector << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

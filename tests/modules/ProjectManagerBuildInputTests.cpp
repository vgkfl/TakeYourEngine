// Exercise the actual provider with its existing isolated project fixture.
#define main ProjectBuildInputIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main

namespace {
std::uint32_t CountBuildInput(void* context, project_abi::StringView,
                             tye::abi::ModuleError*) noexcept {
    ++*static_cast<unsigned*>(context);
    return 1;
}
}

int main() {
    try {
        IdentityFixture fixture;
        fixture.Write("source.cpp", "int value;\n");
        fixture.Write("build.json", R"({"schemaVersion":1,"target":"shared_library",
            "sources":["source.cpp"],"includeRoots":[],"output":"test.dylib"})");
        const auto session = fixture.Open();
        unsigned callbacks = 0;
        project_abi::ProjectBuildPlanSink sink;
        sink.Context = &callbacks;
        sink.SetCandidateDirectory = sink.SetOutputArtifact =
            sink.AddSource = sink.AddIncludeRoot = &CountBuildInput;
        project_abi::ProjectBuildRequest request;
        request.Description = {nullptr, 1};
        project_abi::ProjectBuildHandle handle;
        const auto nextBuild = fixture.Owner.NextBuild;
        const auto result = PrepareBuild(&fixture.Owner, session, &request,
            &handle, &sink, &fixture.Error);
        const bool rejectedWithoutEffects = result == 0 && !handle.IsValid() &&
            callbacks == 0 && fixture.Owner.NextBuild == nextBuild &&
            fixture.Owner.Builds.empty() &&
            fixture.Owner.Sessions.at(session.Value).ActiveBuild == 0 &&
            std::string_view(fixture.Error.Code) == "project.build_request_invalid";
        std::cout << "null_description_result=" << result
                  << " callbacks=" << callbacks
                  << " records=" << fixture.Owner.Builds.size()
                  << " handle=" << handle.Value << '\n';
        if (handle.IsValid()) {
            RequireIdentity(CancelBuild(&fixture.Owner, handle, &fixture.Error) == 1 &&
                ReleaseBuild(&fixture.Owner, handle, &fixture.Error) == 1,
                "release any incorrectly admitted request before reporting the failure");
        }
        RequireIdentity(rejectedWithoutEffects,
            "a nonempty null description must not start the default build");

        // An actually empty view still selects the default, and the same
        // session remains usable after the malformed request was rejected.
        request.Description = {};
        handle = {};
        RequireIdentity(PrepareBuild(&fixture.Owner, session, &request, &handle,
            &sink, &fixture.Error) == 1 && handle.IsValid() && callbacks == 3 &&
            CancelBuild(&fixture.Owner, handle, &fixture.Error) == 1 &&
            ReleaseBuild(&fixture.Owner, handle, &fixture.Error) == 1 &&
            CloseProject(&fixture.Owner, session, &fixture.Error) == 1,
            "a valid default request must prepare, cancel, release and close");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

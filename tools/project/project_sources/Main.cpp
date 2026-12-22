// This offline owner tool uses the same provider implementation as the DSO.
// It creates no runtime, worker or second project registry.
#include TYE_PROJECT_MANAGER_MODULE_SOURCE
#include "../../../engine/source/Bootstrapper/default/service/SharedEngineRelease.hpp"
#include <iostream>

int main(int argc, char** argv) {
    try {
        std::string root, profile, output;
        for (int i = 1; i < argc; i += 2) {
            if (i + 1 == argc) throw std::runtime_error("Missing source planner option value.");
            const std::string_view name(argv[i]);
            if (name == "--project-root" && root.empty()) root = argv[i + 1];
            else if (name == "--profile" && profile.empty()) profile = argv[i + 1];
            else if (name == "--output" && output.empty()) output = argv[i + 1];
            else throw std::runtime_error("Unknown or repeated source planner option.");
        }
        if (root.empty() || output.empty()) throw std::runtime_error("--project-root and --output are required.");
        auto release = tye::service::SharedEngineRelease::OpenForAuthoring(root);
        if (!release) throw std::runtime_error(std::string(release.GetError().Message()));
        const auto sharedRoot = release.Value() ? release.Value()->Modules().string() : std::string{};
        project_abi::ProjectOpenRequest request{sizeof(request), View(root), View(profile), View(sharedRoot)};
        std::string text;
        project_abi::ProjectSourcePlanSink sink{sizeof(sink), 0, &text,
            [](void* context, project_abi::StringView value, tye::abi::ModuleError*) noexcept {
                try { static_cast<std::string*>(context)->assign(value.Data, value.Size); return 1u; }
                catch (...) { return 0u; }
            }};
        tye::abi::ModuleError error{};
        if (!CollectProjectSources(&Manager, &request, &sink, &error))
            throw std::runtime_error(std::string(error.Code) + ": " + error.Message);
        const std::filesystem::path destination(output);
        std::filesystem::create_directories(destination.parent_path());
        auto pattern = destination.string() + ".tmp-XXXXXX";
        const int fd = ::mkstemp(pattern.data());
        if (fd < 0) throw std::runtime_error("Could not prepare source plan output.");
        TemporaryJsonFile temporary{fd, pattern};
        for (std::size_t offset = 0; offset < text.size();) {
            const auto written = ::write(fd, text.data() + offset, text.size() - offset);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) throw std::runtime_error("Could not write source plan output.");
            offset += static_cast<std::size_t>(written);
        }
        if (::close(fd) != 0) { temporary.Descriptor = -1; throw std::runtime_error("Could not close source plan output."); }
        temporary.Descriptor = -1;
        std::filesystem::rename(pattern, destination);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

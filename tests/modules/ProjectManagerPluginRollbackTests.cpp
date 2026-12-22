#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <sys/wait.h>
#include <unistd.h>

namespace {
enum class PluginFailure { Created, Renamed, Catalog, CatalogRead, Committed, Cleanup };
PluginFailure PluginFailurePoint;
bool PluginFailureArmed = false;
bool FailNextPluginAllocation = false;
bool PluginAllocationFailed = false;
bool PluginCleanupFailed = false;
char PluginTemporaryDirectory[PATH_MAX]{};
char PluginTemporaryCatalog[PATH_MAX]{};
int PluginCatalogDescriptor = -1;

char* PluginTestMkdtemp(char* pattern) {
    auto* result = ::mkdtemp(pattern);
    if (result && PluginFailureArmed && std::strstr(pattern, "/Source/Assets/Packages/")) {
        std::strncpy(PluginTemporaryDirectory, pattern, PATH_MAX - 1);
        if (PluginFailurePoint == PluginFailure::Created) FailNextPluginAllocation = true;
    }
    return result;
}
int PluginTestMkstemp(char* pattern) {
    const int result = ::mkstemp(pattern);
    if (result >= 0 && PluginFailureArmed && std::strstr(pattern, "installed.json.tye-install-")) {
        PluginCatalogDescriptor = result;
        std::strncpy(PluginTemporaryCatalog, pattern, PATH_MAX - 1);
    }
    return result;
}
int PluginTestFsync(int fd) {
    const int result = ::fsync(fd);
    if (result == 0 && PluginFailureArmed && fd == PluginCatalogDescriptor &&
        (PluginFailurePoint == PluginFailure::Catalog ||
         PluginFailurePoint == PluginFailure::CatalogRead)) FailNextPluginAllocation = true;
    return result;
}
int PluginTestRmdir(const char* path) {
    if (PluginFailureArmed && PluginFailurePoint == PluginFailure::Cleanup &&
        std::strstr(path, "/Source/Assets/Packages/plugin.candidate-") != nullptr) {
        PluginCleanupFailed = true;
        PluginFailureArmed = false;
        errno = EIO;
        return -1;
    }
    return ::rmdir(path);
}
bool FailPluginAllocation() noexcept {
    if (!PluginFailureArmed) return false;
    const char* removed = PluginFailurePoint == PluginFailure::Renamed
        ? PluginTemporaryDirectory : PluginFailurePoint == PluginFailure::Committed
        ? PluginTemporaryCatalog : "";
    if (!FailNextPluginAllocation && (*removed == '\0' || ::access(removed, F_OK) == 0 || errno != ENOENT))
        return false;
    PluginFailureArmed = false;
    FailNextPluginAllocation = false;
    PluginAllocationFailed = true;
    return true;
}
}

void* operator new(std::size_t size) {
    if (FailPluginAllocation()) throw std::bad_alloc();
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }

// Allocation probes execute the real syscall before one real new failure.
// The cleanup probe separately simulates one failed rmdir. These wrappers stay
// in this include-provider test TU, without a production fault hook.
#define mkdtemp PluginTestMkdtemp
#define mkstemp PluginTestMkstemp
#define fsync PluginTestFsync
#define rmdir PluginTestRmdir
#define main ProjectIdentityOriginalMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#undef rmdir
#undef fsync
#undef mkstemp
#undef mkdtemp

int main(int argc, char** argv) {
    try {
        RequireIdentity(argc == 2, "select plugin allocation window");
        const std::string mode = argv[1];
        if (mode == "retire") {
            IdentityFixture fixture;
            const auto source = fixture.Root / "local-source";
            const auto publish = [&](const char* version) {
                fixture.Write(source / "plugin.json",
                    std::string(R"({"schemaVersion":1,"id":"plugin.retirement","version":")") +
                    version + R"(","requiredModules":[]})");
                fixture.Write(source / "Assets/payload", version);
            };
            const auto installedDirectory = [&] {
                Json::Object catalog;
                std::unordered_map<std::string, PluginPackage> packages;
                RequireIdentity(ReadCatalog(fixture.Root, false, catalog, packages, &fixture.Error),
                    "read the installed package catalog");
                return (fixture.Root / tye::project::layout::Packages /
                    packages.at("plugin.retirement").Manifest).parent_path();
            };
            publish("1.0.0");
            const auto sourceText = source.string();
            RequireIdentity(InstallLocalPlugin(&fixture.Owner, View(fixture.RootText),
                View(sourceText), &fixture.Error) == 1, "install original package");
            const auto previous = installedDirectory();
            publish("2.0.0");
            {
                tye::package::detail::PackageUse runtime;
                RequireIdentity(runtime.Acquire(fixture.Root, "plugin.retirement", false, &fixture.Error),
                    "acquire an original package-use lease");
                RequireIdentity(tye::package::detail::UpdateLocalPackage(&fixture.Owner, View(fixture.RootText),
                    View(sourceText), View("1.0.0"), &fixture.Error) == 0 && installedDirectory() == previous,
                    "a live package lease allowed the version to change");
            }
            RequireIdentity(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "plugin_catalog_replace", 1) == 0,
                "inject catalog publication failure");
            RequireIdentity(tye::package::detail::UpdateLocalPackage(&fixture.Owner, View(fixture.RootText),
                View(sourceText), View("1.0.0"), &fixture.Error) == 0 && std::filesystem::exists(previous),
                "rollback deleted the still referenced package");
            RequireIdentity(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0, "clear catalog fault");
            RequireIdentity(tye::package::detail::UpdateLocalPackage(&fixture.Owner, View(fixture.RootText),
                View(sourceText), View("1.0.0"), &fixture.Error) == 1 && !std::filesystem::exists(previous),
                "committed update did not reclaim its unreferenced predecessor");
            const auto current = installedDirectory();
            fixture.Write(".tye/project.json",
                R"({"schemaVersion":1,"id":"test.retirement","name":"Package retirement","defaultLaunchProfile":"launch_profiles/default.json","retainHistory":true})");
            RequireIdentity(tye::package::detail::UninstallPackage(&fixture.Owner, View(fixture.RootText),
                View("plugin.retirement"), View("2.0.0"), &fixture.Error) == 1 &&
                std::filesystem::is_regular_file(fixture.Root / tye::project::layout::PackageRecovery /
                    current.filename() / "plugin.json"), "explicit history did not retain the retired package");
            return 0;
        }
        if (mode == "provider_path" || mode == "shared_path") {
            const auto root = std::filesystem::path("/") / std::string(96, 'p');
            const auto candidate = root / "package";
            const auto child = ::fork();
            RequireIdentity(child >= 0, "fork the isolated path allocation probe");
            if (child == 0) {
                bool caught = false, within = false;
                PluginFailureArmed = true;
                FailNextPluginAllocation = true;
                try {
                    within = mode == "provider_path" ? PathWithin(root, candidate)
                        : tye::project::path_contract_detail::IsWithin(root, candidate);
                } catch (const std::bad_alloc&) { caught = true; }
                PluginFailureArmed = false;
                const bool safe = (PluginAllocationFailed && caught) ||
                    (!PluginAllocationFailed && within);
                ::_exit(safe ? 0 : 1);
            }
            int status = 0;
            RequireIdentity(::waitpid(child, &status, 0) == child, "wait for path allocation probe");
            std::cout << "mode=" << mode << " path_probe_status=" << status << '\n';
            RequireIdentity(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                "path containment must propagate allocation failure without terminating");
            return 0;
        }
        if (mode == "created") PluginFailurePoint = PluginFailure::Created;
        else if (mode == "renamed") PluginFailurePoint = PluginFailure::Renamed;
        else if (mode == "catalog") PluginFailurePoint = PluginFailure::Catalog;
        else if (mode == "catalog_read") PluginFailurePoint = PluginFailure::CatalogRead;
        else if (mode == "committed") PluginFailurePoint = PluginFailure::Committed;
        else if (mode == "cleanup") PluginFailurePoint = PluginFailure::Cleanup;
        else throw std::runtime_error("unknown plugin allocation window");

        IdentityFixture fixture;
        const auto source = fixture.Root / "local-source";
        const auto sourceText = source.string();
        const auto manifest = [](const char* id) {
            return std::string("{\"schemaVersion\":1,\"id\":\"") + id +
                "\",\"version\":\"1.0.0\",\"requiredModules\":[]}";
        };
        fixture.Write(source / "plugin.json", manifest("plugin.baseline"));
        fixture.Write(source / "Assets/payload", "original-payload");
        const auto install = [&] {
            fixture.Error = {};
            return InstallLocalPlugin(&fixture.Owner, View(fixture.RootText),
                View(sourceText), &fixture.Error);
        };
        const bool baseline = PluginFailurePoint != PluginFailure::Catalog;
        if (baseline) RequireIdentity(install() == 1, "install the original package");
        const auto catalogPath = fixture.Root / ".tye/Packages/installed.json";
        const auto original = baseline ? tye::ReadJsonInput(catalogPath).Value() : std::string{};
        fixture.Write(source / "plugin.json", manifest("plugin.candidate"));
        if (PluginFailurePoint == PluginFailure::Cleanup)
            RequireIdentity(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "plugin_catalog_replace", 1) == 0,
                "arm catalog publication failure");
        PluginFailureArmed = true;
        const auto result = install();
        PluginFailureArmed = false;
        if (PluginFailurePoint == PluginFailure::Cleanup)
            RequireIdentity(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
                "clear catalog publication failure");

        std::size_t packages = 0, temporaryCatalogs = 0;
        for (const auto& entry : std::filesystem::directory_iterator(fixture.Root / "Source/Assets/Packages"))
            if (entry.is_directory()) ++packages;
        for (const auto& entry : std::filesystem::directory_iterator(fixture.Root / ".tye/Packages"))
            if (entry.path().filename().string().starts_with("installed.json.tye-install-")) ++temporaryCatalogs;
        const auto current = std::filesystem::exists(catalogPath)
            ? tye::ReadJsonInput(catalogPath).Value() : std::string{};
        std::cout << "mode=" << mode << " result=" << result << " injected=" << PluginAllocationFailed
            << " packages=" << packages << " catalog_temporaries=" << temporaryCatalogs
            << " catalog_unchanged=" << (current == original) << '\n';
        if (PluginFailurePoint == PluginFailure::Cleanup) {
            RequireIdentity(result == 0 && PluginCleanupFailed && !PluginAllocationFailed &&
                packages == 2 && temporaryCatalogs == 0 && current == original,
                "failed rollback must preserve the original catalog and pending directory");
            for (const auto& entry : std::filesystem::directory_iterator(fixture.Root / "Source/Assets/Packages"))
                if (entry.path().filename().string().starts_with("plugin.candidate-"))
                    RequireIdentity(std::filesystem::is_regular_file(entry.path() / ".tye-install-pending"),
                        "failed directory removal must remain identifiable for recovery");
            RequireIdentity(install() == 1 && std::filesystem::is_directory(fixture.Root / ".tye/Backups/Packages") &&
                std::distance(std::filesystem::directory_iterator(fixture.Root / ".tye/Backups/Packages"),
                    std::filesystem::directory_iterator{}) == 1,
                "retry must recover the pending directory before installing the same package");
        } else if (PluginFailurePoint == PluginFailure::Committed) {
            RequireIdentity(result == 1 && !PluginAllocationFailed && packages == 2 &&
                temporaryCatalogs == 0 && current != original,
                "catalog commit must have no later allocation that can report failure");
        } else {
            const std::string_view expectedCode = PluginFailurePoint == PluginFailure::CatalogRead
                ? "project.plugin_catalog_changed" : "project.plugin_install_failed";
            RequireIdentity(PluginAllocationFailed && result == 0 && packages == (baseline ? 1 : 0) &&
                temporaryCatalogs == 0 && current == original &&
                std::string_view(fixture.Error.Code) == expectedCode,
                "allocation failure must roll back both owned paths and preserve the catalog");
            RequireIdentity(install() == 1,
                "the same package must remain installable after an allocation failure");
        }
        RequireIdentity(tye::ReadJsonInput(source / "plugin.json").Value() == manifest("plugin.candidate") &&
            tye::ReadJsonInput(source / "Assets/payload").Value() == "original-payload",
            "installation must preserve the source package");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

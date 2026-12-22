#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include "../fixtures/ExplicitResourceTestBudget.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <iterator>
#include <array>
#include <cstring>
#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <limits>

int main(int argc, char** argv) {
    if (argc != 6) return 2;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("tye_importer_c_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    struct Cleanup {
        fs::path Root;
        ~Cleanup() { std::error_code error; fs::remove_all(Root, error); }
    } cleanup{root};
    int failures = 0;
    const auto check = [&](bool value, const char* message) {
        if (!value) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
    };
    const auto configure = [&](const char* importer, int run) {
        tye::ResourceManagerConfig config;
        config.AssetRoot = root / "Assets";
        config.CacheRoot = root / ("Cache" + std::to_string(run));
        config.Updates.Watch = false;
        config.DataCatalogs.push_back({"tye.real.scene.catalog", "real-scene-catalog-1", argv[1]});
        config.Importers.push_back({"tye.pure.scene", "pure-scene-1", "1.0.0", importer, {".scene"}});
        return config;
    };
    tye::EventLog events;
    {
        std::ofstream(root / "Assets/main.scene") << "5:2";
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        check(resources.Configure(configure(argv[2], 0)).IsSuccess(), "pure C importer configuration");
        auto handle = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
        check(handle.IsSuccess(), "real Host must import pure C encoded output and decode through the configured catalog");
        if (handle) {
            const auto package = tye::service::ReadResourcePackage(root / "Cache0/Imported/main.scene.tyeasset");
            const std::array<std::uint32_t, 2> expected{5, 2};
            check(package && package.Value().Entries.size() == 1 &&
                  package.Value().Entries.front().Payload.size() == sizeof(expected) &&
                  std::memcmp(package.Value().Entries.front().Payload.data(), expected.data(), sizeof(expected)) == 0,
                  "the actual published package must contain the exact bytes emitted by the C author");
            const auto revision = resources.GetRevision(handle.Value()).Value();
            for (const auto* source : {"!bad-layout", "!bad-size", "!bad-range", "!partial-ignore", "!name-max", "!name-null", "!name-overflow", "!partial-name", "!error-full"}) {
                std::ofstream(root / "Assets/main.scene") << source;
                const auto prepared = resources.PrepareResourceUpdates();
                check(prepared && prepared.Value().Failed == 1 &&
                      resources.PendingResourceUpdateCount() == 0 &&
                      resources.GetRevision(handle.Value()).Value() == revision,
                      "invalid or partially failed C output must retain the old revision and no candidate");
            }
        }
    }
    for (int kind = 1; kind <= 3; ++kind) {
        std::ofstream(root / "Assets/main.scene") << "5:2";
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        check(resources.Configure(configure(argv[kind + 2], kind)).IsSuccess(), "rejection fixture configuration");
        const auto handle = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
        check(!handle && handle.GetError().Code() ==
                  (kind == 2 ? "resource.importer_entry_missing" : "resource.importer_contract_invalid"),
              "wrong C contract and old C++ importer entry must be rejected without a compatibility path");
    }
    const auto environment = [](const char* key, const char* value) {
#if defined(_WIN32)
        _putenv_s(key, value == nullptr ? "" : value);
#else
        if (value == nullptr) unsetenv(key); else setenv(key, value, 1);
#endif
    };
    const auto ownerLog = root / "owner.log";
    environment("TYE_TEST_IMPORTER_OWNER_LOG", ownerLog.string().c_str());
    for (int failure = 0; failure != 3; ++failure) {
        std::ofstream(ownerLog, std::ios::trunc);
        std::ofstream(root / "Assets/main.scene") << "5:2";
        {
            tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
            auto config = configure(argv[2], 10 + failure);
            if (failure == 1) config.Importers.front().BuildId = "wrong-build";
            check(resources.Configure(config).IsSuccess(), "stateful owner configuration");
            if (failure == 2) environment("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", "importer_metadata");
            auto loaded = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
            environment("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", nullptr);
            check(failure == 0 ? bool(loaded) :
                  (!loaded && loaded.GetError().Code() ==
                    (failure == 1 ? "resource.importer_manifest_mismatch" : "resource.importer_metadata_allocation_failed")),
                  "stateful owner success/metadata rejection/allocation exception must follow their exact paths");
        }
        std::ifstream stream(ownerLog);
        const std::string eventsSeen{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        check(eventsSeen == "AR", "a validated C owner must be acquired and released exactly once");
    }
    int textCase = 0;
    for (const auto* bad : {"entry-error", "module-max", "build-null", "version-overflow",
                            "extensions-null", "extensions-overflow", "extension-max", "extension-null"}) {
        std::ofstream(ownerLog, std::ios::trunc);
        std::ofstream(root / "Assets/main.scene") << "5:2";
        environment("TYE_TEST_IMPORTER_BAD_TEXT", bad);
        {
            tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
            check(resources.Configure(configure(argv[2], 30 + textCase++)).IsSuccess(), "bad text fixture configuration");
            const auto loaded = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
            const bool entryError = std::string_view(bad) == "entry-error";
            check(!loaded && loaded.GetError().Code() == (entryError ? std::string(64, 'C') : "resource.importer_metadata_invalid"),
                  "malformed metadata is rejected and fixed Code is read only within its own array");
            if (entryError) check(!loaded && loaded.GetError().Message() == std::string(384, 'M'),
                                 "nonterminated entry Message stays within its own array");
        }
        std::ifstream stream(ownerLog);
        const std::string eventsSeen{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        check(eventsSeen == (std::string_view(bad) == "entry-error" ? "" : "AR"),
              "failed entry retains no owner; malformed metadata releases the validated owner exactly once");
    }
    environment("TYE_TEST_IMPORTER_BAD_TEXT", nullptr);
    std::ofstream(root / "Assets/main.scene") << "!error-full";
    {
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        check(resources.Configure(configure(argv[2], 50)).IsSuccess(), "Import diagnostic fixture configuration");
        const auto loaded = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
        check(!loaded && loaded.GetError().Code() == std::string(64, 'C') &&
              loaded.GetError().Message() == std::string(384, 'M'),
              "nonterminated Import diagnostics are independently bounded");
        check(resources.PendingResourceUpdateCount() == 0 &&
              !fs::exists(root / "Cache50/Imported/main.scene.tyeasset"),
              "Import diagnostic failure publishes neither candidate nor cache package");
    }
    const TyeResourceString element{"", 0};
    check(!tye::resource_boundary::Array(&element, UINT64_MAX), "array multiplication overflow is rejected before traversal");
    check(tye::resource_boundary::Array<TyeResourceString>(nullptr, 0), "empty null array is valid");
    environment("TYE_TEST_IMPORTER_OWNER_LOG", nullptr);
    return failures == 0 ? 0 : 1;
}

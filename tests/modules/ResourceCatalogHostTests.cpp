#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <iterator>

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("tye_catalog_c_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    struct Cleanup { fs::path Root; ~Cleanup() { std::error_code error; fs::remove_all(Root, error); } } cleanup{root};
    const auto env = [](const char* key, const char* value) {
#if defined(_WIN32)
        _putenv_s(key, value ? value : "");
#else
        if (value) setenv(key, value, 1); else unsetenv(key);
#endif
    };
    int failures = 0;
    const auto check = [&](bool condition, const char* message) {
        if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
    };
    const auto log = root / "owner.log";
    env("TYE_TEST_CATALOG_LOG", log.string().c_str());
    const auto readLog = [&] {
        std::ifstream stream(log);
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    };
    int run = 0;
    for (const auto* mode : {"normal", "entry-error", "hash", "manifest", "text", "entries",
                            "codec-text", "codec-callback", "field", "allocation", "old"}) {
        std::ofstream(log, std::ios::trunc);
        std::ofstream(root / "Assets/main.scene") << "5:2";
        env("TYE_TEST_CATALOG_MODE", mode);
        const std::string_view current(mode);
        {
            tye::EventLog events;
            tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
            tye::ResourceManagerConfig config;
            config.AssetRoot = root / "Assets";
            config.CacheRoot = root / ("Cache" + std::to_string(run++));
            config.Updates.Watch = false;
            config.DataCatalogs.push_back({"tye.c.catalog", "c-catalog-1", current == "old" ? argv[2] : argv[1]});
            config.Importers.push_back({"tye.pure.scene", "pure-scene-1", "1.0.0", argv[3], {".scene"}});
            if (current == "allocation") env("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", "catalog_metadata");
            const auto configured = resources.Configure(config);
            env("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", nullptr);
            if (current == "normal") {
                check(bool(configured), "pure C catalog configuration");
                const auto loaded = resources.LoadManaged<tye::real::SceneResource>("main.scene#Main");
                check(bool(loaded), "Host constructs opaque object through pure C owner");
                check(readLog() == "AO", "one owner and one native allocation before retirement");
                if (loaded) {
                    check(resources.GetRevision(loaded.Value()).Value() == 1, "opaque object has normal Host identity");
                    check(!resources.Read(loaded.Value()), "matching size and stable type do not authorize Host native read of a C owner object");
                    check(!resources.Write(loaded.Value()), "matching size and stable type do not authorize Host native write of a C owner object");
                    const auto copied = resources.Copy(loaded.Value());
                    check(!copied && copied.GetError().Code() == "resource.native_owner_mismatch" &&
                          !resources.Read(loaded.Value()),
                          "native value return cannot clone an object across its C owner boundary");
                    check(readLog() == "AO", "rejected native value return must not call remote construction");
                    const auto independent = resources.Load<tye::real::SceneResource>("main.scene#Main");
                    check(independent && independent.Value() != loaded.Value(),
                          "Load returns an independent identity without granting native pointer access");
                    if (independent) {
                        check(!resources.Read(independent.Value()), "independent identity does not authorize a foreign native read");
                        check(bool(resources.Release(independent.Value())), "independent opaque instance releases through its owner");
                    }
                    check(resources.GetRevision(loaded.Value()).Value() == 1,
                          "rejected native write must not publish a revision");
                }
            } else {
                const auto expected = current == "entry-error" ? std::string(64, 'C') :
                    current == "hash" ? "resource.catalog_contract_invalid" :
                    current == "manifest" ? "resource.catalog_manifest_mismatch" :
                    current == "text" || current == "entries" ? "resource.catalog_metadata_invalid" :
                    current == "allocation" ? "resource.catalog_allocation_failed" :
                    current == "old" ? "resource.catalog_entry_missing" : "resource.catalog_entry_invalid";
                check(!configured && configured.GetError().Code() == expected, "catalog failure follows exact admission path");
                check(resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                      "failed catalog admission leaves no active resource or candidate");
            }
        }
        const auto expectedLog = current == "normal" ? "AOODDR" :
            current == "entry-error" || current == "hash" || current == "old" ? "" : "AR";
        check(readLog() == expectedLog, "native destruction precedes owner release; metadata failure releases once");
    }
    env("TYE_TEST_CATALOG_MODE", nullptr);
    env("TYE_TEST_CATALOG_LOG", nullptr);
    return failures == 0 ? 0 : 1;
}

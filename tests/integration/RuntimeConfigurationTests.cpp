#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/ProjectManagerApiV4.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"

namespace {
using namespace tye;

using LegacyProjectManagerApiV4 = tye::project::abi_v4::ProjectManagerApi;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, const std::string& value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write test configuration.");
    output << value;
}

void CheckRuntimeNumbers(const std::filesystem::path& root) {
    const auto path = root / "number-input.json";
    const auto document = [](std::string_view schema, std::string_view tail = {}) {
        return std::string("{\"schemaVersion\":") + std::string(schema) +
            R"(,"projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"})" +
            std::string(tail) + "}";
    };
    unsigned failures = 0;
    const auto check = [&](bool passed, std::string_view input) {
        if (!passed) {
            ++failures;
            std::cerr << "runtime number boundary mismatch: " << input << '\n';
        }
    };
    for (const auto* number : {"04", "4.", "4e", "4e+", "4e-", "4.e0",
                               "00", "-04", "-.0", "+4", ".4", "4e0x"}) {
        Write(path, document(number));
        auto result = service::LoadRuntimeConfiguration(path);
        check(!result && result.GetError().Code() == "runtime_config.json_parse_failed", number);
    }
    for (const auto* number : {"4.0000000000000001", "3.9999999999999999",
                               "40000000000000001e-16", "1e-999", "18446744073709551616",
                               "4e999999999999999999999999", "4e-999999999999999999999999"}) {
        Write(path, document(number));
        auto result = service::LoadRuntimeConfiguration(path);
        check(!result && result.GetError().Code() == "runtime_config.schema_invalid", number);
    }
    for (const auto* number : {"4", "4.0", "4e0", "4E+0", "40e-1", "0.004e3",
                               "4.0000000000000000", "4000.000e-3"}) {
        Write(path, document(number));
        check(static_cast<bool>(service::LoadRuntimeConfiguration(path)), number);
    }
    for (const auto whitespace : {'\v', '\f'}) {
        Write(path, std::string(1, whitespace) + document("4"));
        auto result = service::LoadRuntimeConfiguration(path);
        check(!result && result.GetError().Code() == "runtime_config.json_parse_failed",
              whitespace == '\v' ? "vertical-tab whitespace" : "form-feed whitespace");
    }
    if constexpr (std::numeric_limits<std::size_t>::digits == 64) {
        for (const auto* number : {"9007199254740993", "9007199254740993.0",
                                   "90071992547409930e-1"}) {
            Write(path, document("4", std::string(",\"budget\":{\"reservationSlots\":") + number + "}"));
            auto result = service::LoadRuntimeConfiguration(path);
            check(result && result.Value().Budget.ReservationSlots == 9007199254740993ull, number);
        }
        Write(path, document("4", R"(,"budget":{"reservationSlots":18446744073709551615})"));
        auto largest = service::LoadRuntimeConfiguration(path);
        check(largest && largest.Value().Budget.ReservationSlots == std::numeric_limits<std::size_t>::max(),
              "largest uint64 count");
    }
    Write(path, document("4", R"(,"budget":{"reservationSlots":18446744073709551616})"));
    check(!service::LoadRuntimeConfiguration(path), "uint64 count overflow");
    Write(path, document("4", R"(,"scheduler":{"ambiguousAccessPolicy":"reject","maxConcurrentBuilds":1.0000000000000001})"));
    check(!service::LoadRuntimeConfiguration(path), "fractional scheduler count");
    Write(path, document("4", R"(,"runtimeChanges":{"maxAutomaticRetries":-0.0e999999999999999999999999})"));
    auto zero = service::LoadRuntimeConfiguration(path);
    check(zero && zero.Value().Changes.MaxAutomaticRetries == 0, "exact signed zero");
    // Rejecting an input must not poison a later load or the retained configuration.
    Write(path, document("4"));
    auto recovered = service::LoadRuntimeConfiguration(path);
    check(recovered && recovered.Value().ProjectManager.ProjectRoot == std::filesystem::canonical(root / "Project"),
          "valid retry after rejected input");
    std::cerr << "runtime number boundary failures=" << failures << '\n';
    Require(failures == 0, "Runtime JSON numeric or whitespace boundaries changed.");
    std::filesystem::remove(path);
}

void CheckRuntimeStrings(const std::filesystem::path& root) {
    const auto path=root/"string-input.json";
    const auto document=[](std::string_view profile) {
        return std::string(R"({"schemaVersion":4,"projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project","launchProfile":")")+
            std::string(profile)+R"("}})";
    };
    Write(path,document("配置😀.json"));
    const auto direct=service::LoadRuntimeConfiguration(path);
    Write(path,document(R"(\u914d\u7F6e\ud83d\ude00.json)"));
    const auto escaped=service::LoadRuntimeConfiguration(path);
    Require(direct && escaped && direct.Value().ProjectManager.LaunchProfile==
        escaped.Value().ProjectManager.LaunchProfile,"Unicode paths must decode identically");
    for(const auto invalid:{R"(\ud800)",R"(\udc00)",R"(\ud800\u0041)",R"(\u12xz)",R"(\u12)"}) {
        Write(path,document(invalid));
        auto rejected=service::LoadRuntimeConfiguration(path);
        Require(!rejected && rejected.GetError().Code()=="runtime_config.json_parse_failed",
            "Invalid Unicode escape was accepted");
    }
    Write(path,document(R"(profile.json\u0000hidden)"));
    Require(!service::LoadRuntimeConfiguration(path),"Escaped NUL bypassed the path contract");
    Write(path,R"({"schemaVersion":4,"\u0073chemaVersion":4,"projectManager":{}})");
    auto duplicate=service::LoadRuntimeConfiguration(path);
    Require(!duplicate && duplicate.GetError().Code()=="runtime_config.json_parse_failed",
        "Decoded duplicate JSON keys were accepted");
    Write(path,document(R"(\u914d\u7f6e.json)"));
    Require(bool(service::LoadRuntimeConfiguration(path)),"Invalid strings poisoned the next config load");
    std::filesystem::remove(path);
}

void CheckRuntimePathIdentity(const std::filesystem::path& root) {
    const auto path = root / "path-input.json";
    Write(path, R"({"schemaVersion":4,"projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"}})");
    Require(bool(service::LoadRuntimeConfiguration(path)), "path identity fixture must load");
    bool rejected = true;
    for (const bool trailingOnly : {false, true}) {
        auto text = path.native();
        text.push_back(std::filesystem::path::value_type{});
        if (!trailingOnly) text += std::filesystem::path("different.json").native();
        const auto loaded = service::LoadRuntimeConfiguration(std::filesystem::path(text));
        const bool invalid = !loaded && loaded.GetError().Code() == "runtime_config.path_invalid";
        std::cerr << "runtime path NUL trailing_only=" << trailingOnly
                  << " rejected=" << invalid << '\n';
        rejected = invalid && rejected;
    }
    Require(rejected, "NUL in a runtime configuration path must not select its prefix file");
    const auto recovered = service::LoadRuntimeConfiguration(path);
    Require(recovered && recovered.Value().Source == std::filesystem::canonical(path),
        "valid runtime path must remain loadable after rejected paths");
    std::filesystem::remove(path);
}

int Run(
    const std::filesystem::path& projectManagerLibrary,
    const std::filesystem::path& moduleFixture,
    const std::filesystem::path& legacyProjectManagerLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
                      ("tye-project-plan-test-" + serial);
    const auto projectRoot = root / "Project";
    std::filesystem::create_directories(projectRoot / "Assets");
    std::filesystem::create_directories(projectRoot / "Engine");
    const auto managerBinary = root / projectManagerLibrary.filename();
    const auto gameplayBinary = projectRoot / moduleFixture.filename();
    const auto legacyManagerBinary =
        root / legacyProjectManagerLibrary.filename();
    std::filesystem::copy_file(projectManagerLibrary, managerBinary);
    std::filesystem::copy_file(moduleFixture, gameplayBinary);
    std::filesystem::copy_file(
        legacyProjectManagerLibrary, legacyManagerBinary);

    const auto managerManifest = root / "project-manager.module.json";
    std::filesystem::copy_file(projectManagerLibrary.string() + ".manifest.json", managerManifest);
    std::filesystem::copy_file(moduleFixture.string() + ".manifest.json", projectRoot / "gameplay.module.json");
    const auto projectDocument = [](std::string_view name) {
        return std::string(
                   "{\"schemaVersion\":1,\"id\":\"test.project\",\"name\":\"") +
               std::string(name) +
               "\",\"defaultLaunchProfile\":\"launch_profiles/default.json\","
               "\"cacheRoot\":\".tye\"}";
    };
    const std::string profileDocument = R"({
  "schemaVersion":3,"id":"default",
  "resources":{"assetRoot":"Assets","updates":{"watch":true,
    "pollMilliseconds":100,"maxPendingMiB":16,
    "maxPendingMiBPerSource":8,"maxConcurrentPrepares":2,
    "dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},
  "modules":[{"manifest":"gameplay.module.json","watch":false}],
  "staticInstall":[],
  "worlds":[{"key":"main","name":"Main","validation":"safe","startActive":true,"install":["test.runtime.fixture"]}]
})";
    Write(projectRoot / ".tye/project.json", projectDocument("Project Plan Test"));
    Write(projectRoot / "launch_profiles/default.json", profileDocument);
    const auto runtimePath = root / "runtime.json";
    Write(runtimePath, R"({
  "schemaVersion":4,
  "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project","restartOnChange":false},
  "scheduler":{"ambiguousAccessPolicy":"stableSerialize","maxConcurrentBuilds":3,"maxQueuedBuilds":7},
  "runtimeChanges":{"pollMilliseconds":100,"maxPendingChanges":8,
    "maxConcurrentBuilds":2,"maxStateMiB":16,"maxStateMiBPerChange":8,
    "maxQueuedRequests":32,"maxRequestsPerEpoch":4,
    "requestAgingEpochs":3,"maxAutomaticRetries":5},
  "budget":{
    "global":{"softMiB":100,"admissionMiB":200,"hardMiB":240},
    "resource":{"softMiB":10,"admissionMiB":40,"hardMiB":50},
    "runtime":{"softMiB":10,"admissionMiB":40,"hardMiB":50},
    "module":{"softMiB":10,"admissionMiB":40,"hardMiB":50},
    "graph":{"softMiB":10,"admissionMiB":40,"hardMiB":50},
    "diagnostic":{"softMiB":5,"admissionMiB":20,"hardMiB":30},
    "emergency":{"rollbackMiB":10,"stopMiB":10,
      "diagnosticCriticalMiB":10,"retirementMiB":10},
    "reservationSlots":64,"emergencyReservationSlots":8,
    "emergencyArenaKiB":64,
    "criticalDiagnosticSlots":8,"opaqueModuleAdmissionMiB":4,
    "unavailableMarginMiB":2,"graphEstimateVersion":2,
    "diagnosticReaderScratchMiB":3,
    "moduleProtocolRecords":32,"moduleMetadataRecords":1024,"moduleMetadataMiB":2,
    "planPolicyRevision":3,"planSourceRecords":64,"planGenerationRecords":128,"planCandidateRecords":256,
    "planSourceMiB":1,"planGenerationMiB":2,"planCandidateMiB":4}
})");

    CheckRuntimeNumbers(root);
    CheckRuntimeStrings(root);
    CheckRuntimePathIdentity(root);
    {
        const auto size = std::filesystem::file_size(runtimePath);
        std::ofstream padding(runtimePath, std::ios::app | std::ios::binary);
        padding << std::string(tye::JsonInputLimits{}.Bytes - size, ' ');
    }
    auto configuration = service::LoadRuntimeConfiguration(runtimePath);
    Require(configuration && configuration.Value().Mode == ExecutionMode::Parallel,
            "omitted execution mode must remain parallel");
    {
        const auto entry = projectRoot / ".tye/runtime.json";
        Write(entry, R"({"schemaVersion":5,"projectManager":{"manifest":"gameplay.module.json"}})");
        auto local = service::LoadRuntimeConfiguration(entry);
        Require(local && local.Value().ProjectManager.ProjectRoot == std::filesystem::canonical(projectRoot) &&
            local.Value().ProjectManager.Manifest == std::filesystem::canonical(projectRoot / "gameplay.module.json"),
            "project-local runtime did not derive its root or resolve root-relative module paths");
        Write(projectRoot / "wrong-entry.json", R"({"schemaVersion":5,"projectManager":{"manifest":"gameplay.module.json"}})");
        Require(!service::LoadRuntimeConfiguration(projectRoot / "wrong-entry.json"),
            "project entry accepted a noncanonical location");
        Write(entry, R"({"schemaVersion":5,"projectManager":{"manifest":"gameplay.module.json","projectRoot":"Elsewhere"}})");
        Require(!service::LoadRuntimeConfiguration(entry), "project entry accepted a second project root");
        Write(entry, R"({"schemaVersion":5,"projectManager":{"manifest":"../project-manager.module.json"}})");
        Require(!service::LoadRuntimeConfiguration(entry), "project entry escaped its project root");
        std::filesystem::remove(entry);
        std::filesystem::remove(projectRoot / "wrong-entry.json");
    }
    for (const auto* mode : {"parallel", "strictStable", "invalid", ""}) {
        Write(root / "execution-mode.json", std::string(R"({"schemaVersion":4,
          "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
          "scheduler":{"ambiguousAccessPolicy":"reject","executionMode":")") + mode + R"("}})");
        auto parsed = service::LoadRuntimeConfiguration(root / "execution-mode.json");
        if (std::string_view(mode) == "parallel" || std::string_view(mode) == "strictStable") {
            Require(parsed && parsed.Value().Mode == (std::string_view(mode) == "parallel" ?
                    ExecutionMode::Parallel : ExecutionMode::StrictStable), "execution mode selection lost");
        } else Require(!parsed, "invalid execution mode accepted");
    }
    Require(configuration &&
                configuration.Value().AccessPolicy ==
                    AmbiguousAccessPolicy::StableSerialize &&
                configuration.Value().MaxConcurrentSchedulerBuilds == 3 &&
                configuration.Value().MaxQueuedSchedulerBuilds == 7 &&
                configuration.Value().Changes.MaxPendingChanges == 8 &&
                configuration.Value().Changes.MaxQueuedRequests == 32 &&
                configuration.Value().Changes.MaxRequestsPerEpoch == 4 &&
                configuration.Value().Changes.RequestAgingEpochs == 3 &&
                configuration.Value().Changes.MaxAutomaticRetries == 5 &&
                configuration.Value().Budget.Global.AdmissionLimit ==
                    200u * 1024u * 1024u &&
                configuration.Value().Budget.GraphEstimateVersion == 2 &&
                configuration.Value().Budget.ReservationSlots == 64 &&
                configuration.Value().Budget.EmergencyReservationSlots == 8,
            "runtime schema 4 did not parse");
    const auto& planPolicy = configuration.Value().Budget;
    Require(planPolicy.ModuleProtocolRecords == 32 && planPolicy.ModuleMetadataRecords == 1024 &&
        planPolicy.ModuleMetadataBytes == 2u * 1024u * 1024u && planPolicy.PlanPolicyRevision == 3 &&
        planPolicy.PlanSourceRecords == 64 && planPolicy.PlanGenerationRecords == 128 && planPolicy.PlanCandidateRecords == 256 &&
        planPolicy.PlanSourceBytes == 1024u * 1024u && planPolicy.PlanGenerationBytes == 2u * 1024u * 1024u &&
        planPolicy.PlanCandidateBytes == 4u * 1024u * 1024u, "Host Plan policy fields were not parsed exactly");
    Write(root / "invalid-plan-budget.json", R"({"schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
      "budget":{"planSourceRecords":10,"planGenerationRecords":9}})");
    Require(!service::LoadRuntimeConfiguration(root / "invalid-plan-budget.json"),
        "Host accepted inconsistent source/generation Plan limits");
    Write(root / "schema-three.json", R"({
      "schemaVersion":3,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"}
    })");
    const auto schemaThree =
        service::LoadRuntimeConfiguration(root / "schema-three.json");
    Require(
        !schemaThree &&
            schemaThree.GetError().Code() == "runtime_config.schema_invalid",
        "runtime schema 3 was not explicitly rejected");
    Write(root / "legacy.json", R"({"schemaVersion":1})");
    Require(!service::LoadRuntimeConfiguration(root / "legacy.json"),
            "runtime schema 1 was not rejected");
    Write(root / "unknown.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
      "unexpected":true
    })");
    Require(!service::LoadRuntimeConfiguration(root / "unknown.json"),
            "runtime schema 4 accepted an unknown root field");
    Write(root / "invalid-budget.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
      "runtimeChanges":{"maxPendingChanges":1,"maxConcurrentBuilds":2}
    })");
    Require(!service::LoadRuntimeConfiguration(root / "invalid-budget.json"),
            "runtime schema 4 accepted an impossible build budget");
    Write(root / "invalid-queue-policy.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
      "runtimeChanges":{"maxQueuedRequests":2,"maxRequestsPerEpoch":3,
        "requestAgingEpochs":0,"maxAutomaticRetries":17}
    })");
    Require(
        !service::LoadRuntimeConfiguration(root / "invalid-queue-policy.json"),
        "runtime schema 4 accepted an invalid queue policy");
    Write(root / "invalid-global-budget.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project"},
      "budget":{
        "global":{"softMiB":20,"admissionMiB":20,"hardMiB":30}
      }
    })");
    const auto invalidGlobalBudget =
        service::LoadRuntimeConfiguration(root / "invalid-global-budget.json");
    Require(
        !invalidGlobalBudget &&
            invalidGlobalBudget.GetError().Code() ==
                "budget.config_watermarks_invalid",
        "runtime schema 4 accepted invalid global budget watermarks");
    Write(root / "absolute-path.json", std::string(R"({
      "schemaVersion":4,
      "projectManager":{"manifest":")") +
        managerManifest.string() + R"(","projectRoot":"Project"}
    })");
    Write(root / "dot-path.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"./project-manager.module.json","projectRoot":"Project"}
    })");
    Write(root / "parent-path.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project/.."}
    })");
    Write(root / "backslash-path.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project\\Assets"}
    })");
    Require(
        !service::LoadRuntimeConfiguration(root / "absolute-path.json") &&
            !service::LoadRuntimeConfiguration(root / "dot-path.json") &&
            !service::LoadRuntimeConfiguration(root / "parent-path.json") &&
            !service::LoadRuntimeConfiguration(root / "backslash-path.json"),
        "runtime configuration accepted a non-logical persisted path");

    const auto outsideRoot = std::filesystem::path(root.string() + "-outside");
    std::filesystem::create_directories(outsideRoot);
    Write(outsideRoot / "manager.module.json", "{}\n");
    std::error_code linkError;
    std::filesystem::create_symlink(
        outsideRoot / "manager.module.json",
        root / "escaped-manager.module.json",
        linkError);
    Require(!linkError, "could not create runtime path escape fixture");
    Write(root / "symlink-path.json", R"({
      "schemaVersion":4,
      "projectManager":{"manifest":"escaped-manager.module.json","projectRoot":"Project"}
    })");
    Require(!service::LoadRuntimeConfiguration(root / "symlink-path.json"),
            "runtime configuration accepted a symlink outside its root");

    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    WorldManager worlds(events);
    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    service::ProjectSession project;
    Write(projectRoot/".tye/project.json",projectDocument(R"(\u914d\u7f6e\ud83d\ude00)"));
    auto projectOpened = project.Open(
        service::ProjectSessionOpenRequest{
            configuration.Value().ProjectManager.Manifest,
            configuration.Value().ProjectManager.ProjectRoot,
            configuration.Value().ProjectManager.LaunchProfile,
            configuration.Value().Source,
            std::chrono::milliseconds(1),
        },
        modules);
    const bool normalized =
        projectOpened && project.Current().Project.ProjectId == "test.project" &&
        project.Current().Assembly.Modules.size() == 1 &&
        project.Current().Assembly.Worlds.size() == 1 &&
        project.Current().Project.InputDependencies.size() == 2 &&
        modules.IsLoaded(project.Module());
    const auto normalizedError = !projectOpened
        ? "ProjectManager open failed: " + std::string(projectOpened.GetError().Code())
        : "ProjectManager normalized plan mismatch: project=" +
              project.Current().Project.ProjectId + ", modules=" +
              std::to_string(project.Current().Assembly.Modules.size()) +
              ", worlds=" +
              std::to_string(project.Current().Assembly.Worlds.size()) +
              ", inputs=" +
              std::to_string(
                  project.Current().Project.InputDependencies.size()) +
              ", loaded=" +
              std::to_string(modules.IsLoaded(project.Module()));
    Require(normalized, normalizedError.c_str());
    Require(project.Current().Project.ProjectName=="配置😀","ProjectManager did not decode Unicode metadata");
    for(const auto badName:{R"(\ud800)",R"(\udc00)",R"(\ud800\u0041)",R"(\u12xz)"}) {
        Write(projectRoot/".tye/project.json",projectDocument(badName));
        Require(!project.BeginProfileEdit() && project.Current().Project.ProjectName=="配置😀",
            "Invalid Unicode project metadata changed the retained plan");
    }
    Write(projectRoot/".tye/project.json",projectDocument(R"(\u914d\u7f6e\ud83d\ude00)"));
    Require(bool(project.Close()),"Unicode project session did not close");
    Write(projectRoot/".tye/project.json",projectDocument("Project Plan Test"));
    projectOpened=project.Open({configuration.Value().ProjectManager.Manifest,
        configuration.Value().ProjectManager.ProjectRoot,
        configuration.Value().ProjectManager.LaunchProfile,configuration.Value().Source,
        std::chrono::milliseconds(1)},modules);
    Require(bool(projectOpened),"Original project did not reopen after Unicode validation");
    auto moduleCatalog = service::DescribeProjectModules(project.Current());
    Require(moduleCatalog && moduleCatalog.Value().size() == 1 &&
                moduleCatalog.Value().front().Id == "test.runtime.fixture" &&
                moduleCatalog.Value().front().InstalledWorlds ==
                    std::vector<std::string>{"main"} &&
                !moduleCatalog.Value().front().StaticInstalled,
            "Host module catalog did not derive the World installation from the plan");
    auto duplicateModulePlan = project.Current();
    duplicateModulePlan.Assembly.Modules.push_back(
        duplicateModulePlan.Assembly.Modules.front());
    auto duplicateModuleCatalog =
        service::DescribeProjectModules(duplicateModulePlan);
    Require(!duplicateModuleCatalog &&
                duplicateModuleCatalog.GetError().Code() ==
                    "project.module_id_duplicate",
            "Host module catalog accepted duplicate module identities");
    auto directory = project.ListDirectory();
    Require(directory && std::any_of(directory.Value().begin(),
                directory.Value().end(), [](const auto& entry) {
                    return entry.Name == "Assets" && entry.Path == "Assets" &&
                           entry.Kind == tye::project::abi::ProjectEntryKind::Directory;
                }),
            "Host did not copy the ProjectManager's project-relative directory view");
    Require(!project.ListDirectory("../"),
            "Host accepted a workspace directory outside the project root");
    const auto localPlugin = root / "LocalPlugin";
    Write(localPlugin / "plugin.json",
          R"({"schemaVersion":1,"id":"test.host.plugin","version":"1.0.0","requiredModules":[]})");
    Write(localPlugin / "Assets/sample.bin", "plugin-asset");
    Require(static_cast<bool>(project.InstallLocalPlugin(localPlugin)),
            "Host could not install a local plugin through ProjectSession");
    auto installedPlugins = project.ListInstalledPlugins();
    Require(installedPlugins && installedPlugins.Value().size() == 1 &&
                installedPlugins.Value().front().Id == "test.host.plugin" &&
                installedPlugins.Value().front().Version == "1.0.0" &&
                installedPlugins.Value().front().Manifest.string().find(
                    "plugin.json") != std::string::npos,
            "Host did not expose the ProjectManager installed plugin catalog");
    const auto duplicatePlugin = project.InstallLocalPlugin(localPlugin);
    Require(!duplicatePlugin &&
                duplicatePlugin.GetError().Code() == "project.plugin_already_installed",
            "Host did not report a duplicate local plugin identity");
    auto edit = project.BeginProfileEdit();
    Require(edit && edit.Value().Plan.Assembly.Worlds.size() == 1 &&
                edit.Value().Plan.Assembly.Worlds.front().Install.size() == 1 &&
                edit.Value().Selections.size() == 1 &&
                edit.Value().Selections.front().Kind ==
                    project::abi::ProjectProfileSelectionKind::WorldModule &&
                edit.Value().Selections.front().WorldKey == "main" &&
                edit.Value().Selections.front().Value == "test.runtime.fixture",
            "Host did not expose a complete project profile edit candidate");
    const project::abi::ProjectProfileEditOperation removeModule{
        sizeof(project::abi::ProjectProfileEditOperation),
        project::abi::ProjectProfileEditOperationKind::WorldModule,
        0, 0, {"main", 4}, {"test.runtime.fixture", 20}};
    auto withoutModule = project.ApplyProfileEdit(
        edit.Value().Handle, removeModule);
    Require(withoutModule &&
                withoutModule.Value().Plan.Assembly.Worlds.front().Install.empty() &&
                project.Current().Assembly.Worlds.front().Install.size() == 1,
            "Host profile edit mutated the active plan before commit");
    project.CancelProfileEdit(edit.Value().Handle);
    Require(!project.CommitProfileEdit(edit.Value().Handle),
            "A cancelled Host profile edit could still commit");
    auto pending = project.BeginProfileEdit();
    Require(static_cast<bool>(pending),
            "Host could not start a new edit after cancellation");
    const project::abi::ProjectProfileEditOperation validation{
        sizeof(project::abi::ProjectProfileEditOperation),
        project::abi::ProjectProfileEditOperationKind::WorldValidation,
        0, 0, {"main", 4}, {"debug", 5}};
    auto debugCandidate = project.ApplyProfileEdit(
        pending.Value().Handle, validation);
    Require(debugCandidate &&
                debugCandidate.Value().Plan.Assembly.Worlds.front().Validation ==
                    ValidationMode::Debug &&
                project.Current().Assembly.Worlds.front().Validation ==
                    ValidationMode::Safe,
            "Host did not preserve candidate and active World validation separately");
    Require(project.CommitProfileEdit(pending.Value().Handle) &&
                project.Current().Assembly.Worlds.front().Validation ==
                    ValidationMode::Safe,
            "Profile file commit was confused with live World application");
    Write(projectRoot / "launch_profiles/default.json", profileDocument);
    // v5 carries exact 64-bit selection IDs through the real ProjectManager
    // DSO and Host sink; refresh never mutates the active configuration.
    const auto selectionProfile = [&](std::string selection) {
        auto text = profileDocument;
        const std::string empty = "\"representations\":[]";
        text.replace(text.find(empty), empty.size(), "\"representations\":[" + selection + "]");
        const std::string catalogs = "\"dataCatalogs\":[]";
        text.replace(text.find(catalogs), catalogs.size(),
            "\"dataCatalogs\":[{\"id\":\"mesh\",\"buildId\":\"v1\",\"library\":\"" +
            gameplayBinary.filename().string() + "\"}]");
        return text;
    };
    const std::string selection = R"({"stableType":"fedcba9876543210",
      "representation":"0123456789abcdef","recipe":"1111222233334444",
      "catalogId":"mesh","providerModuleId":"test.runtime.fixture","codecId":"fffffffffffffffe"})";
    const auto refreshProfile = [&](const std::string& text) {
        Write(projectRoot / "launch_profiles/default.json", text);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        return project.Refresh();
    };
    auto selected = refreshProfile(selectionProfile(selection));
    Require(selected && selected.Value().Kind == service::ProjectSessionRefreshKind::CandidateReady &&
                selected.Value().Plan && selected.Value().Plan->Assembly.Resources->Representations.size() == 1,
            "v5 did not emit a representation candidate");
    const auto& received = selected.Value().Plan->Assembly.Resources->Representations.front();
    Require(received.StableType == 0xfedcba9876543210ull &&
                received.Representation == 0x0123456789abcdefull &&
                received.Recipe == 0x1111222233334444ull &&
                received.CodecId == 0xfffffffffffffffeull && received.CatalogId == "mesh" &&
                received.ProviderModuleId == "test.runtime.fixture" &&
                project.Current().Assembly.Resources->Representations.empty(),
            "representation selection lost identity bits or modified active configuration");
    Require(selected.Value().CandidateFingerprint != 0, "selection candidate has no fingerprint");
    project.Cancel(selected.Value().Candidate);
    auto duplicate = refreshProfile(selectionProfile(selection + "," + selection));
    Require(!duplicate && duplicate.GetError().Code() == "project.representation_invalid",
            "duplicate stable type selection was accepted");
    auto unknownText = selection;
    unknownText.replace(unknownText.find("\"mesh\""), 6, "\"missing\"");
    auto unknown = refreshProfile(selectionProfile(unknownText));
    Require(!unknown && unknown.GetError().Code() == "project.plan_representation_catalog_unknown",
            "Host accepted a representation for an undeclared catalog");
    const auto commandPortProfile = [&](std::string relationships) {
        auto text = profileDocument;
        const std::string install = "\"install\":[\"test.runtime.fixture\"]";
        const auto position = text.find(install);
        Require(position != std::string::npos, "World install fixture is missing");
        text.replace(position, install.size(), install +
            ",\"commandPortDependencies\":[" + relationships + "]");
        return text;
    };
    const std::string relation = R"({"firstModule":"test.runtime.fixture",
      "firstPort":"test.first","secondModule":"test.runtime.fixture",
      "secondPort":"test.second","activationModule":"test.runtime.fixture"})";
    auto commandPorts = refreshProfile(commandPortProfile(relation));
    Require(commandPorts && commandPorts.Value().Kind ==
                service::ProjectSessionRefreshKind::CandidateReady &&
                commandPorts.Value().Plan &&
                commandPorts.Value().Plan->Assembly.Worlds.front()
                    .CommandPortDependencies.size() == 1 &&
                commandPorts.Value().Plan->Assembly.Worlds.front()
                    .CommandPortDependencies.front().FirstPort == "test.first" &&
                project.Current().Assembly.Worlds.front()
                    .CommandPortDependencies.empty(),
            "ProjectManager did not pass the World Command Port relation to the candidate");
    project.Cancel(commandPorts.Value().Candidate);
    auto optionalCommandProfile = profileDocument;
    const std::string profileSchemaThree = "\"schemaVersion\":3";
    const auto schemaPosition = optionalCommandProfile.find(profileSchemaThree);
    Require(schemaPosition != std::string::npos,
        "Project profile schema fixture is missing.");
    optionalCommandProfile.replace(schemaPosition, profileSchemaThree.size(),
        "\"schemaVersion\":4");
    const std::string staticInstall = "\"staticInstall\":[]";
    const auto staticPosition = optionalCommandProfile.find(staticInstall);
    Require(staticPosition != std::string::npos,
        "Project profile static installation fixture is missing.");
    optionalCommandProfile.replace(staticPosition, staticInstall.size(),
        "\"staticInstall\":[],\"enabledPlugins\":[]");
    const std::string worldInstall = "\"install\":[\"test.runtime.fixture\"]";
    const auto worldPosition = optionalCommandProfile.find(worldInstall);
    Require(worldPosition != std::string::npos,
        "Project profile World installation fixture is missing.");
    optionalCommandProfile.replace(worldPosition, worldInstall.size(),
        worldInstall + ",\"optionalCommands\":[\"test.runtime.optional\"]");
    auto optionalCommands = refreshProfile(optionalCommandProfile);
    Require(optionalCommands && optionalCommands.Value().Kind ==
                service::ProjectSessionRefreshKind::CandidateReady &&
                optionalCommands.Value().Plan &&
                optionalCommands.Value().Plan->Assembly.Worlds.front()
                    .SelectedOptionalCommands ==
                    std::vector<std::string>{"test.runtime.optional"} &&
                project.Current().Assembly.Worlds.front()
                    .SelectedOptionalCommands.empty(),
            "ProjectManager did not isolate optional Command candidate selection.");
    project.Cancel(optionalCommands.Value().Candidate);
    auto invalidActivation = relation;
    invalidActivation.replace(
        invalidActivation.find("\"activationModule\":\"test.runtime.fixture\""),
        std::string("\"activationModule\":\"test.runtime.fixture\"").size(),
        "\"activationModule\":\"other.module\"");
    auto rejectedActivation = refreshProfile(commandPortProfile(invalidActivation));
    Require(!rejectedActivation &&
                rejectedActivation.GetError().Code() ==
                    "project.plan_command_port_dependency_invalid",
            "World Command Port relation accepted an unrelated activation module");
    auto rejectedDuplicate = refreshProfile(commandPortProfile(relation + "," + relation));
    Require(!rejectedDuplicate &&
                rejectedDuplicate.GetError().Code() ==
                    "project.plan_command_port_dependency_duplicate",
            "World Command Port relation accepted a duplicate");
    auto oldProfile = profileDocument;
    oldProfile.replace(oldProfile.find("\"schemaVersion\":3"), 17, "\"schemaVersion\":2");
    Require(!refreshProfile(oldProfile), "old launch profile schema was accepted");
    auto recoveredSelection = refreshProfile(profileDocument);
    Require(recoveredSelection && project.Commit(recoveredSelection.Value().Candidate),
            "selection rejection did not preserve usable project session");
    const auto escapedProfile = outsideRoot / "outside-profile.json";
    Write(escapedProfile, profileDocument);
    std::filesystem::create_directory_symlink(
        outsideRoot, projectRoot / "escape", linkError);
    Require(!linkError, "could not create project path escape fixture");
    Write(
        projectRoot / ".tye/project.json",
        R"({"schemaVersion":1,"id":"test.project","name":"Escaped","defaultLaunchProfile":"escape/outside-profile.json","cacheRoot":".tye"})");
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto escapedRefresh = project.Refresh();
    Require(!escapedRefresh &&
                project.Current().Project.ProjectName ==
                    "Project Plan Test" &&
                project.Current().Assembly.Modules.size() == 1 &&
                project.Current().Assembly.Worlds.size() == 1 &&
                modules.IsLoaded(project.Module()),
            "a project symlink escape disturbed the active runtime plan");
    std::filesystem::remove(projectRoot / "escape", linkError);
    Require(!linkError, "could not remove project path escape fixture");
    Write(projectRoot / ".tye/project.json", projectDocument("Project Plan Test"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto restoredPath = project.Refresh();
    Require(restoredPath &&
                restoredPath.Value().Kind ==
                    service::ProjectSessionRefreshKind::CandidateReady &&
                project.Commit(restoredPath.Value().Candidate),
            "the valid project plan did not recover after a path rejection");
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto unchanged = project.Refresh();
    Require(unchanged &&
                unchanged.Value().Kind ==
                    service::ProjectSessionRefreshKind::Unchanged,
            "unchanged project session produced a candidate");
    Write(
        projectRoot / "launch_profiles/default.json",
        "{\"schemaVersion\":2}\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto invalidRefresh = project.Refresh();
    Require(
        !invalidRefresh && modules.IsLoaded(project.Module()) &&
            project.Current().Assembly.Worlds.size() == 1,
        "an invalid project refresh disturbed the active session");
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto repeatedInvalid = project.Refresh();
    Require(repeatedInvalid &&
                repeatedInvalid.Value().Kind ==
                    service::ProjectSessionRefreshKind::Unchanged,
            "an unchanged invalid project file was reparsed");
    Write(
        projectRoot / ".tye/project.json",
        projectDocument("Project Metadata Updated"));
    Write(projectRoot / "launch_profiles/default.json", profileDocument);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto metadataRefresh = project.Refresh();
    Require(
        metadataRefresh &&
            metadataRefresh.Value().Kind ==
                service::ProjectSessionRefreshKind::CandidateReady &&
            metadataRefresh.Value().Plan.has_value() &&
            metadataRefresh.Value().Plan->Project.ProjectName ==
                "Project Metadata Updated" &&
            metadataRefresh.Value().Plan->Assembly ==
                project.Current().Assembly,
        "a metadata-only change did not produce an equivalent candidate");
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "commit", 1) == 0,
            "could not enable ProjectManager commit failure injection");
    auto retryableCommit =
        project.Commit(metadataRefresh.Value().Candidate);
    Require(!retryableCommit &&
                retryableCommit.GetError().Code() ==
                    "project.refresh_commit_retryable" &&
                project.Current().Project.ProjectName ==
                    "Project Plan Test",
            "a retryable provider commit failure changed the Host plan");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "could not clear ProjectManager commit failure injection");
    Require(project.Commit(metadataRefresh.Value().Candidate) &&
                project.Current().Project.ProjectName ==
                    "Project Metadata Updated",
            "an equivalent metadata candidate did not commit");

    const auto manager = project.Module();
    auto blockedUnload = modules.UnloadAtEpochBoundary(manager);
    Require(!blockedUnload && modules.IsLoaded(manager),
            "ProjectManager unloaded while its Capability Lease was active");

    Write(projectRoot / ".tye/project.json", projectDocument("Stale Candidate"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto staleRefresh = project.Refresh();
    Require(staleRefresh &&
                staleRefresh.Value().Kind ==
                    service::ProjectSessionRefreshKind::CandidateReady,
            "a valid refresh candidate was not prepared");
    Write(projectRoot / ".tye/project.json", projectDocument("Latest Candidate"));
    Require(!project.Commit(staleRefresh.Value().Candidate),
            "atomic commit accepted a candidate after its input changed");
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto replacementRefresh = project.Refresh();
    Require(replacementRefresh &&
                replacementRefresh.Value().Kind ==
                    service::ProjectSessionRefreshKind::CandidateReady &&
                replacementRefresh.Value().Plan->Project.ProjectName ==
                    "Latest Candidate",
            "the stale candidate was not superseded");
    project.Cancel(replacementRefresh.Value().Candidate);

    Require(project.Current().Assembly.Resources.has_value() &&
                static_cast<bool>(resources.Configure(
                    *project.Current().Assembly.Resources)),
            "ResourceManager rejected the normalized resource configuration");
    auto startupBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(startupBudget.IsSuccess(), "Could not create Composer budget");
    RuntimeStartupComposer composer(modules, worlds, events, startupBudget.Value().get());
    const auto modulesBeforeFailedStartup =
        modules.DiagnosticSnapshot().Modules.size();
    auto rejectedAssembly = project.Current().Assembly;
    rejectedAssembly.StaticInstall.push_back("test.runtime.missing");
    RuntimeStartupState unresolvedStartup;
    auto rejectedStartup = composer.Apply(
        rejectedAssembly, &unresolvedStartup);
    Require(!rejectedStartup &&
                rejectedStartup.GetError().Code() ==
                    "runtime_config.install_module_missing" &&
                unresolvedStartup.Empty() &&
                modules.DiagnosticSnapshot().Modules.size() ==
                    modulesBeforeFailedStartup,
            "A rejected startup acquired module or World ownership.");
    auto startupAssembly = project.Current().Assembly;
    startupAssembly.StaticInstall.push_back("test.runtime.fixture");
    auto startup = composer.Apply(startupAssembly, &unresolvedStartup);
    Require(startup && startup.Value().Worlds.size() == 1 &&
                startup.Value().Modules.size() == 1,
            "Project runtime plan did not compose");
    Require(worlds.HasModuleBinding(
                startup.Value().Worlds.front(), startup.Value().Modules.front()),
            "Project module was not installed into its World");
    Require(worlds.HasStaticModuleBinding(startup.Value().Modules.front()) &&
        startupBudget.Value()->Snapshot().Global.ChargedBytes == 0,
        "Composer static/world installation or no-pending scratch lifetime changed");
    auto retainedStartupLease =
        modules.AcquireGeneration(startup.Value().Modules.front());
    Require(static_cast<bool>(retainedStartupLease),
            "could not retain the startup generation for shutdown coverage");
    auto blockedStartupShutdown = composer.Shutdown(startup.Value());
    Require(!blockedStartupShutdown && startup.Value().Worlds.empty() &&
                startup.Value().Modules.size() == 1 &&
                modules.IsLoaded(startup.Value().Modules.front()),
            "blocked startup shutdown discarded its unresolved module owner");
    retainedStartupLease =
        decltype(retainedStartupLease)::Failure("released", "released");
    Require(composer.Shutdown(startup.Value()) && startup.Value().Empty(),
            "startup shutdown did not resume after its blocker cleared");

    std::filesystem::last_write_time(
        managerManifest,
        std::filesystem::file_time_type::clock::now() +
            std::chrono::seconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto managerManifestRefresh = project.Refresh();
    Require(managerManifestRefresh &&
                managerManifestRefresh.Value().Kind ==
                    service::ProjectSessionRefreshKind::ManagerRestartRequired,
            "a ProjectManager manifest change did not require restart");
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "close", 1) == 0,
            "could not enable ProjectManager close failure injection");
    auto blockedClose = project.Close();
    Require(!blockedClose && project.IsOpen() &&
                modules.IsLoaded(manager),
            "a failed ProjectManager close discarded its owner chain");
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
            "could not clear ProjectManager close failure injection");
    Require(project.Close() && !modules.IsLoaded(manager),
            "ProjectManager did not unload after its Session closed");

    auto unknownCatalog = profileDocument;
    const auto selections = unknownCatalog.find("\"representations\":[]");
    Require(selections != std::string::npos, "representation fixture missing");
    unknownCatalog.replace(selections, std::string("\"representations\":[]").size(),
        R"("representations":[{"stableType":"0000000000000001",
        "representation":"0000000000000002","recipe":"0000000000000003",
        "catalogId":"missing","codecId":"0000000000000000"}])");
    Write(projectRoot / "unknown-catalog.json", unknownCatalog);
    const service::ProjectSessionOpenRequest rejectedRequest{
        managerManifest, projectRoot, "unknown-catalog.json", runtimePath,
        std::chrono::milliseconds(1)};
    service::ProjectSession failedOpen;
    const auto initialModules = modules.DiagnosticSnapshot().Modules.size();
    for (unsigned attempt = 0; attempt != 2; ++attempt) {
        const auto rejected = failedOpen.Open(rejectedRequest, modules);
        Require(!rejected && rejected.GetError().Code() ==
                    "project.plan_representation_catalog_unknown" &&
                !failedOpen.IsOpen() && !failedOpen.Module().IsValid() &&
                modules.DiagnosticSnapshot().Modules.size() == initialModules,
            "an unblocked failed Open lost its original error or leaked a module");
    }
    Require(::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "close", 1) == 0,
        "could not block failed-open session cleanup");
    const auto rejected = failedOpen.Open(rejectedRequest, modules);
    const auto failedModule = failedOpen.Module();
    const auto blockedAgain = failedOpen.Close();
    const auto cannotReplace = failedOpen.Open(rejectedRequest, modules);
    Require(::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE") == 0,
        "could not release failed-open session cleanup");
    Require(!rejected && rejected.GetError().Code() ==
                "project.plan_representation_catalog_unknown" &&
            failedOpen.IsOpen() && modules.IsLoaded(failedModule) &&
            !blockedAgain && blockedAgain.GetError().Code() ==
                "project.session_close_retryable" &&
            !cannotReplace && cannotReplace.GetError().Code() ==
                "project.session_already_owned" && failedOpen.Module() == failedModule,
        "failed Open did not retain its exact session and capability owner for retry");
    auto generation = modules.AcquireGeneration(failedModule);
    Require(static_cast<bool>(generation), "could not retain failed-open generation");
    const auto generationBlocked = failedOpen.Close();
    const auto cannotReplaceRetiring = failedOpen.Open(rejectedRequest, modules);
    Require(!generationBlocked && generationBlocked.GetError().Code() ==
                "module.generation_busy" &&
            !failedOpen.IsOpen() && failedOpen.Module() == failedModule &&
            modules.IsLoaded(failedModule) &&
            !cannotReplaceRetiring && cannotReplaceRetiring.GetError().Code() ==
                "project.session_already_owned",
        "failed-open cleanup lost the generation-blocked module or replaced its owner");
    generation = decltype(generation)::Failure("released", "released");
    Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                    "retire_close", 1) == 0,
        "could not block failed-open physical module retirement");
    const auto physicalBlocked = failedOpen.Close();
    const auto physicalRetry = failedOpen.Close();
    const auto cannotReplacePhysical = failedOpen.Open(rejectedRequest, modules);
    Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
        "could not release failed-open physical module retirement");
    Require(!physicalBlocked && !physicalRetry &&
            physicalBlocked.GetError().Code() == "module.shutdown_retirement_blocked" &&
            physicalRetry.GetError().Code() == "module.shutdown_retirement_blocked" &&
            failedOpen.Module() == failedModule && !modules.IsLoaded(failedModule) &&
            !cannotReplacePhysical && cannotReplacePhysical.GetError().Code() ==
                "project.session_already_owned",
        "failed-open cleanup discarded its committed physical module retirement");
    Require(failedOpen.Close() && !failedOpen.Module().IsValid() &&
            !modules.IsLoaded(failedModule) && failedOpen.Close(),
        "failed-open cleanup did not resume and finish its original physical retirement");

    service::ProjectSession librarySession;
    auto libraryOpened = librarySession.Open(
        service::ProjectSessionOpenRequest{
            configuration.Value().ProjectManager.Manifest,
            configuration.Value().ProjectManager.ProjectRoot,
            configuration.Value().ProjectManager.LaunchProfile,
            configuration.Value().Source,
            std::chrono::milliseconds(1),
        },
        modules);
    Require(static_cast<bool>(libraryOpened),
            "ProjectManager could not reopen for library monitoring");
    std::filesystem::last_write_time(
        managerBinary,
        std::filesystem::file_time_type::clock::now() +
            std::chrono::seconds(2));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    auto managerLibraryRefresh = librarySession.Refresh();
    Require(managerLibraryRefresh &&
                managerLibraryRefresh.Value().Kind ==
                    service::ProjectSessionRefreshKind::ManagerRestartRequired,
            "a ProjectManager library change did not require restart");
    Require(static_cast<bool>(librarySession.Close()),
            "the library monitoring Session did not close");

    const auto legacyManifest = root / "legacy-project-manager.module.json";
    std::filesystem::copy_file(legacyProjectManagerLibrary.string() + ".manifest.json", legacyManifest);
    auto legacyDefinition = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = legacyManifest,
    });
    Require(static_cast<bool>(legacyDefinition),
            "the legacy ProjectManager fixture did not load");
    auto legacyCapability =
        modules.AcquireCapability<LegacyProjectManagerApiV4>();
    auto currentCapability =
        modules.AcquireCapability<project::abi::ProjectManagerApi>();
    Require(legacyCapability && !currentCapability,
            "the legacy fixture did not expose only Capability v4");
    legacyCapability.Value() = {};
    Require(static_cast<bool>(
                modules.UnloadAtEpochBoundary(legacyDefinition.Value())),
            "the legacy ProjectManager fixture did not unload");
    service::ProjectSession legacySession;
    auto legacyOpened = legacySession.Open(
        service::ProjectSessionOpenRequest{
            legacyManifest,
            configuration.Value().ProjectManager.ProjectRoot,
            {},
            configuration.Value().Source,
            std::chrono::milliseconds(1),
        },
        modules);
    Require(!legacyOpened,
            "ProjectSession accepted the removed Capability v4 contract");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::remove_all(outsideRoot, cleanupError);
    return 0;
}
}  // namespace

int main(int argumentCount, char** arguments) {
    try {
        if (argumentCount != 4) {
            throw std::runtime_error(
                "Expected ProjectManager, runtime module and legacy manager paths.");
        }
        return Run(arguments[1], arguments[2], arguments[3]);
    } catch (const std::exception& exception) {
        std::cerr << "runtime configuration test failed: "
                  << exception.what() << '\n';
        return 1;
    }
}

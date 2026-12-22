#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleManifestAuthor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SystemHostTopologyTransaction.hpp>
#include <WorldManager/include/coreOnly/tye/world/OwnedSourceSnapshot.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <stdexcept>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include "../../engine/sdk/ModuleSdk/source/internal/SystemHostTestHooks.hpp"

namespace tye {
struct WorldManagerMetadataTestAccess {
    static bool SeedRevision(WorldManager& manager, WorldHandle handle, std::uint64_t value) {
        auto* world = manager._worlds.Get(handle);
        if (!world || value < world->CodeRevision || world->CodeRevision == UINT64_MAX) return false;
        world->CodeRevision = value;
        return true;
    }
};
}

namespace {
using namespace tye;
void Require(bool value, const char* why) { if (!value) throw std::runtime_error(std::string(why)); }
template<class T> std::uint64_t LoaderContractHash(const T& value) {
    if constexpr (requires { value.ContractHash; }) return value.ContractHash;
    else return 0;
}
void CheckResourceLoaderWireHash() {
    abi::RuntimeModuleDescriptor source{}; source.StructSize = sizeof(source);
    source.ModuleId = {"test.loader.contract", 20}; source.DisplayName = {"Loader contract", 15};
    source.Version = {"1.0.0", 5}; source.PackageRevision = 1;
    abi::ResourceLoaderDescriptor native{0x1234, 0x5678, {"Loader contract", 15}, 3, UINT64_C(0x719245d398ab1321)};
    source.ResourceLoaders = &native; source.ResourceLoaderCount = 1;
    {
        abi::RuntimeModuleCExportState authored(source);
        Require(authored.Descriptor().ResourceLoaders[0].ContractHash == native.ContractHash,
            "Native author omitted user loader contract");
        auto value = service::CopyRuntimeModuleDescriptor(authored.Descriptor(),
            {authored.Protocols(), authored.ProtocolCount()}, nullptr);
        Require(bool(value) && value.Value().ResourceLoaders.front().ContractHash == native.ContractHash,
            "Native/C/Host loader contract round-trip failed");
        auto metadata = authored.Descriptor(); auto altered = metadata.ResourceLoaders[0];
        altered.ContractHash ^= 1; metadata.ResourceLoaders = &altered;
        Require(!service::CopyRuntimeModuleDescriptor(metadata,
            {authored.Protocols(), authored.ProtocolCount()}, nullptr), "Mismatched loader declaration hash accepted");
    }
    native.ContractHash = 0;
    Require(!service::CopyRuntimeModuleDescriptor(source), "Native loader with zero contract accepted");
    source.ResourceLoaders = nullptr; source.ResourceLoaderCount = 0;
    abi::RuntimeModuleCExportState exported(source);
    const auto protocols = std::span(exported.Protocols(), exported.ProtocolCount());
    for (const std::uint64_t hash : {UINT64_C(0), UINT64_C(0x719245d398ab1321),
                                   UINT64_C(0x91a27680e3df4157), UINT64_MAX}) {
        auto metadata = exported.Descriptor();
        const TyeAbiResourceLoaderDescriptor loader{sizeof(TyeAbiResourceLoaderDescriptor), 3,
            hash, 0x1234, 0x5678, {"Loader contract", 15}, {0, 0}};
        metadata.ResourceLoaders = &loader; metadata.ResourceLoaderCount = 1;
        std::size_t bytes = 0;
        Require(TyeModuleDeclarationScratchBytesV2(&metadata, protocols.size(), &bytes), "Loader canonical sizing");
        std::vector<std::uint32_t> scratch(bytes / sizeof(std::uint32_t));
        Require(TyeComputeModuleDeclarationV2(&metadata, protocols.data(), protocols.size(), nullptr,
            scratch.data(), bytes, &metadata.DeclarationHash), "Loader canonical identity");
        metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(metadata.DeclarationHash);
        auto copied = service::CopyRuntimeModuleDescriptor(metadata, protocols, nullptr);
        if (!hash) {
            Require(!copied && copied.GetError().Code() == "runtime_module.invalid_c_resource_loader", "Zero loader contract accepted");
        } else {
            Require(bool(copied) && copied.Value().ResourceLoaders.size() == 1 &&
                LoaderContractHash(copied.Value().ResourceLoaders.front()) == hash,
                "C loader contract was dropped or replaced by an internal hash");
        }
    }
}
void CheckRevisionExhaustion() {
    struct Command {
        void Bind(CommandBindContext&) {}
        CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
    };
    SystemHost<SchedulerCommand> host("revision", ModuleGenerationOwner{{91, 1}, 1});
    auto stale = host.BeginUpdate();
    Require(system_host_test::Access::SeedRevisions(host, UINT64_MAX - 1), "Seed original Host revisions");
    auto last = host.BeginUpdate();
    Require(bool(last.Bind<Command>({"last revision Command", ExecutionAffinity::AnyWorker, {}, {}})),
        "Prepare final real Command");
    Require(bool(last.Commit()) && host.Revision() == UINT64_MAX, "Final Host revision must be issued once");
    for (unsigned i = 0; i < 3; ++i) {
        auto next = host.BeginUpdate(); auto result = next.Commit();
        Require(!result && result.GetError().Code() == "system_host.revision_exhausted" &&
            host.Revision() == UINT64_MAX, "Host revision wrapped or reused");
    }
    Require(!stale.Commit(), "Old Host update revived after exhaustion");
    Require(system_host_test::Access::Plan(host)->Commands.size() == 1, "Exhaustion lost the last real Command");
    const auto scope = SchedulerScopeId{1, 2, 3};
    Require(!host.SetPrimaryScope(scope) && !host.PrimaryScope() && !host.AttachScope(scope), "Exhausted scope mutation accepted");
    EventLog events; WorldManager worlds(events);
    auto world = worlds.CreateWorld("revision", ValidationMode::Safe); Require(bool(world), "Create revision World");
    Require(WorldManagerMetadataTestAccess::SeedRevision(worlds, world.Value(), UINT64_MAX - 1), "Seed original World revision");
    Require(bool(worlds.InstallModuleBinding(world.Value(), ModuleHandle{101, 1})), "Final World revision rejected");
    auto rejected = worlds.InstallModuleBinding(world.Value(), ModuleHandle{102, 1});
    Require(!rejected && rejected.GetError().Code() == "world.revision_exhausted" &&
        !worlds.HasModuleBinding(world.Value(), ModuleHandle{102, 1}), "World exhaustion changed binding state");
    ModuleManager modules(events);
    auto module = modules.RegisterModule("test.revision"); Require(bool(module), "Register revision module");
    Require(module_manager_test::SeedCapabilityRevisionForTest(modules, UINT64_MAX - 1), "Seed original capability revision");
    ModuleDescriptorSnapshot descriptor{}; descriptor.Id = "test.revision"; descriptor.DisplayName = "Revision";
    Require(bool(modules.InstallDescriptor(module.Value(), descriptor)) && modules.CapabilityRevision() == UINT64_MAX,
        "Final capability revision rejected");
    descriptor.DisplayName = "Rejected replacement";
    const auto refused = modules.ReplaceDescriptorAtEpochBoundary(module.Value(), descriptor, 2);
    Require(!refused && refused.GetError().Code() == "module.capability_revision_exhausted" &&
        modules.CapabilityRevision() == UINT64_MAX, "Capability revision wrapped or reused");
    Require(modules.GetDescriptor(module.Value())->DisplayName == "Revision", "Exhaustion changed the installed descriptor");
    std::cout << "revision exhaustion: Host/World/capability rejected without wrap or stale publication\n";
}
template<class T> void Success(const Result<T>& result) {
    if (!result) throw std::runtime_error(std::string(std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message())));
}
void Check() {
    abi::RuntimeModuleDescriptor source{};
    source.StructSize = sizeof(source);
    source.ModuleId = {"test.metadata", 13}; source.DisplayName = {"Metadata", 8}; source.Version = {"1.0.0", 5};
    source.PackageRevision = 7;
    abi::RuntimeModuleCExportState exported(source);
    const auto& d = exported.Descriptor();
    const TyeAsyncRequirementsV1 zero{};
    Require(!d.AsyncPresent && std::memcmp(&zero, &d.Async, sizeof(zero)) == 0,
        "Synchronous metadata fabricated async demand");
    Require(d.PackageRevision == 7, "Package identity still depends on Async");
    auto copy = service::CopyRuntimeModuleDescriptor(d,
        {exported.Protocols(), exported.ProtocolCount()}, nullptr);
    Success(copy);
    Require(!copy.Value().AsyncPresent && !copy.Value().Async.Grant.GrantedFeatures &&
        copy.Value().Async.WorkBudgetBytes == 0, "Synchronous copy granted async resources");
    auto measured = service::MeasureRuntimeModuleMetadata(d, 1024 * 1024, 100);
    Success(measured);
    Require(!service::MeasureRuntimeModuleMetadata(d, sizeof(d) - 1, 100), "Metadata byte bound ignored");
    auto author = abi::MakeModuleManifestAuthorV10(d, exported.Protocols(), exported.ProtocolCount(), nullptr, "module.dylib");
    const auto first = abi::ComputeModuleManifestFingerprintV10(author);
    author.Tags.push_back("editor");
    Require(abi::ComputeModuleManifestFingerprintV10(author) != first, "Manifest tag omitted from identity");
    author.Tags.clear();

    const auto path = std::filesystem::temp_directory_path() /
        ("tye-schema10-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    struct FileOwner {
        std::filesystem::path Path;
        ~FileOwner() { std::error_code ignored; std::filesystem::remove(Path, ignored); }
    } cleanup{path};
    const auto write = [&](const auto& input) {
        std::ofstream out(path); out << abi::WriteModuleManifestV10(input);
        Require(bool(out), "Could not write test manifest");
    };
    write(author);
    auto manifest = service::LoadModuleManifest(path); Success(manifest);
    {
        struct GroupedNumbers final : std::numpunct<char> {
            char do_thousands_sep() const override { return ','; }
            std::string do_grouping() const override { return "\3"; }
        };
        const auto canonical = abi::WriteModuleManifestV10(author);
        std::string localized;
        {
            struct RestoreLocale {
                std::locale Previous;
                ~RestoreLocale() { std::locale::global(Previous); }
            } restore{std::locale()};
            std::locale::global(std::locale(std::locale::classic(), new GroupedNumbers));
            localized = abi::WriteModuleManifestV10(author);
        }
        { std::ofstream out(path); out << localized; Require(bool(out), "Write localized author output"); }
        const auto localizedManifest = service::LoadModuleManifest(path);
        if (!localizedManifest)
            std::cerr << "localized manifest rejected: " << localizedManifest.GetError().Code() << '\n';
        write(author);
        Require(localized == canonical && localizedManifest.IsSuccess(),
            "Valid manifest author output depends on the process numeric locale");
    }
    for (const auto* relative : {"modules/ordinary/ProjectManager/module.json",
        "tests/external/RealModules/core_modules/Foundation/module.json",
        "tests/external/RealModules/modules/Ecs/module.json", "tests/external/RealModules/modules/Gameplay/module.json",
        "tests/external/RealModules/modules/Fault/module.json", "tests/external/RealModules/launcher_modules/AppKitLauncher/module.json"}) {
        auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
        Success(service::LoadModuleManifest(root / relative));
    }
    {
        auto legacy = abi::WriteModuleManifestV10(author);
        const auto schema = legacy.find("\"schemaVersion\":10");
        Require(schema != std::string::npos, "Author omitted schema10");
        legacy.replace(schema, std::string("\"schemaVersion\":10").size(), "\"schemaVersion\":9");
        { std::ofstream out(path); out << legacy; }
        auto rejected = service::LoadModuleManifest(path);
        Require(!rejected && rejected.GetError().Code() == "module_manifest.schema_version_unsupported",
            "Schema9 retained a positive path");
        write(author);
    }
    Success(service::ValidateRuntimeDescriptorMatchesManifest(copy.Value(), manifest.Value()));
    Require(!manifest.Value().AsyncPresent && manifest.Value().Async.PackageRevision == 7,
        "Parser lost synchronous top-level identity");
    auto changed = d; changed.PackageRevision++;
    Require(!service::CopyRuntimeModuleDescriptor(changed,
        {exported.Protocols(), exported.ProtocolCount()}, nullptr), "Host trusted module declaration hash");
    auto wrongManifest = manifest.Value(); ++wrongManifest.Async.DeclarationHash;
    Require(!service::ValidateRuntimeDescriptorMatchesManifest(copy.Value(), wrongManifest), "Manifest/DSO mismatch accepted");
    auto invalid = d; invalid.ReservedManifestFingerprint = 1;
    Require(!service::CopyRuntimeModuleDescriptor(invalid,
        {exported.Protocols(), exported.ProtocolCount()}, nullptr), "Module-owned Manifest fingerprint accepted");

    // Unknown optional tuples are identities, not dereferenceable capabilities.
    std::array<TyeModuleProtocolEntryV1, 2> protocols{exported.Protocols()[0],
        TyeModuleProtocolEntryV1{sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_OPTIONAL,
            9, 17, 2, sizeof(TyeHostTableHeaderV1), sizeof(TyeHostTableHeaderV1),
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &zero}};
    std::uint64_t a{}, b{};
    std::array<std::uint32_t, 2> scratch{};
    Require(TyeComputeModuleDeclarationV2(&d, protocols.data(), protocols.size(), nullptr, scratch.data(), sizeof(scratch), &a), "Optional declaration hash failed");
    std::swap(protocols[0], protocols[1]);
    Require(TyeComputeModuleDeclarationV2(&d, protocols.data(), protocols.size(), nullptr, scratch.data(), sizeof(scratch), &b) && a == b,
        "Directory input order changed canonical declaration");
    protocols[0].Table = &d;
    Require(TyeComputeModuleDeclarationV2(&d, protocols.data(), protocols.size(), nullptr, scratch.data(), sizeof(scratch), &b) && a == b,
        "Optional table address entered declaration identity");
    ++protocols[0].ContractHash;
    Require(TyeComputeModuleDeclarationV2(&d, protocols.data(), protocols.size(), nullptr, scratch.data(), sizeof(scratch), &b) && a != b,
        "Optional tuple hash was omitted from declaration");
    auto optional = abi::MakeModuleManifestAuthorV10(d, protocols.data(), protocols.size(), nullptr, "module.dylib");
    write(optional); Success(service::LoadModuleManifest(path));
    optional.Protocols[0].Flags = TYE_PROTOCOL_REQUIRED;
    write(optional); Require(!service::LoadModuleManifest(path), "Unknown required Manifest protocol accepted");
}

void CheckSystemScopePlaceholder() {
    TyeObjectLifecycleV2 lifecycle{};
    lifecycle.StructSize = sizeof(lifecycle); lifecycle.InterfaceVersion = 2;
    lifecycle.ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH;
    lifecycle.Context = &lifecycle;
    lifecycle.Construct = [](void*, void*, std::uint64_t, const TyeAbiObjectHostContext*, TyeAbiModuleError*) { return 1u; };
    lifecycle.Destroy = [](void*, void*) {};
    lifecycle.Bind = [](void*, void*, const TyeAbiObjectHostContext*, TyeAbiModuleError*) { return 1u; };
    lifecycle.PrepareQuiesce = [](void*, void*, const TyeAbiObjectQuiesceContext*, TyeAbiModuleError*) { return 1u; };
    lifecycle.CommitQuiesce = lifecycle.AbortQuiesce = [](void*, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*) { return 1u; };
    lifecycle.Capture = [](void*, const void*, TyeAbiStateWriter*, TyeAbiModuleError*) { return 1u; };
    lifecycle.Restore = [](void*, void*, const TyeAbiStateReader*, TyeAbiModuleError*) { return 1u; };
    std::array<abi::SystemDescriptor, 1> systems{};
    systems[0].Type = MakeTypeId("test.scope.system"); systems[0].Name = {"ScopeSystem", 11};
    systems[0].Size = systems[0].Alignment = 8; systems[0].ContractHash = 1;
    systems[0].CAbiLifecycle = lifecycle;
    abi::RuntimeModuleDescriptor source{};
    source.StructSize = sizeof(source); source.Kind = abi::RuntimeModuleKind::Ordinary;
    source.ModuleId = {"test.scope", 10}; source.DisplayName = {"Scope", 5}; source.Version = {"1.0.0", 5};
    source.PackageRevision = 1; source.Systems = systems.data(); source.SystemCount = systems.size();
    source.Contracts = abi::MakeRuntimeContractSummary(std::array<abi::ControlDescriptor, 0>{}, systems,
        std::array<abi::HostPortDescriptor, 0>{}, std::array<abi::HostPortRequirementDescriptor, 0>{},
        std::array<abi::LauncherDescriptor, 0>{});
    abi::RuntimeModuleCExportState exported(source);
    const auto protocols = std::span(exported.Protocols(), exported.ProtocolCount());
    const TyeObjectPlanProtocolV1* plan = nullptr;
    for (const auto& protocol : protocols)
        if (protocol.InterfaceId == TYE_MODULE_PLAN_ID) plan = static_cast<const TyeObjectPlanProtocolV1*>(protocol.Table);
    Require(plan && exported.Descriptor().Systems[0].Scope == 0, "System author must emit the canonical placeholder");
    for (const std::uint8_t scope : {0, 1, 255, 0}) {
        auto metadata = exported.Descriptor(); auto system = metadata.Systems[0];
        system.Scope = scope; metadata.Systems = &system;
        std::size_t bytes = 0;
        Require(TyeModuleDeclarationScratchBytesV2(&metadata, protocols.size(), &bytes), "Scope canonical sizing");
        std::vector<std::uint32_t> scratch(bytes / sizeof(std::uint32_t));
        Require(TyeComputeModuleDeclarationV2(&metadata, protocols.data(), protocols.size(), plan->Declaration,
            scratch.data(), bytes, &metadata.DeclarationHash), "Scope canonical identity");
        metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(metadata.DeclarationHash);
        const auto copied = service::CopyRuntimeModuleDescriptor(metadata, protocols, plan);
        Require(scope == 0 ? bool(copied) && copied.Value().Systems.size() == 1 :
            !copied && copied.GetError().Code() == "runtime_module.invalid_c_system",
            "System.Scope must reject nonzero declarations even with a valid recomputed identity");
    }
}

void CheckManifestUnicodeEscapes() {
    const auto path = std::filesystem::temp_directory_path() /
        ("tye-manifest-unicode-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    struct FileOwner {
        std::filesystem::path Path;
        ~FileOwner() { std::error_code ignored; std::filesystem::remove(Path, ignored); }
    } cleanup{path};
    const auto write = [&](const std::string& json) {
        std::ofstream out(path); out << json;
        Require(bool(out), "Could not write Unicode manifest");
    };
    struct Scalar { const char* Utf8; const char* Escaped; };
    for (const auto& scalar : std::array<Scalar, 5>{{
            {"\xF0\x9F\x98\x80", R"(\ud83d\ude00)"},
            {"\xF0\x9F\x98\x80", R"(\uD83D\uDE00)"},
            {"\xF0\x90\x80\x80", R"(\ud800\udc00)"},
            {"\xF4\x8F\xBF\xBF", R"(\udbff\udfff)"},
            {"\xE4\xB8\xAD", R"(\u4e2d)"}}}) {
        const std::string name = std::string("Unicode ") + scalar.Utf8;
        abi::RuntimeModuleDescriptor source{};
        source.StructSize = sizeof(source);
        source.ModuleId = {"test.unicode", 12};
        source.DisplayName = {name.data(), static_cast<std::uint32_t>(name.size())};
        source.Version = {"1.0.0", 5}; source.PackageRevision = 1;
        abi::RuntimeModuleCExportState exported(source);
        const auto author = abi::MakeModuleManifestAuthorV10(exported.Descriptor(),
            exported.Protocols(), exported.ProtocolCount(), nullptr, "module.dylib");
        const auto json = abi::WriteModuleManifestV10(author);
        write(json);
        auto raw = service::LoadModuleManifest(path); Success(raw);
        const auto position = json.find(scalar.Utf8);
        Require(position != std::string::npos, "Author omitted the Unicode name");
        auto escaped = json;
        escaped.replace(position, std::char_traits<char>::length(scalar.Utf8), scalar.Escaped);
        write(escaped);
        auto decoded = service::LoadModuleManifest(path);
        if (!decoded) throw std::runtime_error(
            "Equivalent Unicode escape changed manifest identity: " + std::string(decoded.GetError().Code()));
        Require(decoded.Value().Name == name &&
                decoded.Value().Async.ManifestFingerprint == raw.Value().Async.ManifestFingerprint,
            "Equivalent Unicode escape changed decoded text or fingerprint");
        for (const auto* malformed : {R"(\ud800)", R"(\udc00)", R"(\ud800x)",
                R"(\ud800\u0041)", R"(\udc00\ud800)"}) {
            auto invalid = json;
            invalid.replace(position, std::char_traits<char>::length(scalar.Utf8), malformed);
            write(invalid);
            auto rejected = service::LoadModuleManifest(path);
            Require(!rejected && rejected.GetError().Code() == "module_manifest.json_parse_failed",
                "Malformed surrogate was not rejected by the manifest parser");
        }
    }
}

void CheckManifestNumberPrecision() {
    abi::RuntimeModuleDescriptor source{};
    source.StructSize = sizeof(source);
    source.ModuleId = {"test.numbers", 12};
    source.DisplayName = {"Numbers", 7};
    source.Version = {"1.0.0", 5}; source.PackageRevision = 1;
    abi::RuntimeModuleCExportState exported(source);
    const auto author = abi::MakeModuleManifestAuthorV10(exported.Descriptor(),
        exported.Protocols(), exported.ProtocolCount(), nullptr, "module.dylib");
    const auto json = abi::WriteModuleManifestV10(author);
    const auto path = std::filesystem::temp_directory_path() /
        ("tye-manifest-number-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    struct FileOwner {
        std::filesystem::path Path;
        ~FileOwner() { std::error_code ignored; std::filesystem::remove(Path, ignored); }
    } cleanup{path};
    const auto load = [&](const std::string& input) {
        { std::ofstream out(path); out << input;
          Require(bool(out), "Could not write numeric manifest"); }
        return service::LoadModuleManifest(path);
    };
    struct Form { const char* Field; const char* Value; const char* Error = nullptr; };
    for (const auto& form : std::array<Form, 6>{{
            {R"("schemaVersion":10)", R"("schemaVersion":10.0)"},
            {R"("schemaVersion":10)", R"("schemaVersion":1e1)"},
            {R"("schemaVersion":10)", R"("schemaVersion":100e-1)"},
            {R"("version":15)", R"("version":1.5e1)"},
            {R"("packageRevision":1)", R"("packageRevision":10e-1)"},
            {R"("packageRevision":1)", R"("packageRevision":1.0000000000000000)"}}}) {
        auto input = json;
        const auto position = input.find(form.Field);
        Require(position != std::string::npos, "Author omitted numeric test field");
        input.replace(position, std::char_traits<char>::length(form.Field), form.Value);
        Success(load(input));
    }
    for (const auto& form : std::array<Form, 3>{{
            {R"("schemaVersion":10)", R"("schemaVersion":10.0000000000000001)", "module_manifest.invalid_number"},
            {R"("version":15)", R"("version":15.0000000000000001)", "module_manifest.invalid_number"},
            {R"("packageRevision":1)", R"("packageRevision":1.0000000000000001)", "module_manifest.protocol_shape_invalid"}}}) {
        auto input = json;
        const auto position = input.find(form.Field);
        Require(position != std::string::npos, "Author omitted numeric test field");
        input.replace(position, std::char_traits<char>::length(form.Field), form.Value);
        auto rejected = load(input);
        if (rejected || rejected.GetError().Code() != form.Error)
            std::cerr << form.Field << " => " <<
                (rejected ? "accepted" : rejected.GetError().Code()) << '\n';
        Require(!rejected && rejected.GetError().Code() == form.Error,
            "Manifest integer admission rounded a non-integer input");
        Success(load(json));
    }
    for (const char invalidWhitespace : {'\v', '\f'}) {
        auto input = json;
        input.insert(input.begin(), invalidWhitespace);
        auto rejected = load(input);
        Require(!rejected && rejected.GetError().Code() == "module_manifest.json_parse_failed",
            "Manifest parser accepted whitespace outside JSON");
        Success(load(json));
    }
}

void CheckCapabilityMetadataBytes() {
    std::vector<std::byte> table(64 * 1024);
    const abi::CapabilityDescriptor capability{
        MakeTypeId("test.wide-capability"), {"Wide", 4}, 1,
        static_cast<std::uint32_t>(table.size()), 1, table.data()};
    abi::RuntimeModuleDescriptor source{};
    source.StructSize = sizeof(source);
    source.ModuleId = {"test.capbytes", 13};
    source.DisplayName = {"Capability bytes", 16};
    source.Version = {"1.0.0", 5}; source.PackageRevision = 1;
    source.Capabilities = &capability; source.CapabilityCount = 1;
    abi::RuntimeModuleCExportState exported(source);
    const auto& descriptor = exported.Descriptor();
    auto rejected = service::MeasureRuntimeModuleMetadata(descriptor, 16 * 1024, 100);
    Require(!rejected && rejected.GetError().Code() == "module.metadata_capacity",
        "Capability interface storage bypassed metadata byte admission");
    auto measured = service::MeasureRuntimeModuleMetadata(descriptor, 1024 * 1024, 100);
    Success(measured);
    Require(measured.Value() >= table.size(),
        "Metadata estimate omitted the copied capability interface");
    auto copied = service::CopyRuntimeModuleDescriptor(descriptor,
        {exported.Protocols(), exported.ProtocolCount()}, nullptr);
    Success(copied);
    Require(copied.Value().Capabilities.size() == 1 &&
            copied.Value().Capabilities[0].InterfaceStorage &&
            copied.Value().Capabilities[0].InterfaceStorage->size() == table.size(),
        "Admitted capability interface storage was not retained");
}

void CheckHostRequests() {
    // Finite multi-feature directory, deliberately reverse canonical order.
    std::vector<abi::HostRequest> rows;
    std::vector<std::string> optionalNames;
    for (unsigned f = 0; f < 16; ++f) {
        optionalNames.push_back("future-" + std::to_string(f));
        for (unsigned id = 1; id <= 32; ++id)
            rows.push_back({optionalNames.back(), TYE_PROTOCOL_OPTIONAL, 901, id, 19, 2, 48 + f, 902});
    }
    std::reverse(rows.begin(), rows.end());
    Require(abi::NormalizeHostRequests(rows, {}, optionalNames, true) &&
        std::is_sorted(rows.begin(), rows.end(), abi::HostRequestLess), "Multi-feature normalization failed");
    const auto stable = rows;
    Require(abi::NormalizeHostRequests(rows, {}, optionalNames, true) && rows == stable,
        "Normalization changed canonical order or unequal prefixes");
    for (unsigned variant = 0; variant < 6; ++variant) {
        auto changed = rows;
        if (variant == 0) ++changed.back().ContractHash;
        if (variant == 1) ++changed.back().InterfaceVersion;
        if (variant == 2) ++changed.back().Lifetime;
        if (variant == 3) changed.push_back(changed.back());
        if (variant == 4) changed.back().Feature = "undeclared";
        if (variant == 5) changed.back().Flags = TYE_PROTOCOL_REQUIRED;
        Require(!abi::NormalizeHostRequests(changed, {}, optionalNames, true), "Directory conflict accepted");
    }
    auto names = optionalNames; names.push_back("missing");
    Require(!abi::NormalizeHostRequests(rows, {}, names, true), "Missing feature requests accepted");
    Require(!abi::NormalizeHostRequests(rows, {optionalNames.front()}, optionalNames, true), "Feature overlap accepted");
    names = optionalNames; names.push_back(names.front());
    Require(abi::NormalizeHostRequests(rows, {}, names, true), "Repeated same-side feature changed meaning");
    ModuleDescriptorSnapshot many; many.Id = "test.many-unknown"; many.AsyncPresent = true;
    many.Async.OptionalFeatures = optionalNames; many.Async.HostRequests = stable; many.Async.SynchronousFallback = true;
    auto fallback = service::NegotiateAsyncCapability({}, optionalNames, true, 1, 4, 2, 4, 16384, 4096);
    Success(fallback); many.Async.Grant = fallback.Value();
    EventLog manyEvents; ModuleManager manyManager(manyEvents, nullptr, TestHostInterfaceSupport());
    auto manyModule = manyManager.RegisterModule(many.Id); Success(manyModule);
    Success(manyManager.InstallDescriptor(manyModule.Value(), many));
    const auto& manyGrant = manyManager.GetDescriptor(manyModule.Value())->Async.Grant;
    Require(manyGrant.GrantedFeatures == 0 && manyGrant.SynchronousFallbackSelected &&
        manyGrant.Selection && manyGrant.Selection->Contracts.empty(), "Unknown directory gained authority");
    abi::RuntimeModuleDescriptor source{}; source.StructSize = sizeof(source);
    source.ModuleId = {"test.requests", 13}; source.DisplayName = {"Requests", 8}; source.Version = {"1.0.0", 5};
    source.PackageRevision = 1; source.AsyncPresent = true; source.Async = abi::MakeDefaultAsyncCapability();
    const abi::StringView feature{"future-unknown", 14};
    source.Async.OptionalFeatures = &feature; source.Async.OptionalFeatureCount = 1;
    TyeHostRequestV1 request{sizeof(request), 1, TYE_HOST_REQUEST_HASH,
        {feature.Data, feature.Size}, TYE_PROTOCOL_OPTIONAL, 901, 17, 19, 2, 48, 902, 0};
    source.HostRequests = &request; source.HostRequestCount = 1;
    abi::RuntimeModuleCExportState exported(source);
    auto copy = service::CopyRuntimeModuleDescriptor(exported.Descriptor(),
        {exported.Protocols(), exported.ProtocolCount()}, nullptr); Success(copy);
    Require(copy.Value().Async.Grant.SynchronousFallbackSelected, "Unknown optional did not select fallback");
    const auto declaration = copy.Value().Async.DeclarationHash;
    const auto authored = abi::MakeModuleManifestAuthorV10(exported.Descriptor(), exported.Protocols(),
        exported.ProtocolCount(), nullptr, "module.dylib");
    const auto copiedAuthor = test::CopyManifestInput(authored);
    Require(copiedAuthor.HostRequests == authored.HostRequests &&
        abi::WriteModuleManifestV10(copiedAuthor) == abi::WriteModuleManifestV10(authored),
        "Fixture Manifest copy dropped Host request identity");
    // Two simulated Host knowledge sets. Neither may rewrite explicit input.
    for (bool currentKnowledge : {false, true}) {
        EventLog events; const std::vector<HostInterfaceContract> empty;
        ModuleManager manager(events, nullptr, currentKnowledge ? TestHostInterfaceSupport() : empty);
        auto module = manager.RegisterModule(source.ModuleId.Data); Success(module);
        Success(manager.InstallDescriptor(module.Value(), copy.Value()));
        const auto& loaded = *manager.GetDescriptor(module.Value());
        Require(loaded.Async.DeclarationHash == declaration && loaded.Async.Grant.GrantedFeatures == 0 &&
            loaded.Async.Grant.Selection && loaded.Async.Grant.Selection->Contracts.empty() &&
            loaded.Async.Grant.SelectionFingerprint, "Host knowledge changed declaration or granted unknown tuples");
    }
    source.Async.SynchronousFallback = 0;
    Require(!service::CopyRuntimeModuleDescriptor(source), "Unknown optional without fallback admitted");
    source.Async.OptionalFeatures = nullptr; source.Async.OptionalFeatureCount = 0;
    source.Async.RequiredFeatures = &feature; source.Async.RequiredFeatureCount = 1;
    request.Flags = TYE_PROTOCOL_REQUIRED;
    Require(!service::CopyRuntimeModuleDescriptor(source), "Unknown required declaration admitted");

    for (const std::string name : {"local-state", "structured-task", "access-grant"}) {
        ModuleDescriptorSnapshot input; input.Id = "test.requests"; input.AsyncPresent = true;
        input.Async.RequiredFeatures = {name};
        input.Async.HostRequests = TestDeclaredHostRequests({name}, {});
        auto negotiated = service::NegotiateAsyncCapability(input.Async.RequiredFeatures, {}, false, 1, 4, 2, 4, 16384, 4096);
        Success(negotiated); input.Async.Grant = negotiated.Value();
        auto budget = std::make_shared<int>(1); input.MetadataBudgetLifetime = budget;
        for (unsigned variant = 0; variant < 8; ++variant) {
            auto candidate = input;
            if (variant == 1) candidate.Async.HostRequests.pop_back();
            if (variant == 2) ++candidate.Async.HostRequests[0].InterfaceVersion;
            if (variant == 3) ++candidate.Async.HostRequests[0].ContractHash;
            if (variant == 4) candidate.Async.HostRequests[0].MinimumPrefixSize = sizeof(TyeHostTableHeaderV1);
            if (variant == 5) candidate.Async.HostRequests[0].Scope = 902;
            if (variant == 6) candidate.Async.HostRequests.push_back(candidate.Async.HostRequests[0]);
            if (variant == 7) candidate.AsyncPresent = false;
            EventLog events; ModuleManager manager(events, nullptr, TestHostInterfaceSupport());
            auto module = manager.RegisterModule(input.Id); Success(module);
            const auto revision = manager.CapabilityRevision();
            auto installed = manager.InstallDescriptor(module.Value(), candidate);
            if (variant) Require(!installed && !manager.GetDescriptor(module.Value()) &&
                manager.CapabilityRevision() == revision, "Malformed/unsupported request changed published state");
            else {
                Success(installed);
                const auto& grant = manager.GetDescriptor(module.Value())->Async.Grant;
                Require(grant.Selection && !grant.Selection->Contracts.empty() &&
                    grant.Selection->MetadataBudgetLifetime == budget &&
                    grant.SelectionFingerprint == grant.Selection->Fingerprint(), "Selection lacks authority or budget owner");
                AsyncRuntimeGrant runtime;
                runtime.Scope = MakeStaticAsyncScopeIdentity({{1, 1}, 1});
                runtime.Selection = grant.Selection; runtime.SelectionFingerprint = grant.SelectionFingerprint;
                runtime.DeclarationHash = declaration;
                const ModuleGenerationOwner owner{{1, 1}, 1};
                const auto before = ComputeAsyncRuntimePlanFingerprint(owner, runtime);
                auto different = std::make_shared<HostContractSelection>(*grant.Selection);
                different->Contracts[0].Actual.Size += sizeof(void*);
                runtime.Selection = different;
                Require(ComputeAsyncRuntimePlanFingerprint(owner, runtime) == 0, "Stale selection fingerprint accepted");
                runtime.SelectionFingerprint = different->Fingerprint();
                Require(ComputeAsyncRuntimePlanFingerprint(owner, runtime) != before && runtime.DeclarationHash == declaration,
                    "Selected contract failed to change final identity independently of declaration");
            }
        }
    }
    // Capacity rejection happens before traversing an over-limit array.
    auto oversized = exported.Descriptor(); oversized.HostRequestCount = 101;
    Require(!service::MeasureRuntimeModuleMetadata(oversized, 1024 * 1024, 100), "Request count bypassed budget");
    oversized.HostRequestCount = 1; oversized.HostRequests = nullptr;
    Require(!service::MeasureRuntimeModuleMetadata(oversized, 1024 * 1024, 100), "Null/count accepted");
    auto oldMetadata = exported.Descriptor(); oldMetadata.InterfaceVersion = 1;
    Require(!service::CopyRuntimeModuleDescriptor(oldMetadata,
        {exported.Protocols(), exported.ProtocolCount()}, nullptr), "Metadata1 retained a positive path");
}
void CheckPlanBudget() {
    auto policy = BudgetLedgerConfig::Defaults();
    policy.PlanSourceBytes = 1024; policy.PlanGenerationBytes = 1536; policy.PlanCandidateBytes = 2048;
    policy.PlanSourceRecords = 4; policy.PlanGenerationRecords = 6; policy.PlanCandidateRecords = 8;
    auto ledger = BudgetLedger::Create(policy); Success(ledger);
    const auto generation = [&] {
        auto state = std::make_shared<ModulePlanBudgetState>();
        state->Ledger = ledger.Value().get(); state->Policy = policy; return state;
    };
    auto old = generation();
    for (const auto revision : {1u, 3u}) {
        old->Policy.PlanPolicyRevision = revision;
        std::uint64_t legacy = 1469598103934665603ull;
        for (const std::uint64_t value : {std::uint64_t(revision), std::uint64_t(policy.PlanSourceRecords),
            std::uint64_t(policy.PlanGenerationRecords), std::uint64_t(policy.PlanCandidateRecords),
            policy.PlanSourceBytes, policy.PlanGenerationBytes, policy.PlanCandidateBytes})
            legacy = (legacy ^ value) * 1099511628211ull;
        Require(old->PolicyFingerprint() != legacy && old->Policy.PlanPolicyRevision == revision,
            "Configured policy revision masked Host estimate algorithm identity");
        RuntimePlanPublicationMetadata publication;
        RuntimePlanModulePin pin{}; pin.Owner = {{1, 1}, 1}; pin.PlanPolicyFingerprint = legacy;
        publication.ModulePins.push_back(pin);
        const auto before = MakePlanUnitFingerprint({}, {}, {}, {}, RuntimePlanValidationMode::Inherit, publication);
        publication.ModulePins[0].PlanPolicyFingerprint = old->PolicyFingerprint();
        Require(before != MakePlanUnitFingerprint({}, {}, {}, {}, RuntimePlanValidationMode::Inherit, publication),
            "Host estimate algorithm identity was lost in final candidate");
    }
    TyePlanDeclarationV1 requirement{}; requirement.MinSourceSnapshotBytes = 1025;
    Require(!old->Supports(requirement), "Unsupported Plan minimum accepted");
    requirement.MinSourceSnapshotBytes = 1024; Require(old->Supports(requirement), "Exact Plan minimum refused");
    const auto originalPolicy = old->PolicyFingerprint(); ++old->Policy.PlanPolicyRevision;
    Require(old->PolicyFingerprint() != originalPolicy, "Plan policy omitted from identity");
    {
        ModulePlanReservation first, second, refused;
        Success(first.Admit(old, 1024, 4)); Success(second.Admit(old, 512, 2));
        const auto before = ledger.Value()->Snapshot().Global.ChargedBytes;
        Require(!refused.Admit(old, 1, 1) && old->Bytes == 1536 && old->Records == 6 &&
            ledger.Value()->Snapshot().Global.ChargedBytes == before, "Rejected aggregate admission left state");
        auto candidate = generation();
        ModulePlanReservation overlap; Success(overlap.Admit(candidate, 1024, 4));
        Require(ledger.Value()->Snapshot().Global.ChargedBytes == before + 1024,
            "New generation borrowed future old-generation refund");
        Require(!refused.Admit(candidate, 1025, 1), "Source byte bound ignored");
    }
    Require(old->Bytes == 0 && old->Records == 0 && ledger.Value()->Snapshot().Global.ChargedBytes == 0 &&
        ledger.Value()->Snapshot().Global.ReservedBytes == 0, "Plan owner release did not refund aggregate and Host ledger");
}

void CheckLocationSourcePreflight() {
    abi::RuntimeModuleDescriptor input{};
    input.StructSize = sizeof(input); input.ModuleId = {"test.sources", 12};
    input.DisplayName = {"Sources", 7}; input.Version = {"1.0.0", 5}; input.PackageRevision = 1;
    abi::RuntimeModuleCExportState exported(input);
    auto metadata = exported.Descriptor();
    TyeObjectDescriptorV2 objects[3]{};
    objects[0].Type = 11; objects[0].PlanRole = TYE_PLAN_ROLE_PLAN;
    objects[1].Type = 12; objects[1].PlanRole = TYE_PLAN_ROLE_PLAN;
    objects[2].Type = 13; objects[2].PlanRole = TYE_PLAN_ROLE_NONE;
    metadata.Controls = objects; metadata.ControlCount = 3;
    static unsigned calls = 0;
    const auto get = +[](void*, std::uint32_t, std::uint64_t, void*,
        const TyeAbiHostExtensionRequest*, void*, std::uint32_t, TyeAbiModuleError*) -> std::uint32_t { ++calls; return 0; };
    TyeLocationSourceDeclarationV1 declaration{sizeof(declaration), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
        TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 256, 1024, 2, 8};
    TyeLocationSourceObjectV1 sources[2]{{TYE_PLAN_OBJECT_CONTROL, 0, 11}, {TYE_PLAN_OBJECT_CONTROL, 0, 12}};
    TyeLocationObjectRuleV1 rule{TYE_PLAN_OBJECT_CONTROL, 0, 11, 77};
    TyeLocationRequirementsV1 location{{sizeof(location), 1, TYE_LOCATION_REQUIREMENTS_ID,
        TYE_LOCATION_REQUIREMENTS_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, nullptr},
        &declaration, &rule, 1, 1, sources, 0, get};
    TyePlanDeclarationV1 oldDeclaration{sizeof(oldDeclaration), 1, TYE_PLAN_DECLARATION_HASH,
        1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 128, 512, 1, 4};
    TyeObjectPlanProtocolV1 old{{sizeof(old), 1, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
        TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, nullptr}, &oldDeclaration, get};
    TyeMetadataProtocolV2 metadataTable{{sizeof(metadataTable), TYE_MODULE_METADATA_VERSION,
        TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_PROTOCOL_LIFETIME_GENERATION, nullptr}, &metadata};
    TyeModuleProtocolEntryV1 entries[3]{
        {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH,
            TYE_MODULE_METADATA_VERSION, sizeof(metadataTable), sizeof(metadataTable), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
            TYE_PROTOCOL_LIFETIME_GENERATION, 0, &metadataTable},
        {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
            1, sizeof(old), sizeof(old), TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &old},
        {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
            1, sizeof(location), sizeof(location), TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &location}};
    TyeModuleRootV15 root{};
    root.StructSize = sizeof(root); root.AbiVersion = TYE_MODULE_ROOT_VERSION; root.ContractHash = TYE_MODULE_ROOT_HASH;
    root.Protocols = entries; root.ProtocolCount = 3;
    const ModuleGenerationOwner owner{{3, 4}, 7};
    auto config = BudgetLedgerConfig::Defaults();
    auto ledger = BudgetLedger::Create(config); Success(ledger);
    const auto identity = [&](const TyePlanDeclarationV1* plan) {
        location.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&location);
        std::size_t size = 0; Require(TyeModuleDeclarationScratchBytesV2(&metadata, root.ProtocolCount, &size), "Scratch bound");
        std::vector<std::uint32_t> scratch(size / 4);
        Require(TyeComputeModuleDeclarationV2(&metadata, entries, root.ProtocolCount, plan, scratch.data(), size,
            &metadata.DeclarationHash), "Canonical input");
        metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(metadata.DeclarationHash);
    };
    const auto reject = [&](const char* code) {
        const auto before = ledger.Value()->Snapshot().Global;
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner);
        Require(!proof && proof.GetError().Code() == code, code);
        const auto after = ledger.Value()->Snapshot().Global;
        Require(after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
            "Rejected preflight leaked charge or reservation");
    };
    const auto checkManifest = [&](bool mutate) {
        const auto author = abi::MakeModuleManifestAuthorV10(root, "module.dylib");
        const auto path = std::filesystem::temp_directory_path() /
            ("tye-location-manifest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
        struct Cleanup { std::filesystem::path Path; ~Cleanup() { std::error_code e; std::filesystem::remove(Path, e); } } cleanup{path};
        const auto parse = [&](auto input) {
            { std::ofstream out(path); out << abi::WriteModuleManifestV10(std::move(input)); Require(bool(out), "Write location manifest"); }
            return service::LoadModuleManifest(path);
        };
        auto loaded = parse(author); Success(loaded);
        auto base = service::CopyRuntimeModuleDescriptor(exported.Descriptor(),
            {exported.Protocols(), exported.ProtocolCount()}, nullptr); Success(base);
        auto snapshot = std::move(base).Value();
        snapshot.Protocols = author.Protocols; snapshot.PlanDeclaration = author.Plan; snapshot.Location = author.Location;
        snapshot.Async.DeclarationHash = author.Async.DeclarationHash;
        snapshot.Async.PlanInputFingerprint = author.Async.PlanInputFingerprint;
        for (const auto& o : author.Objects) {
            ControlDescriptorSnapshot value{}; value.Type = o.Id;
            value.Plan.Role = o.Role; value.Plan.Kind = o.Kind; value.Plan.ObjectId = o.Id;
            snapshot.Controls.push_back(value);
        }
        Success(service::ValidateRuntimeDescriptorMatchesManifest(snapshot, loaded.Value()));
        if (!mutate) return;
        Require(author.Location && author.Location->Source, "Mutation test requires Source");
        for (unsigned i = 0; i < 14; ++i) {
            auto changed = snapshot;
            auto& s = *changed.Location->Source;
            switch (i) {
                case 0: ++s.StructSize; break; case 1: ++s.Version; break;
                case 2: ++s.ContractHash; break; case 3: ++s.SourceInterfaceId; break;
                case 4: ++s.SourceContractHash; break; case 5: ++s.SourceVersion; break;
                case 6: ++s.SourceMinimumPrefixBytes; break; case 7: ++s.ViewContractHash; break;
                case 8: ++s.ViewVersion; break; case 9: ++s.ViewMinimumPrefixBytes; break;
                case 10: ++s.MinSourceSnapshotBytes; break; case 11: ++s.MinGenerationPlanBytes; break;
                case 12: ++s.MinSourceRecords; break; case 13: ++s.MinGenerationRecords; break;
            }
            // Equal claimed hashes cannot substitute for full tuple equality.
            const auto mismatch = service::ValidateRuntimeDescriptorMatchesManifest(changed, loaded.Value());
            Require(!mismatch && mismatch.GetError().Code() == "runtime_module.location_manifest_mismatch", "Full tuple comparison reduced to hash equality");
        }
        for (unsigned i = 0; i < 7; ++i) {
            auto changed = author;
            auto& l = *changed.Location;
            switch (i) {
                case 0: ++l.Source->MinSourceSnapshotBytes; break;
                case 1: ++l.Source->MinGenerationPlanBytes; break;
                case 2: ++l.Source->MinSourceRecords; break;
                case 3: ++l.Source->MinGenerationRecords; break;
                case 4: l.Objects[0].RoleId = UINT64_C(0xf123456789abcdef); break;
                case 5: l.SourceObjects.push_back({TYE_PLAN_OBJECT_CONTROL, 0, 12}); break;
                case 6: l.Objects.clear(); break;
            }
            l.Normalize(); l.DeclarationFingerprint = l.Fingerprint();
            auto manifest = parse(changed); Success(manifest); // valid, recomputed one-sided fingerprint
            const auto mismatch = service::ValidateRuntimeDescriptorMatchesManifest(snapshot, manifest.Value());
            Require(!mismatch && mismatch.GetError().Code() == "runtime_module.location_manifest_mismatch", "Valid one-sided change escaped comparison");
            auto changedSnapshot = snapshot; changedSnapshot.Location = changed.Location;
            const auto opposite = service::ValidateRuntimeDescriptorMatchesManifest(changedSnapshot, loaded.Value());
            Require(!opposite && opposite.GetError().Code() == "runtime_module.location_manifest_mismatch", "DSO-only change escaped comparison");
            RuntimePlanPublicationMetadata publication;
            RuntimePlanModulePin pin{}; pin.Owner = owner; pin.DeclarationHash = metadata.DeclarationHash;
            pin.PlacementFingerprint = author.Location->DeclarationFingerprint;
            publication.ModulePins.push_back(pin);
            const auto before = MakePlanUnitFingerprint({}, {}, {}, {}, RuntimePlanValidationMode::Inherit, publication);
            publication.ModulePins[0].PlacementFingerprint = changed.Location->DeclarationFingerprint;
            Require(before != MakePlanUnitFingerprint({}, {}, {}, {}, RuntimePlanValidationMode::Inherit, publication),
                "Final candidate omitted independent placement identity");
        }
        auto duplicate = author; duplicate.Location->SourceObjects.push_back(duplicate.Location->SourceObjects[0]);
        duplicate.Location->Normalize(); duplicate.Location->DeclarationFingerprint = duplicate.Location->Fingerprint();
        bool rejected = false;
        try { (void)abi::WriteModuleManifestV10(duplicate); } catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected, "Author silently deduplicated Source objects");
        auto missing = abi::WriteModuleManifestV10(author);
        const auto start = missing.find("\"location\":"); Require(start != std::string::npos, "Missing location field");
        missing.replace(start, 10, "\"unknownx\":");
        { std::ofstream out(path); out << missing; }
        Require(!service::LoadModuleManifest(path), "Missing/unknown location key accepted");
        auto duplicateJson = abi::WriteModuleManifestV10(author);
        const auto arrayStart = duplicateJson.find("\"sourceObjects\":[") + std::string("\"sourceObjects\":[").size();
        const auto objectEnd = duplicateJson.find('}', arrayStart);
        Require(objectEnd != std::string::npos, "Missing Source object record");
        duplicateJson.insert(objectEnd + 1, "," + duplicateJson.substr(arrayStart, objectEnd + 1 - arrayStart));
        { std::ofstream out(path); out << duplicateJson; }
        Require(!service::LoadModuleManifest(path), "Loader silently deduplicated Source objects");
        auto reordered = author; std::reverse(reordered.Objects.begin(), reordered.Objects.end());
        Require(abi::WriteModuleManifestV10(reordered) == abi::WriteModuleManifestV10(author), "Author normalization changed identity");
    };
    identity(&oldDeclaration);
    checkManifest(true);
    {
        const auto saved = location;
        location.Declaration = nullptr; location.GetSource = nullptr;
        location.SourceObjectCount = 0; location.SourceObjects = nullptr;
        rule.ObjectType = 13; identity(&oldDeclaration);
        checkManifest(false); // location lifecycle only, explicit source:null
        location = saved; rule.ObjectType = 11; identity(&oldDeclaration);
    }
    {
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
        Require(proof.Value().Owner == owner && proof.Value().Budget->Owner.Generation == 7 &&
            proof.Value().Budget->Owner.Primary == (std::uint64_t(4) << 32u | 3), "Generation owner lost");
        Require(proof.Value().GenerationFloorBytes == 1536 && proof.Value().GenerationFloorRecords == 12 &&
            proof.Value().Selections[0].Source == TYE_LOCATION_SOURCE_PLACEMENT1 &&
            proof.Value().Selections[1].Source == TYE_LOCATION_SOURCE_PLAN1 &&
            proof.Value().Selections[2].Source == TYE_LOCATION_SOURCE_NONE, "Mixed selection or aggregate floor");
        const auto graph = ledger.Value()->Snapshot().Subsystems[static_cast<std::size_t>(BudgetSubsystem::Graph)];
        Require(graph.ReservedBytes == 1536 && graph.ChargedBytes == 0,
            "Mixed floor not reserved exactly once before admission");
        rule.RoleId = 88;
        Require(proof.Value().Objects[0].RoleId == 77, "Proof borrowed author records");
        rule.RoleId = 77;
    }
    Require(ledger.Value()->Snapshot().Global.ChargedBytes == 0 && ledger.Value()->Snapshot().Global.ReservedBytes == 0,
        "Accepted proof abandonment leaked budget");
    const auto checkTransfer = [&] {
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
        const auto floor = proof.Value().GenerationFloorBytes;
        const auto floorId = proof.Value().GenerationFloorReservation.Id();
        Require(proof.Value().GenerationFloorReservation.Request().EstimateVersion == ModulePlanStorageEstimateVersion,
            "Floor estimate version came from configurable policy revision");
        const auto graph = [&] { return ledger.Value()->Snapshot().Subsystems[static_cast<std::size_t>(BudgetSubsystem::Graph)]; };
        const auto known = static_cast<std::size_t>(BudgetValueKind::Known);
        const auto estimated = static_cast<std::size_t>(BudgetValueKind::Estimated);
        Require(graph().Values[known].Bytes == floor && graph().Values[known].Sources == 1 &&
            graph().Values[estimated].Sources == 0, "Provisional floor classification changed");
        auto transferred = proof.Value().TransferGenerationBudget(); Success(transferred);
        auto budget = std::move(transferred).Value();
        Require(!proof.Value().Budget && !proof.Value().GenerationFloorReservation &&
            !proof.Value().TransferGenerationBudget(), "Preflight floor was not moved exactly once");
        Require(graph().ReservedBytes == 0 && graph().ChargedBytes == floor, "Floor transfer double reserved/charged");
        const auto checkEstimate = [&](std::uint64_t bytes) {
            const auto value = graph();
            Require(value.Values[known].Bytes == 0 && value.Values[known].Sources == 0 &&
                value.Values[estimated].Bytes == bytes && value.Values[estimated].Sources == 1,
                "Aggregate adaptation estimate was misreported as Known or duplicated");
        };
        checkEstimate(floor);
        auto a = std::make_unique<ModulePlanReservation>();
        Success(a->Admit(budget, floor, 1));
        Require(graph().ChargedBytes == floor, "First snapshot charged floor twice");
        auto b = std::make_unique<ModulePlanReservation>();
        Success(b->Admit(budget, 256, 2));
        Require(graph().ChargedBytes == floor + 256 && budget->Bytes == floor + 256 && budget->Records == 3,
            "Overlapping snapshots did not charge their actual combined storage");
        checkEstimate(floor + 256);
        ModulePlanReservation refused;
        Require(!refused.Admit(budget, budget->Policy.PlanSourceBytes + 1, 1) &&
            !refused.Admit(budget, 1, budget->Policy.PlanGenerationRecords + 1) &&
            graph().ChargedBytes == floor + 256 && budget->Bytes == floor + 256 && budget->Records == 3,
            "Rejected source changed existing snapshot budget");
        checkEstimate(floor + 256);
        a.reset();
        Require(graph().ChargedBytes == floor && budget->Bytes == 256 && budget->Records == 2,
            "Snapshot release did not restore generation floor");
        checkEstimate(floor);
        a = std::make_unique<ModulePlanReservation>();
        Success(a->Admit(budget, floor, 1));
        Require(graph().ChargedBytes == floor + 256, "Second capture ignored surviving source storage");
        // No hidden Reserve while transferring, growing, releasing or recapturing.
        auto next = ledger.Value()->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Known, 0, budget->Policy.PlanPolicyRevision, budget->Owner}); Success(next);
        Require(next.Value().Id() == floorId + 1, "Snapshot allocated a second floor reservation");
        Success(next.Value().Cancel());
        std::weak_ptr<ModulePlanBudgetState> weak = budget;
        budget.reset();
        a.reset(); Require(!weak.expired() && graph().ChargedBytes == floor, "Generation owner retired before surviving snapshot");
        b.reset(); Require(weak.expired() && graph().ChargedBytes == 0 && graph().ReservedBytes == 0,
            "Last snapshot/generation owner did not refund floor");
        Require(graph().Values[estimated].Bytes == 0 && graph().Values[estimated].Sources == 0,
            "Last owner leaked estimated source classification");
    };
    checkTransfer();
    {
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
        const auto before = ledger.Value()->Snapshot().Global;
        ++proof.Value().Budget->Owner.Generation;
        Require(!proof.Value().TransferGenerationBudget() && proof.Value().GenerationFloorReservation &&
            ledger.Value()->Snapshot().Global.ReservedBytes == before.ReservedBytes &&
            ledger.Value()->Snapshot().Global.ChargedBytes == before.ChargedBytes,
            "Wrong owner consumed provisional floor");
        --proof.Value().Budget->Owner.Generation;
        auto budget = proof.Value().Budget;
        { ModulePlanReservation started; Success(started.Admit(budget, 0, 0)); }
        Require(!proof.Value().TransferGenerationBudget() && proof.Value().GenerationFloorReservation,
            "Late adoption after snapshot start was allowed");
    }
    const auto canonical = metadata.DeclarationHash;
    const auto placement = location.DeclarationFingerprint;
    rule.RoleId = 88; reject("module.location_requirements_invalid");
    identity(&oldDeclaration);
    Require(metadata.DeclarationHash == canonical && location.DeclarationFingerprint != placement,
        "Placement changed canonicalV2 or failed to change its independent identity");
    rule.RoleId = 77; identity(&oldDeclaration);
    ++metadata.DeclarationHash; reject("module.declaration_identity_mismatch"); --metadata.DeclarationHash;
    entries[2].Flags = TYE_PROTOCOL_OPTIONAL; reject("module.location_requirements_invalid");
    entries[2].Flags = TYE_PROTOCOL_REQUIRED;
    {
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), {{3, 4}, 8}); Success(proof);
        Require(proof.Value().Owner.CodeGeneration == 8 && proof.Value().Budget->Owner.Generation == 8,
            "Preflight reused a previous generation budget owner");
    }
    Require(!service::PreflightModuleSources(root, *ledger.Value(), {}), "Invalid generation owner accepted");
    // Old-only, then new-only: no unused old Plan protocol or callback required.
    root.ProtocolCount = 2; identity(&oldDeclaration);
    checkManifest(false);
    checkTransfer();
    { auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
      Require(proof.Value().GenerationFloorBytes == 512 && !proof.Value().PlacementIdentity, "Old-only source"); }
    const auto oldEntry = entries[1]; entries[1] = entries[2]; location.SourceObjectCount = 2;
    identity(nullptr);
    checkManifest(false);
    checkTransfer();
    { auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
      Require(proof.Value().GenerationFloorBytes == 1024 && proof.Value().Selections[1].Source == TYE_LOCATION_SOURCE_PLACEMENT1,
          "New-only required an unused Plan"); }
    location.SourceObjectCount = 1; identity(nullptr); reject("module.source_selection_invalid");
    sources[0].ObjectKind = TYE_PLAN_OBJECT_SYSTEM; identity(nullptr); reject("module.location_requirements_invalid");
    sources[0].ObjectKind = TYE_PLAN_OBJECT_CONTROL; sources[0].ObjectType = 99;
    identity(nullptr); reject("module.location_requirements_invalid");
    sources[0].ObjectType = 11; location.SourceObjectCount = 2; sources[1].ObjectType = 11;
    identity(nullptr); reject("module.location_requirements_invalid");
    sources[1].ObjectType = 12; entries[1] = oldEntry; root.ProtocolCount = 3;
    location.SourceObjectCount = 1; declaration.MinGenerationPlanBytes = UINT64_MAX;
    identity(&oldDeclaration); reject("module.source_floor_invalid");
    declaration.MinGenerationPlanBytes = 1024; declaration.MinGenerationRecords = UINT32_MAX;
    identity(&oldDeclaration); reject("module.source_floor_invalid");
    declaration.MinGenerationRecords = 8; identity(&oldDeclaration);
    auto limited = config; limited.PlanSourceBytes = 1024; limited.PlanGenerationBytes = 1535;
    { auto budget = BudgetLedger::Create(limited); Success(budget);
      auto proof = service::PreflightModuleSources(root, *budget.Value(), owner);
      Require(!proof && proof.GetError().Code() == "module.plan_minimum_unsupported" &&
          budget.Value()->Snapshot().Global.ChargedBytes == 0 && budget.Value()->Snapshot().Global.ReservedBytes == 0,
          "Floor policy refusal leaked"); }
    limited = config; limited.Subsystems[static_cast<std::size_t>(BudgetSubsystem::Graph)] = {512, 1024, 1535};
    { auto budget = BudgetLedger::Create(limited); Success(budget);
      auto proof = service::PreflightModuleSources(root, *budget.Value(), owner);
      Require(!proof && budget.Value()->Snapshot().Global.ChargedBytes == 0 && budget.Value()->Snapshot().Global.ReservedBytes == 0,
          "Graph ledger refusal leaked"); }
    limited = config; limited.ModuleMetadataRecords = 1;
    { auto budget = BudgetLedger::Create(limited); Success(budget);
      auto proof = service::PreflightModuleSources(root, *budget.Value(), owner);
      Require(!proof && proof.GetError().Code() == "module.metadata_capacity" &&
          budget.Value()->Snapshot().Global.ReservedBytes == 0, "Metadata record bound or rollback failed"); }
    limited = config; limited.Subsystems[static_cast<std::size_t>(BudgetSubsystem::Graph)] = {1536, 1800, 2000};
    { auto budget = BudgetLedger::Create(limited); Success(budget);
      auto proof = service::PreflightModuleSources(root, *budget.Value(), owner); Success(proof);
      auto transferred = proof.Value().TransferGenerationBudget(); Success(transferred);
      auto state = std::move(transferred).Value();
      ModulePlanReservation first, refused;
      Success(first.Admit(state, 1536, 1));
      const auto before = budget.Value()->Snapshot().Global;
      Require(!refused.Admit(state, 300, 1) && state->Bytes == 1536 && state->Records == 1 &&
          budget.Value()->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
          budget.Value()->Snapshot().Global.ReservedBytes == before.ReservedBytes,
          "Aggregate Graph refusal corrupted existing source or floor"); }
    Require(calls == 0 && ledger.Value()->Snapshot().Global.ChargedBytes == 0 && ledger.Value()->Snapshot().Global.ReservedBytes == 0,
        "Preflight invoked Source or leaked budget");
    // A source-free preflight has no floor token; it does not grant a Source.
    root.ProtocolCount = 1;
    objects[0].PlanRole = objects[1].PlanRole = TYE_PLAN_ROLE_NONE;
    identity(nullptr);
    {
        auto proof = service::PreflightModuleSources(root, *ledger.Value(), owner); Success(proof);
        auto transferred = proof.Value().TransferGenerationBudget(); Success(transferred);
        ModulePlanReservation snapshot;
        Success(snapshot.Admit(transferred.Value(), 256, 1));
        Require(transferred.Value()->Bytes == 256, "Zero-floor old source could not reserve actual storage");
    }
    Require(ledger.Value()->Snapshot().Global.ChargedBytes == 0 && ledger.Value()->Snapshot().Global.ReservedBytes == 0,
        "Zero-floor source leaked budget");
}

void CheckSourceIdentity() {
    const ModuleGenerationOwner owner{{1, 1}, 1};
    SystemHost<SchedulerCommand> root("root", owner), left("left", owner), right("right", owner), leaf("leaf", owner);
    Success(left.Connect(root)); Success(right.Connect(root)); Success(leaf.Connect(left));
    SystemHostTopologyTransaction::SetSourcePlanFingerprint(left, 123);
    SystemHostTopologyTransaction::SetSourcePlanFingerprint(leaf, 456);
    Require(SystemHostTopologyTransaction::NextProjected(root, root) == &left &&
        SystemHostTopologyTransaction::NextProjected(root, left) == &leaf &&
        SystemHostTopologyTransaction::NextProjected(root, leaf) == &right &&
        SystemHostTopologyTransaction::NextProjected(root, right) == nullptr,
        "Candidate traversal lost a nested source or sibling");
    HostBuildContext context;
    auto erased = root.BuildErased(context); Success(erased);
    const auto* package = erased.Value().As<SchedulerCommand>();
    Require(package && package->SourcePlanInputs.size() == 2,
        "Snapshot source identity was lost during package translation");
    auto changed = *package;
    const auto before = MakePlanUnitFingerprint({}, {}, {}, changed);
    ++changed.SourcePlanInputs.front().second;
    Require(MakePlanUnitFingerprint({}, {}, {}, changed) != before,
        "Source snapshot change did not affect the final plan fingerprint");
    RuntimePlanModulePin first, second;
    second.PlanInputFingerprint = 1;
    Require(LessRuntimePlanModulePin(first, second) && !LessRuntimePlanModulePin(second, first),
        "Synchronous module identity omitted from canonical pin ordering");
}

template<class View, class Command>
void CheckOwnedCapture() {
    auto config = BudgetLedgerConfig::Defaults();
    auto ledger = BudgetLedger::Create(config); Success(ledger);
    auto budget = std::make_shared<ModulePlanBudgetState>();
    budget->Ledger = ledger.Value().get(); budget->Policy = config;
    budget->Owner = {MakeTypeId("tye.module.plan"), 12, 3};
    auto object = std::make_shared<int>(7); auto code = std::make_shared<int>(9);
    std::weak_ptr<int> weakObject = object, weakCode = code;
    char name[] = "source";
    TyePlanHostV1 host{}; host.LocalHost = 1; host.Name = {name, 6};
    TyePlanPointRefV1 refs[]{ {1, 7} };
    Command command{}; command.Name = {name, 6}; command.Identity = {1, 1, 1};
    command.Context = object.get(); command.Before = refs; command.BeforeCount = 1;
    command.After = refs; command.AfterCount = 1;
    if constexpr (requires { command.PlacementKind; }) {
        command.PlacementKind = TYE_LOCATION_NAMED; command.RoleId = 77;
    } else command.Affinity = TYE_ABI_EXECUTION_SCHEDULER_THREAD;
    TyePlanPointV1 point{}; point.Name = {name, 6}; point.Identity = refs[0];
    point.Before = refs; point.BeforeCount = 1; point.After = refs; point.AfterCount = 1;
    TyePlanTargetV1 target{}; target.Command = command.Identity;
    TyePlanTriggerV1 trigger{}; trigger.Targets = &target; trigger.TargetCount = 1;
    TyePlanExportV1 exported{}; exported.Name = {name, 6}; exported.Command = command.Identity;
    TyePlanDependencyV1 dependency{}; dependency.Command = command.Identity;
    View view{}; view.Revision = 43; view.Name = {name, 6}; view.Hosts = &host; view.HostCount = 1;
    view.Commands = &command; view.CommandCount = 1; view.Points = &point; view.PointCount = 1;
    view.Triggers = &trigger; view.TriggerCount = 1; view.Exports = &exported; view.ExportCount = 1;
    view.Dependencies = &dependency; view.DependencyCount = 1;
    char stableKey[] = "test.source.command";
    TyePlanCommandRegistrationV1 registration{
        sizeof(TyePlanCommandRegistrationV1), 1,
        TYE_PLAN_COMMAND_REGISTRATION_HASH, command.Identity,
        {stableKey, sizeof(stableKey) - 1}, 9,
        TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL};
    TyePlanCommandRegistryViewV1 registry{
        sizeof(TyePlanCommandRegistryViewV1), 1,
        TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH, &registration, 1, 0};
    auto captured = OwnedSourceSnapshot<View>::Copy(
        view, budget, object, code, &registry); Success(captured);
    {
        auto legacy = OwnedSourceSnapshot<View>::Copy(
            view, budget, object, code);
        Success(legacy);
        Require(!legacy.Value()->Registration(0).IsRegistered() &&
                    legacy.Value()->Registration(0).Required,
                "A pure C Plan without the optional registry lost its required fallback.");
    }
    const auto& copy = captured.Value()->Values();
    Require(copy.Hosts != &host && copy.Commands != &command && copy.Points != &point &&
        copy.Triggers != &trigger && copy.Exports != &exported && copy.Dependencies != &dependency,
        "Capture retained provider-owned top-level storage");
    name[0] = 'X'; stableKey[0] = 'X'; refs[0].Point = 88; target.Command.Slot = 33;
    Require(std::string_view(copy.Name.Data, copy.Name.Size) == "source" && copy.Revision == 43 &&
        copy.Commands[0].Before[0].Point == 7 && copy.Commands[0].After[0].Point == 7 &&
        copy.Points[0].Before[0].Point == 7 && copy.Points[0].After[0].Point == 7 &&
        copy.Triggers[0].Targets[0].Command.Slot == 1 && copy.Commands[0].Context == object.get(),
        "Capture lost nested storage or stable callback context");
    Require(captured.Value()->Registration(0).StableKey == "test.source.command" &&
            captured.Value()->Registration(0).HistoryNumber == 9 &&
            !captured.Value()->Registration(0).Required,
        "Capture retained a borrowed or incomplete Command registration.");
    if constexpr (requires { copy.Commands[0].PlacementKind; })
        Require(copy.Commands[0].PlacementKind == TYE_LOCATION_NAMED && copy.Commands[0].RoleId == 77,
            "Named placement was downgraded by capture");
    else Require(copy.Commands[0].Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD, "Old affinity changed in capture");
    auto missing = view; missing.Commands = nullptr;
    const auto charged = ledger.Value()->Snapshot().Global.ChargedBytes;
    auto wrong = registration;
    ++wrong.Identity.Slot;
    registry.Entries = &wrong;
    Require(!OwnedSourceSnapshot<View>::Copy(view, budget, object, code, &registry) &&
            ledger.Value()->Snapshot().Global.ChargedBytes == charged,
        "Misaligned Command registration changed the source budget.");
    registry.Entries = &registration;
    Require(!OwnedSourceSnapshot<View>::Copy(missing, budget, object, code) &&
        ledger.Value()->Snapshot().Global.ChargedBytes == charged, "Capture rejection changed a retained source budget");
    budget->Policy.PlanSourceBytes = 1;
    Require(!OwnedSourceSnapshot<View>::Copy(view, budget, object, code) &&
        ledger.Value()->Snapshot().Global.ChargedBytes == charged, "Capture ignored its preallocation bound");
    auto reservation = captured.Value()->Reservation();
    object.reset(); code.reset();
    Require(!weakObject.expired() && !weakCode.expired(), "Capture lost object or DSO owner");
    captured.Value().reset();
    Require(weakObject.expired() && weakCode.expired() && ledger.Value()->Snapshot().Global.ChargedBytes == charged,
        "Capture/storage reservation lifetime separation failed");
    reservation.reset();
    Require(ledger.Value()->Snapshot().Global.ChargedBytes == 0 && budget->Bytes == 0 && budget->Records == 0,
        "Final capture/adaptation owner leaked budget");
}
void CheckEmptySourceLifetime() {
    struct SourceHost final : SystemHost<SchedulerCommand> {
        using SystemHost<SchedulerCommand>::SystemHost;
        using SystemHost<SchedulerCommand>::BuildLocalErased;
    };
    for (bool local : {false, true}) {
        std::weak_ptr<const void> lifetime;
        ErasedCommandPackage retained;
        {
            SourceHost source("empty", ModuleGenerationOwner{{1, 1}, 1});
            auto owner = std::make_shared<int>(1);
            lifetime = owner;
            source.SetCodeLifetime(owner);
            SystemHostTopologyTransaction::SetSourcePlanFingerprint(source, 123);
            HostBuildContext context;
            auto built = local ? source.BuildLocalErased(context) : source.BuildErased(context);
            Success(built);
            retained = std::move(built).Value();
        }
        Require(!lifetime.expired(), "An empty source package lost its code/budget owner");
        retained = {};
        Require(lifetime.expired(), "An empty source package retained its owner after release");
    }
}
void CheckScopedHostTable() {
    CommandPackageBuilder<SchedulerCommand> builder(1000, 1);
    for (SystemHostId id = 128; id != 0; --id)
        Success(builder.AddHost({id, id == 1 ? 1000 : id - 1, "source", ExecutionAffinity::AnyWorker}));
    Success(builder.AddHost({1, 1000, "source", ExecutionAffinity::AnyWorker}));
    auto conflict = builder.AddHost({1, 1000, "source", ExecutionAffinity::SchedulerThread});
    Require(!conflict && conflict.GetError().Code() == "system_host.conflicting_host_identity", "Host index accepted conflicting metadata");
    auto package = std::move(builder).Finish();
    Require(package.Hosts.size() == 128 && package.Hosts.front().Host == 128 && package.Hosts.back().Host == 1,
        "Host index reordered source records or retained duplicates");
    CommandPackageBuilder<SchedulerCommand> merged(2000, 1);
    Success(merged.Merge(package)); Success(merged.Merge(package));
    Require(std::move(merged).Finish().Hosts.size() == 128, "Merged Host index lost idempotence");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--revision-fatal") {
        SystemHost<SchedulerCommand> host("fatal revision", ModuleGenerationOwner{{90, 1}, 1});
        Require(system_host_test::Access::SeedRevisions(host, UINT64_MAX), "Seed no-fail Host revision");
        host.SetCodeLifetime(std::make_shared<int>(1));
        return 1;
    }
    try { CheckRevisionExhaustion(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    try { CheckResourceLoaderWireHash(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    try { CheckSystemScopePlaceholder(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    try { Check(); CheckManifestUnicodeEscapes(); CheckManifestNumberPrecision(); CheckCapabilityMetadataBytes(); CheckHostRequests(); CheckPlanBudget(); CheckLocationSourcePreflight(); CheckSourceIdentity(); CheckEmptySourceLifetime(); CheckScopedHostTable();
        CheckOwnedCapture<TyePlanViewV1, TyePlanCommandV2>();
        CheckOwnedCapture<TyeLocationPlanViewV1, TyeLocationPlanCommandV2>(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

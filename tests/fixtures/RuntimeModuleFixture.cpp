#include <array>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string_view>
#include <thread>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include "tests/fixtures/RuntimeModuleFixtureApi.hpp"
#include "tests/fixtures/RuntimeGrantFixture.hpp"

#ifndef TYE_RUNTIME_FIXTURE_VALUE
#define TYE_RUNTIME_FIXTURE_VALUE 1
#endif

#ifndef TYE_RUNTIME_FIXTURE_ID
#define TYE_RUNTIME_FIXTURE_ID "test.runtime.fixture"
#endif

#define TYE_RUNTIME_FIXTURE_JOIN_IMPL(left, right) left##right
#define TYE_RUNTIME_FIXTURE_JOIN(left, right) \
    TYE_RUNTIME_FIXTURE_JOIN_IMPL(left, right)
#define TYE_RUNTIME_FIXTURE_API_NAME \
    TYE_RUNTIME_FIXTURE_JOIN(FixtureApi_, TYE_RUNTIME_MODULE_BUILD_ID)

namespace {

static_assert(sizeof(RuntimeModuleFixtureApi) == 8);
static_assert(alignof(RuntimeModuleFixtureApi) == 4);
static_assert(offsetof(RuntimeModuleFixtureApi, StructSize) == 0);
static_assert(offsetof(RuntimeModuleFixtureApi, Value) == 4);

const auto TYE_RUNTIME_FIXTURE_API_NAME =
    std::make_unique<RuntimeModuleFixtureApi>(RuntimeModuleFixtureApi{
        sizeof(RuntimeModuleFixtureApi),
        TYE_RUNTIME_FIXTURE_VALUE,
    });

struct RuntimeModuleFixtureControl final {
    std::int32_t Value = TYE_RUNTIME_FIXTURE_VALUE;
};

constexpr RuntimeModuleFixtureControlApi FixtureControlApi{
    .Read = [](const void* instance) noexcept {
        return static_cast<const RuntimeModuleFixtureControl*>(instance)->Value;
    },
};

constexpr std::array<tye::abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<tye::abi::StringView, 0> HostServices{};
constexpr std::array<tye::abi::DataTypeDescriptor, 0> DataTypes{};
#if defined(TYE_RUNTIME_FIXTURE_INVALID_CONSTRUCTION)
constexpr auto InvalidConstructionControl() noexcept {
    auto descriptor =
        tye::abi::MakeControlDescriptor<RuntimeModuleFixtureControl>(
            RuntimeModuleFixtureControlApi::TyeControlType,
            {"Malformed runtime fixture Control",
             sizeof("Malformed runtime fixture Control") - 1},
            RuntimeModuleFixtureControlApi::TyeContractHash);
    descriptor.Construction =
        static_cast<tye::abi::ObjectConstructionKind>(0xff);
    return descriptor;
}
constexpr std::array Controls{InvalidConstructionControl()};
#elif !defined(TYE_RUNTIME_FIXTURE_TYPED_CONTROL)
constexpr std::array<tye::abi::ControlDescriptor, 0> Controls{};
#else
constexpr std::array Controls{
    tye::abi::MakeTypedControlDescriptor<RuntimeModuleFixtureControl>(
        RuntimeModuleFixtureControlApi::TyeControlType,
        {"Runtime fixture Control", sizeof("Runtime fixture Control") - 1},
        tye::abi::ObjectScope::World,
        tye::abi::ControlAccessRead,
        RuntimeModuleFixtureControlApi::TyeInterfaceVersion,
        sizeof(RuntimeModuleFixtureControlApi),
        RuntimeModuleFixtureControlApi::TyeContractHash,
        &FixtureControlApi),
};
#endif
constexpr std::array<tye::abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<tye::abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
#if defined(TYE_RUNTIME_FIXTURE_GRANT)
const std::array Capabilities{tye::abi::CapabilityDescriptor{
    RuntimeGrantFixtureApi::TyeCapabilityId, {"Grant fixture", 13}, 1,
    sizeof(RuntimeGrantFixtureApi), RuntimeGrantFixtureApi::TyeCapabilityContractHash, &GrantFixtureApi}};
#elif defined(TYE_RUNTIME_FIXTURE_NO_CAPABILITY)
constexpr std::array<tye::abi::CapabilityDescriptor, 0> Capabilities{};
#else
const std::array Capabilities{
    tye::abi::CapabilityDescriptor{
        RuntimeModuleFixtureApi::TyeCapabilityId,
        {"Runtime fixture", sizeof("Runtime fixture") - 1},
        RuntimeModuleFixtureApi::TyeCapabilityVersion,
        sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash,
        TYE_RUNTIME_FIXTURE_API_NAME.get(),
    },
};
#endif

const auto BaseDescriptor = tye::abi::MakeRuntimeModuleDescriptor(
    tye::abi::RuntimeModuleKind::Ordinary,
    {TYE_RUNTIME_FIXTURE_ID, sizeof(TYE_RUNTIME_FIXTURE_ID) - 1},
    {"Runtime fixture", sizeof("Runtime fixture") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);

#if defined(TYE_RUNTIME_FIXTURE_GRANT)
const std::array GrantSystems{tye::abi::MakeHostInjectedSystemDescriptor<RuntimeGrantObject>(
    tye::MakeTypeId("test.runtime.grant.system"), {"Grant system", 12}, 0x928fad21ull)};
const std::array<tye::abi::StringView, 1> GrantFeatures{{{"access-grant", 12}}};
const auto GrantAsync = [] {
    auto value = tye::abi::MakeDefaultAsyncCapability();
    value.SynchronousFallback = 0; value.RequiredFeatures = GrantFeatures.data(); value.RequiredFeatureCount = 1;
    return value;
}();
const auto GrantRequests = tye::abi::AuthorHostRequests(GrantAsync);
const auto Descriptor = [] {
    auto value = BaseDescriptor;
    value.Systems = GrantSystems.data(); value.SystemCount = 1;
    value.Contracts = tye::abi::MakeRuntimeContractSummary(Controls, GrantSystems,
        std::array<tye::abi::HostPortDescriptor, 0>{}, std::array<tye::abi::HostPortRequirementDescriptor, 0>{}, Launchers);
    value.AsyncPresent = 1; value.Async = GrantAsync;
    value.HostRequests = GrantRequests.data(); value.HostRequestCount = GrantRequests.size();
    return value;
}();
#else
const auto& Descriptor = BaseDescriptor;
#endif

}  // namespace

#if defined(TYE_RUNTIME_FIXTURE_STATEFUL)
namespace {

struct RuntimeModuleFixtureInstance final {
    std::uint64_t Value = TYE_RUNTIME_FIXTURE_VALUE;
    TyeAbiResourceHostApi Resources{};
    std::array<TyeAbiHandle, 2> ResourceHandles{};
    std::size_t ResourceCount = 0;

    [[nodiscard]] bool InitializeResources(
        const TyeAbiModuleLoadHost* host) noexcept {
        if (std::getenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE") == nullptr) {
            return true;
        }
        if (host == nullptr || host->Resources.Allocate == nullptr ||
            host->Resources.Release == nullptr ||
            host->Resources.IsActive == nullptr) {
            return false;
        }
        Resources = host->Resources;
        for (auto& handle : ResourceHandles) {
            TyeAbiModuleError error{};
            if (Resources.Allocate(
                    Resources.Context, ResourceType, &handle, &error) == 0) {
                return false;
            }
            ++ResourceCount;
        }
        return true;
    }

    void DestroyResources() noexcept {
        if (ResourceCount == 0) return;
        TraceResource(
            Resources.IsActive(
                Resources.Context, ResourceType, ResourceHandles[0]) != 0
                ? 'Q'
                : 'q');

        TyeAbiModuleError error{};
        TyeAbiHandle unexpected{};
        const auto allocated = Resources.Allocate(
            Resources.Context, ResourceType, &unexpected, &error);
        TraceResource(
            allocated == 0 && HasErrorCode(error, "resource.host_cleanup_only")
                ? 'A'
                : 'a');
        if (allocated != 0) {
            static_cast<void>(Resources.Release(
                Resources.Context, ResourceType, unexpected, nullptr));
        }

        error = {};
        const auto retained = Resources.RetainForReload(
            Resources.Context, ResourceType, ResourceHandles[0], &error);
        TraceResource(
            retained == 0 && HasErrorCode(error, "resource.host_cleanup_only")
                ? 'T'
                : 't');

        error = {};
        const auto released = Resources.Release(
            Resources.Context, ResourceType, ResourceHandles[0], &error);
        TraceResource(released != 0 ? 'R' : 'r');
        TraceResource('D');
        ResourceCount = 0;
    }

    void AbortLoad() noexcept {
        while (ResourceCount != 0) {
            const auto handle = ResourceHandles[--ResourceCount];
            static_cast<void>(Resources.Release(Resources.Context, ResourceType, handle, nullptr));
        }
        TraceResource('F');
    }

    std::uint32_t CaptureState(
        tye::abi::StateWriter& writer,
        tye::abi::ModuleError*) const noexcept {
        Trace('C');
        Delay();
        const auto mode = ReadMode();
        if (mode == "oversized") {
            static const std::uint8_t byte = 0;
            static_cast<void>(writer.Write(
                writer.UserData,
                &byte,
                std::numeric_limits<std::uint64_t>::max()));
            return 1;
        }
        const auto accepted = writer.Write(
            writer.UserData, &Value, sizeof(Value));
        if (mode == "ignore_writer_failure") return 1;
        return accepted;
    }

    std::uint32_t RestoreState(
        const tye::abi::StateReader& reader,
        tye::abi::ModuleError*) noexcept {
        Trace('R');
        Delay();
        if (reader.Data == nullptr || reader.Size != sizeof(Value)) return 0;
        std::memcpy(&Value, reader.Data, sizeof(Value));
        return 1;
    }

private:
    static constexpr std::uint64_t ResourceType =
        0x728f3067f96b4c11ull;

    static bool HasErrorCode(
        const TyeAbiModuleError& error,
        const char* expected) noexcept {
        return std::strncmp(
                   error.Code, expected,
                   TYE_ABI_MODULE_ERROR_CODE_CAPACITY) == 0;
    }

    static void TraceResource(char event) noexcept {
        const auto* path = std::getenv("TYE_TEST_MODULE_RESOURCE_TRACE");
        if (path == nullptr) return;
        try {
            std::ofstream stream(path, std::ios::binary | std::ios::app);
            stream.put(event);
        } catch (...) {
        }
    }

    static std::string_view ReadMode() noexcept {
        const auto* mode = std::getenv("TYE_TEST_MODULE_STATE_MODE");
        return mode == nullptr ? std::string_view{} : std::string_view{mode};
    }

    static void Delay() noexcept {
        if (const auto* release = std::getenv("TYE_TEST_MODULE_STATE_RELEASE_FILE")) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!std::ifstream(release).good() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return;
        }
        const auto* text = std::getenv("TYE_TEST_MODULE_STATE_DELAY_MS");
        if (text == nullptr) return;
        const auto milliseconds = std::strtoul(text, nullptr, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    }

    static void Trace(char event) noexcept {
        const auto* path = std::getenv("TYE_TEST_MODULE_STATE_TRACE");
        if (path == nullptr) return;
        try {
            std::ofstream stream(path, std::ios::binary | std::ios::app);
            stream.put(event);
        } catch (...) {
        }
    }
};

}  // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const ::TyeModuleBootstrapV1* bootstrap,
    ::TyeModuleRootV15* outApi,
    std::uint32_t outBytes,
    ::TyeAbiModuleError* outError) {
    if (!TyeValidateModuleBootstrapV1(bootstrap, outApi, outBytes)) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, outError);
    if (!host) return 0;
    if (::tye::abi::ExportRuntimeModuleC(
            bootstrap,
            outApi,
            outBytes,
            outError,
            Descriptor,
            TYE_RUNTIME_MODULE_BUILD_ID) == 0) {
        return 0;
    }
    auto* instance = new (std::nothrow) RuntimeModuleFixtureInstance{};
    if (instance == nullptr) {
        *outApi = {};
        return 0;
    }
    outApi->Instance = instance;
    outApi->Destroy = [](void* value) noexcept {
        auto* instanceValue =
            static_cast<RuntimeModuleFixtureInstance*>(value);
        instanceValue->DestroyResources();
        delete instanceValue;
    };
    outApi->CaptureInstance = [](
        const void* value,
        TyeAbiStateWriter* writer,
        TyeAbiModuleError* error) noexcept {
        static_assert(sizeof(TyeAbiStateWriter) == sizeof(tye::abi::StateWriter));
        static_assert(sizeof(TyeAbiModuleError) == sizeof(tye::abi::ModuleError));
        return tye::abi::CaptureModuleInstanceState<RuntimeModuleFixtureInstance>(
            value,
            reinterpret_cast<tye::abi::StateWriter*>(writer),
            reinterpret_cast<tye::abi::ModuleError*>(error));
    };
    outApi->RestoreInstance = [](
        void* value,
        const TyeAbiStateReader* reader,
        TyeAbiModuleError* error) noexcept {
        static_assert(sizeof(TyeAbiStateReader) == sizeof(tye::abi::StateReader));
        static_assert(sizeof(TyeAbiModuleError) == sizeof(tye::abi::ModuleError));
        return tye::abi::RestoreModuleInstanceState<RuntimeModuleFixtureInstance>(
            value,
            reinterpret_cast<const tye::abi::StateReader*>(reader),
            reinterpret_cast<tye::abi::ModuleError*>(error));
    };
    if (!instance->InitializeResources(host) ||
        std::getenv("TYE_TEST_MODULE_RESOURCE_LOAD_FAIL") != nullptr) {
        instance->AbortLoad();
        delete instance;
        *outApi = {};
        return 0;
    }
    if (std::getenv("TYE_TEST_MODULE_DIRECTORY_FAIL") != nullptr) {
        outApi->Protocols = nullptr;
        outApi->ProtocolCount = 0;
    }
    return 1;
}
#else
TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* outApi,
    std::uint32_t outBytes, TyeAbiModuleError* error) {
    if (!TyeValidateModuleBootstrapV1(bootstrap, outApi, outBytes)) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host || !tye::abi::ExportRuntimeModuleC(bootstrap, outApi, outBytes, error,
            Descriptor, TYE_RUNTIME_MODULE_BUILD_ID)) return 0;
    // Dedicated opt-in preserves existing stateful-only lifecycle fixtures.
    // The Host owns this identity and releases it on candidate rollback/retirement.
    if (std::getenv("TYE_TEST_STATELESS_CANDIDATE_RESOURCE")) {
        TyeAbiHandle handle{};
        if (!host || !host->Resources.Allocate ||
            !host->Resources.Allocate(host->Resources.Context, 0x728f3067f96b4c11ull, &handle, error)) return 0;
    }
    return 1;
}
#endif

#undef TYE_RUNTIME_FIXTURE_API_NAME
#undef TYE_RUNTIME_FIXTURE_JOIN
#undef TYE_RUNTIME_FIXTURE_JOIN_IMPL

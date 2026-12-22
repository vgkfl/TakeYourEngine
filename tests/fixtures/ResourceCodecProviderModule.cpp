#include <cstdio>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <new>
#include <chrono>
#include <thread>
#include <stdexcept>
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Support/tye/resource/NativeResourceTypeToken.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include "FakeImportAuthor.generated.hpp"
#include "ResourceViewFixture.h"
#include "ResourceNativeOwnerFixture.h"

extern "C" std::uint32_t TYE_ABI_CALL ResourceCodecBaseLoad(
    const TyeModuleBootstrapV1*, TyeModuleRootV15*, std::uint32_t, TyeAbiModuleError*);
extern "C" std::uint32_t ResourceCodecRegisterFromC(const TyeAbiModuleLoadHost*,
    const TyeAbiResourceCodecRegistrationV1*, TyeAbiModuleError*);

namespace {
using namespace tye;
void Trace(char value) noexcept {
    const auto* path = std::getenv("TYE_TEST_CODEC_TRACE");
    if (path) if (auto* file = std::fopen(path, "ab")) { std::fputc(value, file); std::fclose(file); }
}
bool WaitViewBarrier(const char* releaseName, const char* enteredName) noexcept {
    const auto* release = std::getenv(releaseName);
    if (!release) return true;
    const auto* entered = std::getenv(enteredName);
    auto* marker = entered ? std::fopen(entered, "wb") : nullptr;
    if (!marker) return false;
    std::fputc('G', marker);
    std::fclose(marker); // Published at the actual callback boundary.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto* file = std::fopen(release, "rb")) { std::fclose(file); return true; }
        // Poll an actual handshake, never infer callback entry from elapsed time.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Trace('T');
    return false;
}
bool WaitAfterViewGuard() noexcept {
    return WaitViewBarrier("TYE_TEST_VIEW_EXPORT_RELEASE", "TYE_TEST_VIEW_EXPORT_ENTERED");
}
// Local fixture adapter counts successful Reader copies made by the actual
// generated owner codec, not unobserved process-wide memcpy/allocator traffic.
class ObservedData final : public IResourceData {
public:
    explicit ObservedData(const IResourceData& data) : Data(data) {}
    TypeId Type() const noexcept override { return Data.Type(); }
    ResourceSchemaView Schema() const noexcept override { return Data.Schema(); }
    std::size_t Size() const noexcept override { return Data.Size(); }
    std::size_t Alignment() const noexcept override { return Data.Alignment(); }
    std::uint32_t Serialize(const void* object, ResourceWriter& writer, ResourceModuleError* error) const noexcept override {
        return Data.Serialize(object, writer, error);
    }
    std::uint32_t Deserialize(ResourceReader& reader, ResourceObjectStorage storage, ResourceModuleError* error) const noexcept override {
        struct CountingReader final : ResourceReader {
            ResourceReader& Source;
            std::uint64_t Bytes = 0, Calls = 0;
            explicit CountingReader(ResourceReader& source) : Source(source) {}
            bool ReadBytes(void* target, std::size_t size) noexcept override {
                if (!Source.ReadBytes(target, size)) return false;
                Bytes += size; ++Calls; return true;
            }
            std::size_t Remaining() const noexcept override { return Source.Remaining(); }
            std::uint32_t SourceSchemaVersion() const noexcept override { return Source.SourceSchemaVersion(); }
        } observed(reader);
        const auto result = Data.Deserialize(observed, storage, error);
        ViewEvidence("owner-decode-copy", observed.Bytes, observed.Calls, result, 0);
        return result;
    }
    std::uint32_t CopyConstruct(const void* object, ResourceObjectStorage storage, ResourceModuleError* error) const noexcept override {
        return Data.CopyConstruct(object, storage, error);
    }
    std::uint32_t MoveConstruct(void* object, ResourceObjectStorage storage, ResourceModuleError* error) const noexcept override {
        return Data.MoveConstruct(object, storage, error);
    }
    void Destroy(void* object) const noexcept override { Data.Destroy(object); }
private:
    const IResourceData& Data;
};
void ObserveOwnerView(const TyeResourceViewExportV1& view) {
    ViewEvidence("owner-export", view.ArrayCount, 0, 0, 0);
    for (std::uint32_t i = 0; i < view.ArrayCount; ++i) {
        const auto& a = view.Arrays[i];
        ViewEvidence("owner-array", reinterpret_cast<std::uintptr_t>(a.Data), a.ExtentBytes, a.Count, a.StrideBytes);
    }
}
struct Provider final {
    struct ViewGuard {
        const fake_data::Mesh* Mesh;
        const void* Vertices;
        const void* Indices;
    };
    TyeResourceViewContractV1 ViewContract() {
        static_assert(sizeof(fake_data::Vertex) == sizeof(TestViewVertex));
        static_assert(alignof(fake_data::Vertex) == alignof(TestViewVertex));
        static_assert(offsetof(fake_data::Vertex, Z) == offsetof(TestViewVertex, Z));
        TyeResourceViewContractV1 view{};
        view.StructSize = sizeof(view); view.ArrayCount = 2;
        view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
        view.Arrays[0] = {1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)};
        view.Arrays[1] = {2, TEST_INDEX_FORMAT, sizeof(std::uint32_t), alignof(std::uint32_t)};
        view.Context = this;
        view.Export = [](void*, const void* object, TyeResourceViewExportV1* output, TyeResourceError*) -> std::uint32_t {
            Trace('E'); // Export entry is distinct from successful guard creation.
            if (const auto* fault = std::getenv("TYE_TEST_VIEW_EXPORT_FAULT");
                fault && std::string_view(fault) == "before_guard") return 0;
            const auto& mesh = *static_cast<const fake_data::Mesh*>(object);
            auto* guard = new (std::nothrow) ViewGuard{&mesh, mesh.Vertices.data(), mesh.Indices.data()};
            if (!guard) return 0;
            *output = {}; output->StructSize = sizeof(*output); output->ArrayCount = 2; output->Guard = guard;
            output->Arrays[0] = {{1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)},
                mesh.Vertices.empty() ? nullptr : mesh.Vertices.data(), mesh.Vertices.size() * sizeof(fake_data::Vertex),
                mesh.Vertices.size(), sizeof(fake_data::Vertex)};
            output->Arrays[1] = {{2, TEST_INDEX_FORMAT, sizeof(std::uint32_t), alignof(std::uint32_t)},
                mesh.Indices.empty() ? nullptr : mesh.Indices.data(), mesh.Indices.size() * sizeof(std::uint32_t),
                mesh.Indices.size(), sizeof(std::uint32_t)};
            ObserveOwnerView(*output);
            Trace('V');
            if (!WaitAfterViewGuard()) return 0;
            if (const auto* fault = std::getenv("TYE_TEST_VIEW_EXPORT_FAULT")) {
                if (std::string_view(fault) == "failure") return 0;
                if (std::string_view(fault) == "extent") output->Arrays[0].ExtentBytes = 0;
                if (std::string_view(fault) == "overflow") output->Arrays[0].Count = UINT64_MAX;
                if (std::string_view(fault) == "layout") output->Arrays[0].Layout.ElementFormat ^= 1;
            }
            return 1;
        };
        view.ReleaseGuard = [](void*, void* value) {
            (void)WaitViewBarrier("TYE_TEST_VIEW_RETURN_RELEASE", "TYE_TEST_VIEW_RETURN_ENTERED");
            auto* guard = static_cast<ViewGuard*>(value);
            // This provider has no out-of-band writers: all mutation uses the
            // Host's exclusive payload lease. That lock plus the payload pin
            // keeps both actual vector buffers stable for every guard.
            if (guard->Mesh->Vertices.data() != guard->Vertices || guard->Mesh->Indices.data() != guard->Indices) Trace('!');
            delete guard; Trace('v');
        };
        return view;
    }
    TyeResourceViewContractV1 ViewContractV2() {
        TyeResourceViewContractV1 view{};
        view.StructSize = sizeof(view); view.ArrayCount = 3;
        view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0};
        view.Arrays[0] = {1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)};
        view.Arrays[1] = {2, TEST_INDEX_FORMAT, sizeof(std::uint32_t), alignof(std::uint32_t)};
        view.Arrays[2] = {3, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)};
        view.Context = this;
        view.Export = [](void*, const void* object, TyeResourceViewExportV1* output, TyeResourceError*) -> std::uint32_t {
            Trace('E'); // Export entry is distinct from successful guard creation.
            if (const auto* fault = std::getenv("TYE_TEST_VIEW_EXPORT_FAULT");
                fault && std::string_view(fault) == "before_guard") return 0;
            const auto& mesh = *static_cast<const fake_data::Mesh*>(object);
            auto* guard = new (std::nothrow) ViewGuard{&mesh, mesh.Vertices.data(), mesh.Indices.data()};
            if (!guard) return 0;
            *output = {}; output->StructSize = sizeof(*output); output->ArrayCount = 3; output->Guard = guard;
            output->Arrays[0] = {{1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)},
                mesh.Vertices.empty() ? nullptr : mesh.Vertices.data(), mesh.Vertices.size() * sizeof(fake_data::Vertex),
                mesh.Vertices.size(), sizeof(fake_data::Vertex)};
            const auto indexCount = mesh.Indices.size() < 2 ? mesh.Indices.size() : 2;
            output->Arrays[1] = {{2, TEST_INDEX_FORMAT, sizeof(std::uint32_t), alignof(std::uint32_t)},
                indexCount ? mesh.Indices.data() : nullptr, mesh.Indices.size() * sizeof(std::uint32_t),
                indexCount, sizeof(std::uint32_t) * 2};
            output->Arrays[2] = {{3, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)},
                nullptr, 0, 0, sizeof(TestViewVertex)};
            ObserveOwnerView(*output);
            Trace('V');
            if (!WaitAfterViewGuard()) return 0;
            if (const auto* fault = std::getenv("TYE_TEST_VIEW_EXPORT_FAULT")) {
                if (std::string_view(fault) == "failure") return 0;
                if (std::string_view(fault) == "extent") output->Arrays[0].ExtentBytes = 0;
                if (std::string_view(fault) == "overflow") output->Arrays[0].Count = UINT64_MAX;
                if (std::string_view(fault) == "layout") output->Arrays[0].Layout.ElementFormat ^= 1;
            }
            return 1;
        };
        view.ReleaseGuard = [](void*, void* value) {
            (void)WaitViewBarrier("TYE_TEST_VIEW_RETURN_RELEASE", "TYE_TEST_VIEW_RETURN_ENTERED");
            auto* guard = static_cast<ViewGuard*>(value);
            if (guard->Mesh->Vertices.data() != guard->Vertices || guard->Mesh->Indices.data() != guard->Indices) Trace('!');
            delete guard; Trace('v');
        };
        return view;
    }
    generated_resource_data::tye_fake_primary_data::tye__fake_data__Mesh_ResourceData Data;
    ObservedData Observed{Data};
    resource_author::CatalogCodec Author{Observed, RuntimeTypeRequestOf<fake_data::Mesh>(), Data.Schema().Name};
    TyeResourceCodecV1 Underlying = Author.Api();
    TyeResourceCodecV1 Api = Underlying;
    Provider() {
        Api.Context = this;
        Api.Decode = [](void* context, TyeResourceBytes bytes, std::uint32_t version, void** object, TyeResourceError* error) {
            auto& self = *static_cast<Provider*>(context);
            Trace('D');
            ViewEvidence("owner-decode", bytes.Size, 0, 0, 0);
            if (std::getenv("TYE_TEST_CODEC_FAIL_DECODE")) {
                *object = nullptr;
                return 0u;
            }
            if (const auto* release = std::getenv("TYE_TEST_CODEC_RELEASE")) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (true) {
                    if (auto* file = std::fopen(release, "rb")) { std::fclose(file); break; }
                    if (std::chrono::steady_clock::now() >= until) { *object = nullptr; return 0u; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            auto result = self.Underlying.Decode(self.Underlying.Context, bytes, version, object, error);
            if (result && object != nullptr && *object != nullptr && std::getenv("TYE_TEST_VIEW_BAD_INDEX")) {
                auto* mesh = static_cast<fake_data::Mesh*>(*object);
                if (mesh->Indices.size() >= 3) mesh->Indices[0] = 4;
            }
            return result;
        };
        Api.Clone = [](void* context, const void* object, void** output, TyeResourceError* error) {
            ViewEvidence("owner-clone", 0, 0, 0, 0);
            auto& self = *static_cast<Provider*>(context);
            return self.Underlying.Clone(self.Underlying.Context, object, output, error);
        };
        Api.Encode = [](void* context, const void* object, const TyeResourceByteSinkV1* sink, TyeResourceError* error) {
            ViewEvidence("owner-encode", 0, 0, 0, 0);
            auto& self = *static_cast<Provider*>(context);
            return self.Underlying.Encode(self.Underlying.Context, object, sink, error);
        };
        Api.Destroy = [](void* context, void* object) {
            auto& self = *static_cast<Provider*>(context);
            self.Underlying.Destroy(self.Underlying.Context, object);
            Trace('R');
        };
    }
    ~Provider() { Trace('X'); }
};
}

TYE_ABI_EXTERN_C TYE_ABI_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* module,
    std::uint32_t outputBytes, TyeAbiModuleError* error) try {
    if (!ResourceCodecBaseLoad(bootstrap, module, outputBytes, error)) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host) { *module = {}; return 0; }
    // Root output is published only on success. Until then this module owns
    // all partial products, including the codec owner after registration.
    auto root = *module;
    *module = {};
    // The test's read-only manifest authoring call has no module owner.
    if (host->Owner.CodeGeneration == 0) { *module = root; return 1; }
    auto provider = std::unique_ptr<Provider>(new (std::nothrow) Provider);
    if (!provider) return 0;
    TyeAbiResourceCodecRegistrationV1 registration{};
    registration.StructSize = sizeof(registration);
    registration.CodecId = MakeTypeId("test.mesh.codec");
    registration.Representation = MakeTypeId("test.mesh.representation");
    registration.Recipe = MakeTypeId("test.mesh.recipe");
    registration.NativeType = resource_detail::NativeTypeToken<fake_data::Mesh>();
    registration.Codec = provider->Api;
    if (std::getenv("TYE_TEST_STABLE_VIEW")) {
        std::array contracts{provider->ViewContract(), provider->ViewContractV2()};
        TyeAbiResourceViewRegistrationV1 request{};
        request.StructSize = sizeof(request); request.ContractCount = std::getenv("TYE_TEST_VIEW_SHAPE") ? 2u : 1u;
        request.Codec = registration; request.Contracts = contracts.data();
        if (const auto* mode = std::getenv("TYE_TEST_VIEW_CONTRACT_MODE")) {
            const std::string_view choice(mode);
            if (choice == "missing") contracts[0].Key.ViewId ^= 1;
            if (choice == "hash") contracts[0].Key.LayoutHash ^= 1;
            if (choice == "layout") contracts[0].Arrays[0].ElementFormat ^= 1;
            if (choice == "duplicate") { request.ContractCount = 2; contracts[1] = contracts[0]; }
            if (choice == "additional") request.ContractCount = 2;
        }
        TyeAbiResourceViewProviderHostV1 api{};
        TyeAbiHostExtensionRequest query{};
        query.StructSize = sizeof(query); query.MinimumVersion = 1; query.MinimumStructSize = sizeof(api);
        query.InterfaceId = TYE_ABI_RESOURCE_VIEW_PROVIDER_ID; query.ContractHash = TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
        query.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        if (!host->Extensions.QueryExtension(host->Extensions.Context, &query, &api, sizeof(api), error) ||
            !api.Register(api.Context, &request, error)) return 0;
    } else if (!ResourceCodecRegisterFromC(host, &registration, error)) return 0;
    Trace('G');
    if (std::getenv("TYE_TEST_CODEC_FAIL_START")) return 0;
    root.Instance = provider.release();
    root.Destroy = [](void* value) { delete static_cast<Provider*>(value); };
    *module = root;
    return 1;
} catch (...) {
    if (error) {
        *error = {};
        std::snprintf(error->Code, sizeof(error->Code), "test.codec_allocation_failed");
    }
    return 0;
}

// Test-only metadata from this exact loaded codec image, not a Host type token.
TYE_ABI_EXTERN_C TYE_ABI_EXPORT const void* TYE_ABI_CALL TestResourceCodecNativeType() {
    return resource_detail::NativeTypeToken<fake_data::Mesh>();
}

namespace {
struct NativeBindings {
    ResourceReadOnlyLoadDeclaration<fake_data::Mesh> Shared;
    ResourcePreparedReadBinding<fake_data::Mesh> Read;
    ResourceLoadDeclaration<fake_data::Mesh> Independent;
    ResourcePreparedWriteBinding<fake_data::Mesh> Write;
    ResourcePreparedLease<const fake_data::Mesh> Escaped;
    TyeAbiOpaqueHandle RawAcquisition{};
    TyeAbiResourceNativeTokenV1 LastToken{};
    bool Mutated = false;
};

Result<TyeAbiResourceViewHostV1> QueryResourceView(const TyeAbiHostExtensionQueryApi& query) {
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request);
    request.MinimumVersion = TYE_ABI_RESOURCE_VIEW_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiResourceViewHostV1);
    request.Scope = query.Scope;
    request.InterfaceId = TYE_ABI_RESOURCE_VIEW_ID;
    request.ContractHash = TYE_ABI_RESOURCE_VIEW_HASH;
    TyeAbiResourceViewHostV1 api{};
    TyeAbiModuleError error{};
    if (!query.Context || !query.QueryExtension ||
        !query.QueryExtension(query.Context, &request, &api, sizeof(api), &error)) {
        const auto failure = detail::ResourceLoadError(error);
        return Result<TyeAbiResourceViewHostV1>::Failure(failure);
    }
    if (api.StructSize < sizeof(api) || api.InterfaceVersion != TYE_ABI_RESOURCE_VIEW_VERSION ||
        api.InterfaceId != request.InterfaceId || api.ContractHash != request.ContractHash ||
        api.Scope != query.Scope || api.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
        !api.Context || !api.Declare || !api.Borrow || !api.Query || !api.Release) {
        return Result<TyeAbiResourceViewHostV1>::Failure(
            "resource.view_contract_invalid", "The view capability is incomplete.");
    }
    return Result<TyeAbiResourceViewHostV1>::Success(api);
}
}
extern "C" void ResourceCodecDestroyNative(void* value) { delete static_cast<NativeBindings*>(value); }
extern "C" std::uint32_t ResourceCodecBindNative(void** output, const TyeAbiCommandBindHostApi* host,
    TyeAbiOpaqueHandle rawAcquisition, TyeAbiModuleError* error) try {
    delete static_cast<NativeBindings*>(*output); *output = nullptr;
    auto state = std::make_unique<NativeBindings>();
    state->RawAcquisition = rawAcquisition;
    auto native = detail::QueryResourceNative(host->Extensions);
    if (!native) return 0;
    TyeAbiResourceNativeRequestV1 raw{};
    raw.StructSize = sizeof(raw); raw.Acquisition = rawAcquisition;
    raw.StableType = StableTypeIdOf<fake_data::Mesh>(); raw.NativeType = resource_detail::NativeTypeToken<fake_data::Mesh>();
    raw.PayloadSize = sizeof(fake_data::Mesh); raw.PayloadAlignment = alignof(fake_data::Mesh);
    raw.Access = TYE_ABI_ACCESS_WRITE;
    if (std::getenv("TYE_TEST_NATIVE_OWNER")) {
        if (!native.Value().Declare(native.Value().Context, &raw, error)) return 0;
    } else {
        if (native.Value().Declare(native.Value().Context, &raw, error)) return 0;
        raw.Access = TYE_ABI_ACCESS_READ; raw.Reserved[0] = 1;
        if (native.Value().Declare(native.Value().Context, &raw, error)) return 0;
        raw.Reserved[0] = 0;
        if (!native.Value().Declare(native.Value().Context, &raw, error)) return 0;
        CommandBindContext context({}, {}, {}, {}, {}, false, host->Extensions);
        const auto* address = std::getenv("TYE_TEST_RESOURCE_LOAD_ADDRESS");
        auto shared = context.DeclareLoadToRead<fake_data::Mesh>(address);
        auto independent = context.DeclareLoad<fake_data::Mesh>(address);
        if (!shared || !independent) return 0;
        state->Shared = shared.Value(); state->Independent = independent.Value();
        auto read = context.Read(state->Shared); auto write = context.Write(state->Independent);
        if (!read || !write) return 0;
        state->Read = read.Value(); state->Write = write.Value();
    }
    *output = state.release();
    return 1;
} catch (...) { if (error) std::snprintf(error->Code, sizeof(error->Code), "test.native_bind_failed"); return 0; }
extern "C" std::uint32_t ResourceCodecRunNative(void* value, const TyeAbiCommandRunHostApi* host,
    TestNativeMutationResult* output) try {
    if (value == nullptr || host == nullptr || output == nullptr) return 0;
    *output = {};
    auto& state = *static_cast<NativeBindings*>(value);
    if (!std::getenv("TYE_TEST_NATIVE_OWNER")) {
        if (state.Escaped.Revision()) {
            bool rejected = false;
            try { static_cast<void>(state.Escaped.Get()); }
            catch (const std::logic_error&) { rejected = true; }
            if (!rejected) return 0;
        }
        auto context = abi::CAbiCommandContextAccess::Create(
            {host->Execution.CommandHost, host->Execution.CommandSlot, host->Execution.CommandGeneration}, {}, host->Execution);
        abi::CAbiCommandContextAccess::BindResourceLoads(context, host->Extensions);
        auto identity = context.Resolve(state.Shared);
        auto independent = context.Resolve(state.Independent);
        auto read = context.Read(state.Read); auto write = context.Write(state.Write);
        if (!identity || !independent || !read || !write ||
            (identity.Value().Index == independent.Value().Index && identity.Value().Generation == independent.Value().Generation)) return 0;
        auto& shared = read.Value().Get();
        auto& owned = write.Value().Get();
        if (&shared == &owned || shared.Vertices.empty() || shared.Indices.empty()) return 0;
        const auto original = shared.Vertices.front().X;
        owned.Vertices.front().X += 1.0f;
        if (shared.Vertices.front().X != original || read.Value().Revision() == 0) return 0;
        if (!write.Value().Release() || write.Value().Release()) return 0;
        TyeAbiModuleError legacyError{};
        TyeAbiResourceNativeViewV1 legacyRaw{}; legacyRaw.StructSize = sizeof(legacyRaw);
        auto legacyNative = detail::QueryResourceNative(host->Extensions);
        if (!legacyNative || (state.LastToken.Id && legacyNative.Value().Query(legacyNative.Value().Context, state.LastToken, &legacyRaw, &legacyError))) return 0;
        if (!legacyNative.Value().Borrow(legacyNative.Value().Context, state.RawAcquisition, &legacyRaw, &legacyError) ||
            legacyRaw.Payload != &shared || legacyRaw.PayloadRevision != read.Value().Revision()) return 0;
        if (!legacyNative.Value().Release(legacyNative.Value().Context, legacyRaw.Token, &legacyError) ||
            legacyNative.Value().Release(legacyNative.Value().Context, legacyRaw.Token, &legacyError) ||
            legacyNative.Value().Query(legacyNative.Value().Context, legacyRaw.Token, &legacyRaw, &legacyError)) return 0;
        legacyRaw.StructSize = sizeof(legacyRaw);
        if (!legacyNative.Value().Borrow(legacyNative.Value().Context, state.RawAcquisition, &legacyRaw, &legacyError)) return 0;
        state.LastToken = legacyRaw.Token;
        state.Escaped = std::move(read).Value();
        Trace('N');
        return 1;
    }
    auto views = QueryResourceView(host->Extensions);
    auto native = detail::QueryResourceNative(host->Extensions);
    if (!views || !native) return 0;
    auto& viewApi = views.Value();
    auto& nativeApi = native.Value();
    TyeAbiModuleError error{};
    TyeAbiResourceViewV1 first{}; first.StructSize = sizeof(first);
    TyeAbiResourceViewV1 second{}; second.StructSize = sizeof(second);
    bool firstBorrowed = false;
    bool secondBorrowed = false;
    const auto releaseViews = [&]() noexcept {
        if (secondBorrowed) {
            viewApi.Release(viewApi.Context, second.Token, &error);
            secondBorrowed = false;
        }
        if (firstBorrowed) {
            viewApi.Release(viewApi.Context, first.Token, &error);
            firstBorrowed = false;
        }
    };
    if (!viewApi.Borrow(viewApi.Context, state.RawAcquisition, &first, &error)) return 0;
    firstBorrowed = true;
    if (!viewApi.Borrow(viewApi.Context, state.RawAcquisition, &second, &error)) {
        releaseViews();
        return 0;
    }
    secondBorrowed = true;
    TyeAbiResourceNativeViewV1 rejected{}; rejected.StructSize = sizeof(rejected);
    if (nativeApi.Borrow(nativeApi.Context, state.RawAcquisition, &rejected, &error)) {
        nativeApi.Release(nativeApi.Context, rejected.Token, &error);
        releaseViews();
        return 0;
    }
    if (std::string_view(error.Code) != "resource.lease_busy") {
        releaseViews();
        return 0;
    }
    output->TwoReaderBusy = 1;
    if (!viewApi.Release(viewApi.Context, first.Token, &error)) {
        releaseViews();
        return 0;
    }
    firstBorrowed = false;
    rejected = {}; rejected.StructSize = sizeof(rejected); error = {};
    if (nativeApi.Borrow(nativeApi.Context, state.RawAcquisition, &rejected, &error)) {
        nativeApi.Release(nativeApi.Context, rejected.Token, &error);
        releaseViews();
        return 0;
    }
    if (std::string_view(error.Code) != "resource.lease_busy") {
        releaseViews();
        return 0;
    }
    output->OneReaderBusy = 1;
    if (!viewApi.Release(viewApi.Context, second.Token, &error)) return 0;
    secondBorrowed = false;
    TyeAbiResourceNativeViewV1 writer{}; writer.StructSize = sizeof(writer); error = {};
    if (!nativeApi.Borrow(nativeApi.Context, state.RawAcquisition, &writer, &error) ||
        writer.Payload == nullptr || writer.Access != TYE_ABI_ACCESS_WRITE ||
        writer.StableType != StableTypeIdOf<fake_data::Mesh>() ||
        writer.PayloadSize != sizeof(fake_data::Mesh) || writer.PayloadAlignment != alignof(fake_data::Mesh) ||
        writer.PayloadRevision == 0 || writer.Resource.Index == TYE_ABI_INVALID_INDEX || writer.Resource.Generation == 0) {
        if (writer.Token.Id) nativeApi.Release(nativeApi.Context, writer.Token, &error);
        return 0;
    }
    const auto beforeResourceIndex = writer.Resource.Index;
    const auto beforeResourceGeneration = writer.Resource.Generation;
    const auto beforeRevision = writer.PayloadRevision;
    auto* mesh = static_cast<fake_data::Mesh*>(const_cast<void*>(writer.Payload));
    if (mesh->Vertices.empty() || mesh->Indices.size() != 3) {
        nativeApi.Release(nativeApi.Context, writer.Token, &error);
        return 0;
    }
    const auto beforeVertexCount = mesh->Vertices.size();
    const auto beforeVertexCapacity = mesh->Vertices.capacity();
    const auto beforeVertexAddress = reinterpret_cast<std::uintptr_t>(mesh->Vertices.data());
    const auto beforeIndexCount = mesh->Indices.size();
    if (beforeRevision == std::numeric_limits<std::uint64_t>::max()) {
        nativeApi.Release(nativeApi.Context, writer.Token, &error);
        return 0;
    }
    const bool mutatedThisRun = !state.Mutated;
    if (mutatedThisRun) {
        if (beforeVertexCapacity == std::numeric_limits<std::size_t>::max() ||
            beforeVertexCount == std::numeric_limits<std::size_t>::max()) {
            nativeApi.Release(nativeApi.Context, writer.Token, &error);
            return 0;
        }
        const auto requestedCapacity = beforeVertexCapacity + 1;
        mesh->Vertices.reserve(requestedCapacity);
        if (mesh->Vertices.capacity() <= beforeVertexCapacity) {
            nativeApi.Release(nativeApi.Context, writer.Token, &error);
            return 0;
        }
        mesh->Vertices.resize(mesh->Vertices.size() + 1);
        mesh->Vertices.back() = {5.0f, 10.0f, 15.0f};
        std::vector<fake_data::Vertex> swappedVertices;
        swappedVertices.swap(mesh->Vertices);
        mesh->Vertices.swap(swappedVertices);
        auto savedIndices = mesh->Indices;
        mesh->Indices.clear();
        mesh->Indices.swap(savedIndices);
    }
    if (!nativeApi.Release(nativeApi.Context, writer.Token, &error)) return 0;
    TyeAbiResourceViewV1 changed{}; changed.StructSize = sizeof(changed); error = {};
    if (!viewApi.Borrow(viewApi.Context, state.RawAcquisition, &changed, &error)) return 0;
    bool changedBorrowed = true;
    const auto releaseChanged = [&]() noexcept {
        if (!changedBorrowed) return true;
        if (!viewApi.Release(viewApi.Context, changed.Token, &error)) return false;
        changedBorrowed = false;
        return true;
    };
    if (changed.StructSize < sizeof(changed) || !changed.Token.Id || !changed.Token.Provider ||
        changed.Resource.Index != beforeResourceIndex || changed.Resource.Generation != beforeResourceGeneration ||
        changed.StableType != StableTypeIdOf<fake_data::Mesh>() || changed.PayloadRevision != beforeRevision + 1 ||
        changed.ArrayCount < 2) {
        static_cast<void>(releaseChanged());
        return 0;
    }
    const auto& vertices = changed.Arrays[0];
    const auto& indices = changed.Arrays[1];
    const auto expectedVertexCount = beforeVertexCount + (mutatedThisRun ? 1u : 0u);
    const bool validVertexLayout = vertices.Data != nullptr &&
        vertices.Layout.ElementFormat == TEST_VERTEX_FORMAT &&
        vertices.Layout.ElementBytes == sizeof(TestViewVertex) &&
        vertices.Layout.Alignment == alignof(TestViewVertex) &&
        vertices.Count == expectedVertexCount && vertices.StrideBytes == sizeof(TestViewVertex) &&
        vertices.ExtentBytes >= (vertices.Count - 1u) * vertices.StrideBytes + vertices.Layout.ElementBytes;
    const bool validIndexLayout = indices.Data != nullptr &&
        indices.Layout.ElementFormat == TEST_INDEX_FORMAT &&
        indices.Layout.ElementBytes == sizeof(std::uint32_t) &&
        indices.Layout.Alignment == alignof(std::uint32_t) &&
        ((indices.Count == beforeIndexCount && indices.StrideBytes == sizeof(std::uint32_t)) ||
            (indices.Count == 2u && indices.StrideBytes == sizeof(std::uint32_t) * 2u)) &&
        indices.ExtentBytes >= (indices.Count - 1u) * indices.StrideBytes + indices.Layout.ElementBytes;
    bool indexContentValid = validIndexLayout;
    if (indexContentValid) {
        const auto* data = static_cast<const unsigned char*>(indices.Data);
        for (std::uint64_t i = 0; i < indices.Count; ++i) {
            const auto* value = reinterpret_cast<const std::uint32_t*>(data + i * indices.StrideBytes);
            const auto expected = indices.StrideBytes == sizeof(std::uint32_t) * 2u
                ? static_cast<std::uint32_t>(i * 2u) : static_cast<std::uint32_t>(i);
            if (*value != expected) {
                indexContentValid = false;
                break;
            }
        }
    }
    bool appendedVertexValid = !mutatedThisRun;
    if (mutatedThisRun && validVertexLayout) {
        const auto* data = static_cast<const unsigned char*>(vertices.Data);
        const auto* appended = reinterpret_cast<const TestViewVertex*>(
            data + (vertices.Count - 1u) * vertices.StrideBytes);
        appendedVertexValid = appended->X == 5.0f && appended->Y == 10.0f && appended->Z == 15.0f;
    }
    const auto changedVertexAddress = reinterpret_cast<std::uintptr_t>(vertices.Data);
    const bool addressValid = mutatedThisRun
        ? changedVertexAddress != beforeVertexAddress
        : changedVertexAddress == beforeVertexAddress;
    if (!validVertexLayout || !validIndexLayout || !indexContentValid || !appendedVertexValid || !addressValid) {
        static_cast<void>(releaseChanged());
        return 0;
    }
    output->Succeeded = 1;
    output->VertexCount = static_cast<std::uint32_t>(vertices.Count);
    output->IndexCount = static_cast<std::uint32_t>(beforeIndexCount);
    output->PayloadRevision = changed.PayloadRevision;
    output->PayloadAddress = static_cast<std::uint64_t>(changedVertexAddress);
    output->ResourceIndex = changed.Resource.Index;
    output->ResourceGeneration = changed.Resource.Generation;
    if (!releaseChanged()) return 0;
    state.Mutated = true;
    Trace('N');
    return output->VertexCount == expectedVertexCount && output->IndexCount == beforeIndexCount;
} catch (...) { return 0; }

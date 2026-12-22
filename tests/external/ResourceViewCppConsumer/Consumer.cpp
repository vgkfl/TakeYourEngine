#include <array>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <vector>
#include <chrono>
#include <thread>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include "../../fixtures/ResourceViewFixture.h"
#include "FakeImportAuthor.generated.hpp"
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>

namespace tye {
template<> struct ResourceViewElementTraits<TestViewVertex> {
    static constexpr auto ElementFormat = TEST_VERTEX_FORMAT;
};
template<> struct ResourceViewElementTraits<std::uint32_t> {
    static constexpr auto ElementFormat = TEST_INDEX_FORMAT;
};
}
namespace {
using namespace tye;
struct Mesh { static constexpr auto TyeStableTypeName = "tye.fake.mesh"; };
using NativeMesh = fake_data::Mesh;
static_assert(std::is_same_v<decltype(std::declval<ResourceLeaseBinding<const NativeMesh>>().GetHandle()), ReadOnlyHandle<NativeMesh>>);
static_assert(!std::is_constructible_v<ResourceLease<NativeMesh>, TyeBatchBorrow>);
struct NotACContract { float X, Y, Z; };
static_assert(!ResourceViewElement<NotACContract>);
static_assert(std::is_same_v<decltype(std::declval<ResourceViewLease<Mesh>&>().Identity()), Result<TyeAbiHandle>>);
static_assert(!std::is_copy_constructible_v<ResourceViewLease<Mesh>>);
static_assert(std::is_nothrow_move_constructible_v<ResourceViewLease<Mesh>>);
static_assert(std::is_nothrow_move_assignable_v<ResourceViewLease<Mesh>>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Resolve(
    std::declval<ResourceLoadDeclaration<Mesh>&>())), Result<Handle<Mesh>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Resolve(
    std::declval<ResourceReadOnlyLoadDeclaration<Mesh>&>())), Result<ReadOnlyHandle<Mesh>>>);

void Check(bool value, const char* message) { if (!value) throw std::runtime_error(std::string(message)); }
template<class T> T Take(Result<T> value) {
    if (!value) throw std::runtime_error(std::string(std::string(value.GetError().Code()) + ": " + std::string(value.GetError().Message())));
    return std::move(value).Value();
}

// Supplemental SDK refusal/cleanup checks. These valid, local C tables do not
// replace the real provider/Bind/Run/Finish proof below. In particular they can
// return a malformed descriptor that the real Host correctly never publishes.
struct SdkBoundaryHost {
    TestViewVertex Vertex{1, 2, 3};
    TyeAbiResourceViewV1 View{};
    unsigned Releases = 0, Queries = 0, OldContextCalls = 0;
    bool Live = true, FailRelease = false;
    SdkBoundaryHost() {
        View.StructSize = sizeof(View); View.ArrayCount = 1; View.Token = {1, 2};
        View.Resource = {3, 4}; View.StableType = StableTypeIdOf<Mesh>(); View.PayloadRevision = 1;
        View.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0};
        View.Arrays[0] = {{1, TEST_VERTEX_FORMAT, sizeof(Vertex), alignof(TestViewVertex)},
            &Vertex, sizeof(Vertex), 1, sizeof(Vertex)};
    }
    TyeAbiHostExtensionQueryApi Extensions() {
        TyeAbiHostExtensionQueryApi query{};
        query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN; query.Context = this;
        query.QueryExtension = [](void* pointer, const TyeAbiHostExtensionRequest* request,
            void* output, std::uint32_t capacity, TyeAbiModuleError*) -> std::uint32_t {
            auto& host = *static_cast<SdkBoundaryHost*>(pointer);
            if (!host.Live) ++host.OldContextCalls;
            if (request->InterfaceId != TYE_ABI_RESOURCE_VIEW_ID || capacity < sizeof(TyeAbiResourceViewHostV1)) return 0;
            TyeAbiResourceViewHostV1 api{};
            api.StructSize = sizeof(api); api.InterfaceVersion = TYE_ABI_RESOURCE_VIEW_VERSION;
            api.InterfaceId = TYE_ABI_RESOURCE_VIEW_ID; api.ContractHash = TYE_ABI_RESOURCE_VIEW_HASH;
            api.Scope = request->Scope; api.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK; api.Context = pointer;
            api.Declare = [](void*, const TyeAbiResourceViewRequestV1*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
            api.Borrow = [](void* p, TyeAbiOpaqueHandle, TyeAbiResourceViewV1* v, TyeAbiModuleError*) -> std::uint32_t {
                auto& h = *static_cast<SdkBoundaryHost*>(p); if (!h.Live) ++h.OldContextCalls; *v = h.View; return 1;
            };
            api.Query = [](void* p, TyeAbiResourceViewTokenV1, TyeAbiResourceViewV1* v, TyeAbiModuleError*) -> std::uint32_t {
                auto& h = *static_cast<SdkBoundaryHost*>(p); if (!h.Live) ++h.OldContextCalls; ++h.Queries; *v = h.View; return 1;
            };
            api.Release = [](void* p, TyeAbiResourceViewTokenV1, TyeAbiModuleError*) -> std::uint32_t {
                auto& h = *static_cast<SdkBoundaryHost*>(p); if (!h.Live) ++h.OldContextCalls; ++h.Releases;
                return h.FailRelease ? 0 : 1;
            };
            std::memcpy(output, &api, sizeof(api)); return 1;
        };
        return query;
    }
};
void CheckSdkBoundaries(const ResourcePreparedViewBinding<Mesh>& binding) {
    for (unsigned fault = 0; fault < 13; ++fault) {
        SdkBoundaryHost host;
        switch (fault) {
            case 0: host.View.Reserved[0] = 1; break;
            case 1: host.View.Key.Reserved = 1; break;
            case 2: host.View.StableType ^= 1; break;
            case 3: host.View.Key.LayoutHash ^= 1; break;
            case 4: host.View.PayloadRevision = 0; break;
            case 5: host.View.Resource.Generation = 0; break;
            case 6: host.View.Token.Id = 0; break;
            case 7: host.View.ArrayCount = TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS + 1; break;
            case 8: host.View.Arrays[0].ExtentBytes = 0; break;
            case 9: host.View.Arrays[0].StrideBytes = 0; break;
            case 10: host.View.Arrays[0].Count = UINT64_MAX; break;
            case 11: host.View.Arrays[0].Layout.Alignment = 3; break;
            case 12: host.View.ArrayCount = 2; host.View.Arrays[1] = host.View.Arrays[0]; break;
        }
        {
            auto context = abi::CAbiCommandContextAccess::Create({1, 1, 1}, {}, {});
            abi::CAbiCommandContextAccess::BindResourceLoads(context, host.Extensions());
            Check(!context.BorrowView(binding) && host.Releases == 1, "SDK refused descriptor did not return borrow exactly once");
        }
        Check(host.Releases == 1, "SDK refused descriptor was released twice");
    }
    SdkBoundaryHost host;
    ResourceViewLease<Mesh> escaped;
    ResourceViewArrayReader<TestViewVertex> reader;
    {
        auto context = abi::CAbiCommandContextAccess::Create({1, 1, 1}, {}, {});
        abi::CAbiCommandContextAccess::BindResourceLoads(context, host.Extensions());
        {
            auto lease = Take(context.BorrowView(binding));
            reader = Take(lease.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
            Check(bool(reader.Read(0)) && bool(reader.Count()) && host.Queries == 0, "hot reader queried Host");
            std::array<TestViewVertex, 1> copy{};
            Check(bool(reader.CopyTo(copy)) && copy[0].X == 1 && copy[0].Y == 2 && copy[0].Z == 3 && host.Queries == 0,
                "contiguous batch copy differed or queried Host");
            const auto original = copy[0];
            Check(!reader.CopyTo(copy, UINT64_MAX) && copy[0].X == original.X,
                "refused batch modified destination");
            std::array<std::byte, sizeof(TestViewVertex) - 1> incomplete{};
            Check(!reader.CopyBytesTo(incomplete), "partial C element copy was accepted");
            Check(!reader.CopyTo(std::span<TestViewVertex>(&host.Vertex, 1)), "batch copy accepted overlapping payload storage");
            Check(bool(lease.Validate()) && host.Queries == 1, "explicit Validate omitted Host Query");
            host.FailRelease = true;
            Check(!lease.Release() && !reader.Read(0) && !reader.Count() && !lease.Identity() && !lease.Revision(),
                "failed Release restored readability");
            Check(!reader.CopyTo(copy) && copy[0].X == original.X, "failed Release left batch readable");
            Check(!lease.Release() && host.Releases == 1, "failed Release retried token");
        }
        Check(host.Releases == 1, "destructor retried failed Release");
        host.FailRelease = false;
        escaped = Take(context.BorrowView(binding));
        reader = Take(escaped.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
    }
    host.Live = false; // Storage is still valid; count forbidden old-Context calls.
    Check(!reader.Count() && !reader.Read(0) && !escaped.Identity() && !escaped.Revision() &&
        !escaped.Validate() && !escaped.Release(), "callback marker failed to expire");
    std::array<TestViewVertex, 1> expiredCopy{{{7, 8, 9}}};
    Check(!reader.CopyTo(expiredCopy) && expiredCopy[0].X == 7, "expired batch modified destination");
    escaped = {};
    Check(host.OldContextCalls == 0 && host.Releases == 1, "expired wrapper invoked old Context");
}
static TYE_VIEW_BENCH_NOINLINE double ViewBenchSdk(const ResourceViewArrayReader<TestViewVertex>& reader) {
    ViewBenchFence(&reader);
    double sum = 0;
    for (std::uint64_t i = 0, n = Take(reader.Count()); i < n; ++i) {
        const auto v = Take(reader.Read(i)); sum += v.X + v.Y + v.Z;
    }
    return sum;
}
struct ViewCommand {
    explicit ViewCommand(WorldHandle world = {}) : World(world) {}
    WorldHandle World;
    ResourceReadOnlyLoadDeclaration<Mesh> Shared;
    ResourceLoadDeclaration<Mesh> Independent;
    ResourcePreparedViewBinding<Mesh> SharedView, IndependentView;
    ResourceViewLease<Mesh> Escaped;
    ResourceViewArrayReader<TestViewVertex> EscapedReader;
    unsigned Runs = 0;

    Result<void> Bind(CommandBindContext& context) {
        Shared = Take(context.DeclareLoadToRead<Mesh>("shared.fbx"));
        Independent = Take(context.DeclareLoad<Mesh>("shared.fbx"));
        const TyeResourceViewKeyV1 key{TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0};
        SharedView = Take(context.DeclareView(Shared, key));
        IndependentView = Take(context.DeclareView(Independent, key));
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        if (std::getenv("TYE_TEST_VIEW_BENCHMARK")) return Benchmark(context);
        if (!Runs && !std::getenv("TYE_TEST_VIEW_COLD") && !std::getenv("TYE_TEST_VIEW_EVIDENCE")) CheckSdkBoundaries(SharedView);
        if (Runs) {
            Check(!EscapedReader.Count() && !EscapedReader.Read(0), "reader escaped callback remained usable");
            Check(!Escaped.Identity() && !Escaped.Revision() && !Escaped.Validate() && !Escaped.Release(),
                "escaped lease touched an expired callback");
            Escaped = {}; // Must not call the previous Host Context.
        }
        ViewEvidence("consumer-borrow-begin", 0, 0, 0, 0);
        auto firstResult = context.BorrowView(SharedView);
        if (!firstResult) return CommandResult::Failure(Severity::RecoverableError, firstResult.GetError());
        auto first = std::move(firstResult).Value();
        Check(bool(first.Validate()), "active Validate failed");
        const auto shared = Take(context.Resolve(Shared));
        const auto id = Take(first.Identity());
        Check(id.Index == shared.Index && id.Generation == shared.Generation && Take(first.Revision()) != 0,
            "readonly declaration identity differs from view snapshot");
        auto vertices = Take(first.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
        auto indices = Take(first.Array<std::uint32_t>(2, TEST_INDEX_FORMAT));
        auto empty = Take(first.Array<TestViewVertex>(3, TEST_VERTEX_FORMAT));
        const auto expectedCount = std::getenv("TYE_TEST_VIEW_ELEMENTS") ? std::strtoull(std::getenv("TYE_TEST_VIEW_ELEMENTS"), nullptr, 10) : 5;
        Check(Take(vertices.Count()) == expectedCount && Take(indices.Count()) == 2 && Take(empty.Count()) == 0 && !empty.Read(0),
            "multi-array/empty shape mismatch");
        Check(!first.Array<TestViewVertex>(99, TEST_VERTEX_FORMAT) &&
            !first.Array<TestViewVertex>(1, TEST_INDEX_FORMAT) &&
            !first.Array<std::uint32_t>(1, TEST_INDEX_FORMAT), "format/array rejection missing");
        Check(!vertices.Read(expectedCount) && !vertices.Read(UINT64_MAX), "range rejection missing");
        std::vector<TestViewVertex> packed(expectedCount);
        Check(bool(vertices.CopyTo(packed)), "strided batch copy failed");
        for (std::size_t i = 0; i < packed.size(); ++i)
            Check(packed[i].X == Take(vertices.Read(i)).X && packed[i].Y == Take(vertices.Read(i)).Y &&
                packed[i].Z == Take(vertices.Read(i)).Z, "strided batch packed the wrong element");
        std::array<TestViewVertex, 1> range{};
        if (expectedCount) {
            Check(bool(vertices.CopyTo(range, expectedCount - 1)) && range[0].X == packed.back().X,
                "partial batch used the wrong offset");
            range[0] = {7, 8, 9};
            Check(!vertices.CopyTo(range, expectedCount) && range[0].X == 7,
                "out-of-range batch modified destination");
        }
        Check(bool(empty.CopyTo(std::span<TestViewVertex>{})) && !empty.CopyTo(range),
            "empty batch range semantics differed");
        Check(bool(vertices.CopyTo(std::span<TestViewVertex>{}, expectedCount)) &&
            !vertices.CopyTo(std::span<TestViewVertex>{}, UINT64_MAX), "empty end/overflow batch range differed");
        double sum = 0;
        ViewEvidence("loop-begin", expectedCount, 0, 0, 0);
        for (std::uint64_t i = 0, n = Take(vertices.Count()); i < n; ++i) {
            const auto v = Take(vertices.Read(i)); sum += v.X + v.Y + v.Z;
        }
        // SDK Read copies one fixed C element to its return value, not a full
        // payload at Borrow. This byte count describes these successful reads.
        ViewEvidence("loop-end", expectedCount, static_cast<std::uint64_t>(sum), expectedCount * sizeof(TestViewVertex), 0);
        Check(sum == 3 * expectedCount * (expectedCount - 1) && Take(indices.Read(0)) + Take(indices.Read(1)) == 2,
            "strided C element value mismatch");
        auto moved = std::move(first);
        Check(!first.Identity() && !first.Revision() && !first.Release() && bool(vertices.Read(0)),
            "move construction changed source reader lifetime");
        auto target = Take(context.BorrowView(SharedView));
        auto targetReader = Take(target.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
        target = std::move(moved);
        Check(!targetReader.Count() && !targetReader.Read(0) && bool(vertices.Read(0)) && !moved.Identity(),
            "move assignment failed to retire target or transfer source");
        Check(bool(target.Release()) && !target.Release() && !target.Identity() && !target.Revision() &&
            !vertices.Count() && !vertices.Read(0) && !indices.Read(0) && !empty.Count(),
            "explicit/repeated release left readable wrappers");
        Check(!vertices.CopyTo(packed) && !empty.CopyTo(std::span<TestViewVertex>{}),
            "released lease left batch copy readable");
        ResourceViewArrayReader<TestViewVertex> destroyedReader;
        const auto independent = Take(context.Resolve(Independent));
        {
            auto automatic = Take(context.BorrowView(IndependentView));
            const auto independentId = Take(automatic.Identity());
            Check(independentId.Index == independent.Index && independentId.Generation == independent.Generation &&
                (independent.Index != shared.Index || independent.Generation != shared.Generation),
                "independent identity was converted/coalesced");
            destroyedReader = Take(automatic.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
        }
        Check(!destroyedReader.Count() && !destroyedReader.Read(0), "automatic destructor kept reader alive");
        Escaped = Take(context.BorrowView(SharedView));
        EscapedReader = Take(Escaped.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
        // Deliberately omit this Release. Only the wrapper escapes, not a raw
        // pointer; callback Finish must return the actual provider guard.
        ++Runs;
        if (const auto* path = std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE")) {
            auto* file = std::fopen(path, "ab"); Check(file != nullptr, "consumer trace unavailable");
            if (std::getenv("TYE_TEST_VIEW_COLD")) {
                std::fprintf(file, "cold %u %u %u %u %u %u %u %.0f\n", Runs,
                    World.Index, World.Generation, shared.Index, shared.Generation,
                    independent.Index, independent.Generation, sum);
            } else {
                std::fprintf(file, "sdk %u %.0f\n", Runs, sum);
            }
            std::fclose(file);
        }
        return CommandResult::Success();
    }
    CommandResult Benchmark(CommandRunContext& context) {
        const auto* size = std::getenv("TYE_TEST_VIEW_ELEMENTS");
        const std::uint64_t count = size ? std::strtoull(size, nullptr, 10) : 0;
        Check(count == 64 || count == 4096 || count == 65536, "H finite element size");
        std::vector<TestViewVertex> local;
        local.reserve(count);
        {
            auto lease = Take(context.BorrowView(SharedView));
            auto reader = Take(lease.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
            Check(Take(reader.Count()) == count, "H prepared size differs");
            for (std::uint64_t i = 0; i < count; ++i) {
                const auto value = Take(reader.Read(i));
                Check(value.X == i && value.Y == 2 * i && value.Z == 3 * i, "H prepared actual data differs");
                local.push_back(value);
            }
            Check(bool(lease.Release()), "H initial release");
        }
        const auto operations = ViewBenchOperations(count);
        const double expected = static_cast<double>(3 * count * (count - 1));
        std::array<ViewBenchSample, 48> samples{}; unsigned used = 0;
        try {
        for (unsigned batch = 0; batch < 12; ++batch) for (unsigned order = 0; order < 4; ++order) {
            const unsigned mode = (batch + order) % 4;
            ResourceViewLease<Mesh> held;
            ResourceViewArrayReader<TestViewVertex> reader;
            if (mode == 1) {
                held = Take(context.BorrowView(SharedView));
                reader = Take(held.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
                Check(Take(reader.Count()) == count, "H borrowed size");
            }
            double sum = 0;
            const auto start = ViewBenchNow();
            for (std::uint64_t operation = 0; operation < operations; ++operation) {
                if (mode == 0) sum += ViewBenchDirect(local.data(), count);
                else if (mode == 1) sum += ViewBenchSdk(reader);
                else {
                    auto lease = Take(context.BorrowView(SharedView));
                    if (mode == 2) {
                        auto value = Take(lease.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
                        sum += ViewBenchSdk(value);
                    } else sum += static_cast<double>(count);
                    Check(bool(lease.Release()), "H measured release");
                }
            }
            const auto end = ViewBenchNow();
            if (mode == 1) Check(bool(held.Release()), "H outside-timer release");
            samples[used++] = {count, operations, end - start, batch, mode, sum};
            if (!start || end <= start || sum != (mode == 3 ? static_cast<double>(count) : expected) * operations) {
                Check(false, "H clock/checksum mismatch");
            }
        }
        } catch (...) {
            (void)ViewBenchWrite("CPP", samples.data(), used);
            throw;
        }
        Check(ViewBenchWrite("CPP", samples.data(), used), "H sample output");
        return CommandResult::Success();
    }
};
// Valid local storage and public factory inputs exercise SDK refusal/cleanup.
// Actual admission/TLS is tested separately by TypedResourceCommand below.
struct TypedBoundaryHost {
    NativeMesh Mesh;
    alignas(NativeMesh) std::array<std::byte, sizeof(NativeMesh) + alignof(NativeMesh)> Storage{};
    unsigned Queries = 0, Borrows = 0, Releases = 0, OldCalls = 0, Fault = 0;
    bool Live = true, FailQuery = false, ChangeOwner = false;
    TyeResourceBorrowViewV1 Value() {
        TyeResourceBorrowViewV1 v{}; v.StructSize = sizeof(v); v.Mode = TYE_ABI_ACCESS_READ;
        v.Borrow = {9, 0, 123}; v.Resource = {3, 4}; v.StableType = StableTypeIdOf<NativeMesh>();
        v.Owner = {{7, 8}, 9}; v.PayloadRevision = 10; v.ReadData = &Mesh;
        if (ChangeOwner) ++v.Owner.CodeGeneration;
        v.ByteExtent = sizeof(Mesh); v.PayloadAlignment = alignof(NativeMesh); v.LayoutRevision = 11;
        return v;
    }
    TyeAbiHostExtensionQueryApi Extensions(std::uint32_t scope) {
        TyeAbiHostExtensionQueryApi q{}; q.StructSize = sizeof(q); q.InterfaceVersion = TYE_ABI_HOST_EXTENSION_QUERY_VERSION;
        q.InterfaceId = TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID; q.ContractHash = TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH;
        q.Scope = scope; q.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK; q.Context = this;
        q.QueryExtension = [](void* p, const TyeAbiHostExtensionRequest* r, void* out, std::uint32_t size, TyeAbiModuleError*) -> std::uint32_t {
            auto header = [&](std::uint32_t bytes) { return TyeHostTableHeaderV1{bytes, 1, r->InterfaceId, r->ContractHash,
                r->Scope, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, p}; };
            if (r->InterfaceId == TYE_RESOURCE_BINDING_INTERFACE_ID && size == sizeof(TyeResourceBindingHostV1)) {
                TyeResourceBindingHostV1 api{}; api.Header = header(sizeof(api));
                api.Declare = [](void*, const TyeResourceBindingRequestV1* request, TyeAccessGrant* result, TyeAbiModuleError*) -> std::uint32_t {
                    if (request->Mode != TYE_ABI_ACCESS_READ || request->Representation != TYE_ACCESS_REPRESENTATION_NATIVE ||
                        request->NativeType != resource_detail::NativeTypeToken<NativeMesh>() || request->PayloadSize != sizeof(NativeMesh)) return 0;
                    *result = {1, 1, 123}; return 1;
                }; std::memcpy(out, &api, sizeof(api)); return 1;
            }
            if (r->InterfaceId == TYE_ACCESS_RUN_INTERFACE_ID && size == sizeof(TyeAccessRunV1)) {
                TyeAccessRunV1 api{}; api.Header = header(sizeof(api));
                api.Borrow = [](void* p, TyeAccessGrant, TyeBatchViewV1* out, TyeAbiModuleError*) -> std::uint32_t {
                    auto& h = *static_cast<TypedBoundaryHost*>(p); ++h.Borrows; if (!h.Live) ++h.OldCalls;
                    const auto v = h.Value(); *out = {}; out->StructSize = sizeof(*out); out->Mode = v.Mode;
                    out->Borrow = v.Borrow; out->ReadData = v.ReadData; out->ByteExtent = v.ByteExtent;
                    out->LayoutRevision = v.LayoutRevision; return 1;
                };
                api.ReleaseBorrow = [](void* p, TyeBatchBorrow, TyeAbiModuleError*) -> std::uint32_t {
                    auto& h = *static_cast<TypedBoundaryHost*>(p); ++h.Releases; if (!h.Live) ++h.OldCalls; return 1;
                }; std::memcpy(out, &api, sizeof(api)); return 1;
            }
            if (r->InterfaceId == TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID && size == sizeof(TyeResourceBorrowQueryHostV1)) {
                TyeResourceBorrowQueryHostV1 api{}; api.Header = header(sizeof(api));
                api.Query = [](void* p, TyeBatchBorrow, TyeResourceBorrowViewV1* out, TyeAbiModuleError*) -> std::uint32_t {
                    auto& h = *static_cast<TypedBoundaryHost*>(p); ++h.Queries; if (!h.Live) ++h.OldCalls;
                    if (h.FailQuery) return 0;
                    *out = h.Value();
                    switch (h.Fault) {
                        case 1: --out->ByteExtent; break;
                        case 2: out->ReadData = h.Storage.data() + 1; break; // Valid bytes, deliberately not a T.
                        case 3: out->WriteData = &h.Mesh; break;
                        case 4: out->StableType ^= 1; break;
                        case 5: ++out->Resource.Generation; break;
                        case 6: out->Mode = TYE_ABI_ACCESS_WRITE; break;
                        case 7: out->PayloadRevision = 0; break;
                        case 8: ++out->Borrow.Index; break;
                        case 9: out->Reserved = 1; break;
                        case 10: out->PayloadAlignment = 1; break;
                        case 11: ++out->LayoutRevision; break;
                        default: break;
                    }
                    return 1;
                }; std::memcpy(out, &api, sizeof(api)); return 1;
            }
            return 0;
        };
        return q;
    }
};
void CheckTypedBoundaries() {
    auto binding = [](TypedBoundaryHost& host) {
        CommandBindContext bind({99, 1, 1}, {}, {}, {}, {}, false, host.Extensions(TYE_ABI_HOST_SCOPE_COMMAND_BIND));
        abi::ResourceHostApi resources{}; resources.Leases.ProviderIdentity = 123;
        return Take(bind.Read(resources, Handle<NativeMesh>{3, 4}));
    };
    TyeAbiExecutionIdentity execution{}; execution.ExecutionSet = 1; execution.Epoch = 1;
    for (unsigned fault = 0; fault < 12; ++fault) {
        TypedBoundaryHost host; host.Fault = fault; host.FailQuery = fault == 0;
        auto bound = binding(host);
        auto run = abi::CAbiCommandContextAccess::Create({99, 1, 1}, {}, execution);
        abi::CAbiCommandContextAccess::BindResourceLoads(run, host.Extensions(TYE_ABI_HOST_SCOPE_COMMAND_RUN));
        Check(!run.Read(bound) && host.Borrows == 1 && host.Queries == 1 && host.Releases == 1,
            "typed failed construction must return its original borrow once");
    }
    TypedBoundaryHost host; auto bound = binding(host); ResourceLease<const NativeMesh> escaped;
    {
        auto run = abi::CAbiCommandContextAccess::Create({99, 1, 1}, {}, execution);
        abi::CAbiCommandContextAccess::BindResourceLoads(run, host.Extensions(TYE_ABI_HOST_SCOPE_COMMAND_RUN));
        auto lease = Take(run.Read(bound)); Check(host.Queries == 1, "construction query count");
        (void)lease.Get(); Check(host.Queries == 2 && bool(lease) && host.Queries == 3, "Get/bool must each query original record once");
        host.ChangeOwner = true;
        Check(!lease && lease.Owner().CodeGeneration == 9, "Query owner change was accepted or replaced the snapshot");
        host.ChangeOwner = false;
        host.FailQuery = true;
        bool threw = false; try { (void)lease.Get(); } catch (const std::logic_error&) { threw = true; }
        Check(threw && !lease && host.Borrows == 1, "failed query returned cached pointer or reborrowed");
        Check(bool(lease.Release()) && host.Releases == 1 && !lease.Revision() && !lease.Owner().IsValid(), "failed query original cleanup");
        host.FailQuery = false; escaped = Take(run.Read(bound));
    }
    host.Live = false;
    Check(!escaped && !escaped.Release() && !escaped.Revision() && !escaped.Owner().IsValid(), "expired Resource snapshot release");
    escaped = {};
    Check(host.OldCalls == 0 && host.Releases == 1, "expired wrapper called old Host; Finish owns escaped borrow");
}
struct TypedResourceCommand {
    TypedResourceCommand(abi::ResourceHostApi resources, ModuleGenerationOwner owner, std::uint64_t generation = 1)
        : Resources(resources), Owner(owner), Generation(generation) {}
    abi::ResourceHostApi Resources;
    ModuleGenerationOwner Owner;
    std::uint64_t Generation;
    ResourceLeaseBinding<const NativeMesh> Read;
    ResourceLeaseBinding<NativeMesh> Write;
    ResourceViewBinding<NativeMesh> View;
    ResourceReadOnlyLoadDeclaration<NativeMesh> Shared;
    ResourceLease<const NativeMesh> Escaped;
    unsigned Runs = 0;
    static void Signal(const char* suffix) {
        const auto path = std::string(std::getenv("TYE_TEST_TYPED_BARRIER")) + suffix;
        auto* f = std::fopen(path.c_str(), "wb"); Check(f, "typed lifecycle signal");
        std::fputc('1', f); std::fclose(f);
    }
    static void Wait(const char* suffix) {
        const auto path = std::string(std::getenv("TYE_TEST_TYPED_BARRIER")) + suffix;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto* failed = std::fopen((std::string(std::getenv("TYE_TEST_TYPED_BARRIER")) + ".failed").c_str(), "rb")) {
                std::fclose(failed); throw std::runtime_error("Host lifecycle controller failed; see its original failure");
            }
            if (auto* f = std::fopen(path.c_str(), "rb")) {
                const auto ready = std::fgetc(f); std::fclose(f); if (ready == '1') return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("typed lifecycle bounded barrier timeout");
    }
    struct Payload {
        ResourceLeaseBinding<const NativeMesh> Read;
        ResourceViewBinding<NativeMesh> View;
        std::optional<StructuredTaskContext> Parent, Escaped;
        ResourceLease<const NativeMesh> Lease;
        ModuleGenerationOwner Owner;
        bool Nested = false;
        bool Done = false;
        bool TraceDestruction = false;
        std::uint64_t ExpectedRevision = 0;
        ~Payload() {
            if (TraceDestruction) if (auto* f = std::fopen(std::getenv("TYE_TEST_TYPED_DROPS"), "ab")) {
                std::fputc('D', f); std::fclose(f);
            }
        }
    };
    struct WritePayload { ResourceLeaseBinding<NativeMesh> Binding; std::uint64_t Expected = 0; bool Done = false; };
    template<class Context>
    static void MeasureLease(Context& context, ResourceLeaseBinding<const NativeMesh>& binding, const char* lane) {
        constexpr unsigned batch = 64, queries = 4096;
        std::uint64_t checksum = 0;
        std::printf("typed-cost-layout,%s,lease=%zu,binding=%zu,task-context=%zu,shared-marker=%zu,weak-marker=%zu\n",
            lane, sizeof(ResourceLease<const NativeMesh>), sizeof(binding), sizeof(StructuredTaskContext),
            sizeof(std::shared_ptr<unsigned char>), sizeof(std::weak_ptr<unsigned char>));
        for (unsigned sample = 0; sample < 12; ++sample) {
            std::array<ResourceLease<const NativeMesh>, batch> leases;
            auto begin = ViewBenchNow();
            for (auto& lease : leases) { lease = Take(context.Read(binding)); ViewBenchFence(&lease); }
            const auto construct = ViewBenchNow() - begin;
            begin = ViewBenchNow();
            for (unsigned i = 0; i < queries; ++i) {
                const auto& value = leases[0].Get(); ViewBenchFence(&value); checksum += value.Vertices.size();
            }
            const auto get = ViewBenchNow() - begin;
            begin = ViewBenchNow();
            for (unsigned i = 0; i < queries; ++i) { checksum += bool(leases[0]); ViewBenchFence(&leases[0]); }
            const auto boolean = ViewBenchNow() - begin;
            begin = ViewBenchNow();
            for (auto& lease : leases) Check(bool(lease.Release()), "cost original Release");
            const auto release = ViewBenchNow() - begin;
            begin = ViewBenchNow();
            for (unsigned i = 0; i < batch; ++i) {
                auto lease = Take(context.Read(binding)); ViewBenchFence(&lease);
                Check(bool(lease.Release()), "cost full pair Release");
            }
            const auto pair = ViewBenchNow() - begin;
            begin = ViewBenchNow();
            for (unsigned i = 0; i < batch; ++i) { ResourceLease<const NativeMesh> empty; ViewBenchFence(&empty); }
            const auto object = ViewBenchNow() - begin;
            // Local marker-component sample only; not a Host query or full Task.
            begin = ViewBenchNow();
            for (unsigned i = 0; i < batch; ++i) {
                auto marker = std::make_shared<unsigned char>(0); std::weak_ptr<unsigned char> weak = marker;
                ViewBenchFence(&weak); checksum += !weak.expired();
            }
            const auto marker = ViewBenchNow() - begin;
            std::printf("typed-cost,%s,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", lane, sample, batch, queries,
                (unsigned long long)construct, (unsigned long long)get, (unsigned long long)boolean,
                (unsigned long long)release, (unsigned long long)pair, (unsigned long long)object, (unsigned long long)marker);
        }
        Check(checksum == 12ull * (queries * 6 + batch), "cost queries were not live");
    }
    static TaskOutcome CostWork(StructuredTaskContext& context, Payload& p) {
        try { MeasureLease(context, p.Read, "Task"); p.Done = true; return TaskOutcome::Success; }
        catch (const std::exception& e) { std::fprintf(stderr, "typed cost: %s\n", e.what()); return TaskOutcome::Failed; }
    }
    static TaskOutcome LifecycleWork(StructuredTaskContext& context, Payload& p) {
        try {
            auto lease = Take(context.Read(p.Read));
            auto view = Take(context.BorrowView(p.View));
            const auto revision = lease.Revision();
            const auto mode = std::string_view(std::getenv("TYE_TEST_TYPED_LIFECYCLE"));
            if (mode == "queued-cancel" || mode == "boundary-abort") {
                // This running parent holds the only execution permit. The
                // child is still queued when Cancel is issued.
                auto group = Take(context.BeginShared(p.Read, p.View));
                auto child = std::make_unique<Payload>(); child->Read = p.Read; child->View = p.View;
                child->TraceDestruction = true;
                auto task = Take(group.SubmitShared<Payload, NeverRun>(child, sizeof(Payload), p.Read, p.View));
                Check(bool(group.Cancel()) && !group.Join(0), "queued typed cancellation");
                auto returned = Take(group.Reclaim(task));
                Check(returned.Outcome == TaskOutcome::Cancelled && !returned.Payload->Done,
                    "queued cancelled typed Task invoked");
                Check(bool(group.Release()), "cancelled child Release");
            } else {
                std::optional<StructuredTaskGroup> queued;
                std::optional<StructuredTask<Payload>> queuedTask;
                if (mode == "source-drain") {
                    queued.emplace(Take(context.BeginShared(p.Read, p.View)));
                    auto child = std::make_unique<Payload>(); child->Read = p.Read; child->View = p.View; child->Nested = true;
                    child->TraceDestruction = true;
                    queuedTask.emplace(Take(queued->SubmitShared<Payload, Work>(child, sizeof(Payload), p.Read, p.View)));
                }
                Signal(".entered"); Wait(".prepared");
                Check(!context.IsCancellationRequested(), "source closure must not cancel a Running Task");
                Check(bool(lease) && lease.Revision() == revision && lease.Get().Vertices.size() == 5 &&
                    bool(view.Validate()), "source closure invalidated admitted Resource borrow");
                Signal(".observed"); Wait(".continue");
                if (mode == "source-drain") {
                    Check(!context.IsCancellationRequested(), "Host drain fabricated cancellation");
                    Check(bool(queued->Join(0)), "pre-drain queued child lost its admitted rights");
                    auto child = Take(queued->Reclaim(*queuedTask));
                    Check(child.Outcome == TaskOutcome::Success && child.Payload->Done && !child.Payload->Lease,
                        "pre-drain queued child did not use/return original Resource");
                    Check(bool(queued->Release()), "pre-drain child group return");
                } else Check(context.IsCancellationRequested() && !context.BeginPrivate(), "Cancel did not close admission");
            }
            Check(bool(lease) && lease.Get().Vertices.size() == 5 && lease.Revision() == revision &&
                bool(view.Validate()), "cancel/quiesce changed original Running borrow");
            Check(bool(view.Release()), "lifecycle View original return");
            p.Lease = std::move(lease); p.Escaped = context; p.Done = true;
            // Finish, not SDK destruction, must return this escaped borrow.
            return mode == "running-cancel" ? TaskOutcome::Cancelled : TaskOutcome::Success;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "typed lifecycle Task: %s\n", e.what()); return TaskOutcome::Failed;
        }
    }
    static TaskOutcome NeverRun(StructuredTaskContext&, Payload& p) { p.Done = true; return TaskOutcome::Failed; }
    CommandResult Lifecycle(CommandRunContext& context) {
        auto tasks = Take(context.Tasks());
        auto group = Take(tasks.BeginShared(Read, View));
        auto payload = std::make_unique<Payload>(); payload->Read = Read; payload->View = View;
        payload->TraceDestruction = true;
        auto task = Take(group.SubmitShared<Payload, LifecycleWork>(payload, sizeof(Payload), Read, View));
        const bool cancelled = std::string_view(std::getenv("TYE_TEST_TYPED_LIFECYCLE")) == "running-cancel";
        if (cancelled) {
            Wait(".observed");
            Check(bool(group.Cancel()), "Running typed group Cancel");
            Signal(".cancelled"); Wait(".host-observed"); Signal(".continue");
        } else if (std::string_view(std::getenv("TYE_TEST_TYPED_LIFECYCLE")) == "source-drain") {
            Wait(".observed");
            auto rejected = tasks.BeginShared(Read, View);
            Check(!rejected && rejected.GetError().Code() == "resource.host_closed", "Host drain accepted new Resource occupation");
            auto late = std::make_unique<Payload>(); late->Read = Read; late->View = View;
            late->TraceDestruction = true;
            auto lateTask = group.SubmitShared<Payload, NeverRun>(late, sizeof(Payload), Read, View);
            if (lateTask) {
                std::fprintf(stderr, "typed source-drain: NEW SUBMIT ACCEPTED after Draining; payload_transferred=%u\n", !late);
                Signal(".continue");
                (void)group.Cancel(); (void)group.Join(4'000'000'000);
                (void)group.Reclaim(lateTask.Value()); (void)group.Reclaim(task); (void)group.Release();
                Check(false, "Host Draining admitted a new Task Submit on the old group");
            }
            Check(bool(late), "failed post-drain Submit transferred caller payload");
            Check(lateTask.GetError().Code() == "access.invocation_closed", "post-drain Submit wrong rejection");
            late.reset(); // Exactly one caller-owned destruction, not Host Reclaim.
            Signal(".continue");
        }
        auto joined = group.Join(4'000'000'000);
        Check(bool(joined) != cancelled, "typed lifecycle Join outcome");
        auto returned = Take(group.Reclaim(task));
        Check(returned.Outcome == (cancelled ? TaskOutcome::Cancelled : TaskOutcome::Success) &&
            returned.Payload->Done && !returned.Payload->Lease && !returned.Payload->Escaped->IsLive(),
            "typed lifecycle physical exit/marker/result");
        Check(bool(group.Release()), "typed lifecycle group Release");
        ++Runs;
        auto* file = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab");
        Check(file, "typed lifecycle trace"); std::fprintf(file, "access %u 60\n", Runs); std::fclose(file);
        return CommandResult::Success();
    }
    static TaskOutcome WriteWork(StructuredTaskContext& context, WritePayload& p) {
        auto value = context.Write(p.Binding);
        if (!value || value.Value().Get().UploadState.Token != p.Expected) return TaskOutcome::Failed;
        ++value.Value().Get().UploadState.Token;
        p.Done = bool(value.Value().Release());
        return p.Done ? TaskOutcome::Success : TaskOutcome::Failed;
    }
    static TaskOutcome Work(StructuredTaskContext& context, Payload& p) {
        try {
            if (p.Parent) Check(!p.Parent->Read(p.Read), "Task used its parent's Resource table");
            auto lease = Take(context.Read(p.Read));
            Check(lease.Owner() == p.Owner && lease.Revision() && lease.Get().Vertices.size() == 5,
                "Task Resource metadata or complete object differs");
            Check(!p.ExpectedRevision || lease.Revision() == p.ExpectedRevision, "Task did not observe exact captured reload payload");
            auto view = Take(context.BorrowView(p.View));
            auto vertices = Take(view.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
            Check(Take(vertices.Count()) == 5 && Take(vertices.Read(4)).Z == 12 && bool(view.Validate()),
                "Task typed View must use its own Access table");
            Check(bool(view.Release()), "Task View release");
            if (!p.Nested) {
                auto group = Take(context.BeginShared(p.Read, p.View));
                auto child = std::make_unique<Payload>();
                child->Read = p.Read; child->View = p.View; child->Owner = p.Owner;
                child->Parent = context; child->Nested = true;
                auto task = Take(group.SubmitShared<Payload, Work>(child, sizeof(Payload), p.Read, p.View));
                Check(bool(group.Join(0)), "typed nested Join");
                auto result = Take(group.Reclaim(task));
                Check(result.Outcome == TaskOutcome::Success && result.Payload->Done &&
                    result.Payload->Escaped && !result.Payload->Escaped->IsLive() && !result.Payload->Lease,
                    "child marker escaped physical callback");
                Check(bool(lease) && lease.Get().Vertices.size() == 5, "parent TLS not restored after helping");
                Check(bool(group.Release()), "typed nested Release");
            }
            p.Lease = std::move(lease); p.Escaped = context; p.Done = true;
            return TaskOutcome::Success;
        } catch (const std::exception& e) { std::fprintf(stderr, "typed Task: %s\n", e.what()); return TaskOutcome::Failed; }
    }
    Result<void> Bind(CommandBindContext& context) {
        auto handle = [](const char* name) {
            unsigned index = 0, generation = 0;
            const auto* text = std::getenv(name);
            Check(text && std::sscanf(text, "%u:%u", &index, &generation) == 2, "existing Resource fixture identity");
            return Handle<NativeMesh>{index, generation};
        };
        const auto shared = handle("TYE_TEST_TYPED_READ");
        Read = Take(context.Read(Resources, ReadOnlyHandle<NativeMesh>{shared.Index, shared.Generation}));
        if (!std::getenv("TYE_TEST_TYPED_RELOAD")) Write = Take(context.Write(Resources, handle("TYE_TEST_TYPED_WRITE")));
        View = Take(context.DeclareView(Resources, Read.GetHandle(),
            TyeResourceViewKeyV1{TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0}));
        Shared = Take(context.DeclareLoadToRead<NativeMesh>("shared.fbx"));
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        if (std::getenv("TYE_TEST_TYPED_LIFECYCLE")) return Lifecycle(context);
        if (std::getenv("TYE_TEST_TYPED_COST")) {
            MeasureLease(context, Read, "Command");
            auto tasks = Take(context.Tasks()); auto group = Take(tasks.BeginShared(Read));
            auto payload = std::make_unique<Payload>(); payload->Read = Read;
            auto task = Take(group.SubmitShared<Payload, CostWork>(payload, sizeof(Payload), Read));
            Check(bool(group.Join(0)), "cost Task Join");
            auto returned = Take(group.Reclaim(task));
            Check(returned.Outcome == TaskOutcome::Success && returned.Payload->Done, "cost Task outcome");
            Check(bool(group.Release()), "cost Task group Release");
            auto* file = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab"); Check(file, "cost trace");
            std::fprintf(file, "access %u 60\n", ++Runs); std::fclose(file);
            return CommandResult::Success();
        }
        if (std::getenv("TYE_TEST_TYPED_RELOAD")) {
            auto lease = Take(context.Read(Read));
            Check(lease.Revision() == Generation && lease.Owner() == Owner && lease.Get().Vertices.size() == 5,
                "reloaded installed Command exact revision/owner");
            Check(Take(context.Resolve(Shared)) == Read.GetHandle(), "reload changed canonical shared identity");
            Check(bool(lease.Release()), "reload Command original return");
            auto tasks = Take(context.Tasks()); auto group = Take(tasks.BeginShared(Read, View));
            auto payload = std::make_unique<Payload>(); payload->Read = Read; payload->View = View;
            payload->Nested = true; payload->ExpectedRevision = Generation;
            auto task = Take(group.SubmitShared<Payload, Work>(payload, sizeof(Payload), Read, View));
            Check(bool(group.Join(0)), "reload Task Join");
            auto result = Take(group.Reclaim(task));
            Check(result.Outcome == TaskOutcome::Success && result.Payload->Done && !result.Payload->Lease,
                "reload Task same-version query/Finish");
            Check(bool(group.Release()), "reload Task group return");
            auto* file = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab"); Check(file, "reload trace");
            std::fprintf(file, "reload %llu %llu\n", static_cast<unsigned long long>(Generation),
                static_cast<unsigned long long>(Generation)); std::fclose(file);
            return CommandResult::Success();
        }
        if (!Runs) CheckTypedBoundaries();
        if (Runs) Check(!Escaped, "Resource lease survived prior callback");
        auto read = Take(context.Read(Read));
        const auto resolved = Take(context.Resolve(Shared));
        Check(resolved == Read.GetHandle() && read.Owner() == Owner && read.Revision() &&
            read.Get().Vertices.size() == 5, "typed Resource owner/revision/LOAD alias");
        const auto revision = read.Revision();
        auto moved = std::move(read);
        Check(!read && !read.Revision() && !read.Owner().IsValid() && moved.Revision() == revision,
            "moved Resource snapshot not cleared");
        Check(bool(moved.Release()) && !moved.Revision() && !moved.Owner().IsValid() && !moved,
            "Release did not clear Resource snapshot");
        auto view = Take(context.BorrowView(View));
        Check(bool(view.Validate()) && Take(view.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT)).Count().Value() == 5,
            "existing Handle typed View");
        Check(bool(view.Release()), "Command View release");
        auto tasks = Take(context.Tasks());
        auto group = Take(tasks.BeginShared(Read, View));
        auto payload = std::make_unique<Payload>(); payload->Read = Read; payload->View = View; payload->Owner = Owner;
        payload->Parent = tasks;
        auto task = Take(group.SubmitShared<Payload, Work>(payload, sizeof(Payload), Read, View));
        Check(bool(group.Join(0)), "typed shared Join");
        auto reclaimed = Take(group.Reclaim(task));
        Check(reclaimed.Outcome == TaskOutcome::Success && reclaimed.Payload->Done &&
            !reclaimed.Payload->Lease && !reclaimed.Payload->Escaped->IsLive(), "typed shared Task result/marker");
        Check(bool(group.Release()), "typed shared Release");
        auto write = Take(context.Write(Write));
        Check(write.Owner() == Owner && write.Revision() == 2 * Runs + 1, "write revision was not published once");
        ++write.Get().UploadState.Token;
        Check(write.Get().UploadState.Token == 2 * Runs + 1 && bool(write.Release()), "typed write mutation");
        auto writers = Take(tasks.BeginShared(Write));
        auto writer = std::make_unique<WritePayload>(WritePayload{Write, 2 * Runs + 1, false});
        auto writeTask = Take(writers.SubmitShared<WritePayload, WriteWork>(writer, sizeof(WritePayload), Write));
        Check(bool(writers.Join(0)), "typed writer Join");
        auto written = Take(writers.Reclaim(writeTask));
        Check(written.Outcome == TaskOutcome::Success && written.Payload->Done, "typed Task write result");
        Check(bool(writers.Release()), "typed writer Release");
        Escaped = Take(context.Read(Read));
        ++Runs;
        if (auto* file = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab")) {
            std::fprintf(file, "access %u 60\n", Runs); std::fclose(file);
        }
        return CommandResult::Success();
    }
};
template<bool Static>
class ViewControl {
public:
    explicit ViewControl(const abi::ObjectHostContext& context)
        : _host("InstalledSdkView", {context.Owner, context.CodeGeneration}) {
        if (std::getenv("TYE_TEST_TYPED_RESOURCE")) {
            if constexpr (!Static) {
                auto update = _host.BeginUpdate();
                Check(bool(update.template Bind<TypedResourceCommand>({.Name = "SDK.TypedResource"},
                    TypedResourceCommand{context.Resources, {}, context.CodeGeneration})) && bool(update.Commit()),
                    "typed Resource command publication");
            }
            return;
        }
        if (std::getenv("TYE_TEST_ACCESS_LOAD_VIEW")) return;
        auto update = _host.BeginUpdate();
        Check(bool(update.template Bind<ViewCommand>(CommandSpec{.Name = "InstalledSdkView.Read",
                .Affinity = std::getenv("TYE_TEST_VIEW_COLD") ? ExecutionAffinity::SchedulerThread
                                                            : ExecutionAffinity::AnyWorker}, ViewCommand{context.World})) && bool(update.Commit()),
            "SDK view command publication failed");
    }
    ISystemHost& GetSystemHost() noexcept { return _host; }
    std::uint32_t BindControl(const abi::ControlBindContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
private:
    SystemHost<std::conditional_t<Static, SchedulerCommand, WorldCommand>> _host;
};

// Raw public-table Resource chain; shared typed SDK adaptation is separate.
class AccessViewControl {
    TyeAbiGenerationOwner Owner{};
    abi::ResourceHostApi Resources{};
    ResourceViewBinding<Mesh> HandleView;
    ResourceViewLease<Mesh> EscapedHandleView;
    struct HandlePayload {
        ResourceViewBinding<Mesh> View;
        TyeAbiHandle Expected{};
        ResourceViewLease<Mesh> Escaped;
        bool Done = false;
        ~HandlePayload() {
            if (auto* file = std::fopen(std::getenv("TYE_TEST_TYPED_DROPS"), "ab")) {
                std::fputc('D', file); std::fclose(file);
            }
        }
    };
    TyePlanCommandV2 Command{};
    TyePlanHostV1 PlanHost{};
    TyeAccessGrant Grant{};
    TyeAbiOpaqueHandle Acquisition{};
    TyeAccessRunV1 Previous{};
    unsigned Runs = 0;
    struct Payload { TyeAccessGrant Grant; TyeAccessRunV1 Foreign; unsigned Shape; };
    template<class T> static bool Query(const TyeAbiHostExtensionQueryApi& q,
        std::uint64_t id, std::uint64_t hash, T& out, TyeAbiModuleError* error) {
        TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = 1;
        r.MinimumStructSize = sizeof(out); r.Scope = q.Scope; r.InterfaceId = id; r.ContractHash = hash;
        return q.QueryExtension(q.Context, &r, &out, sizeof(out), error) != 0;
    }
    static double InspectHandle(ResourceViewLease<Mesh>& view) {
        Check(bool(view.Validate()) && Take(view.Revision()) != 0, "handle View live revision");
        auto vertices = Take(view.Array<TestViewVertex>(1, TEST_VERTEX_FORMAT));
        auto indices = Take(view.Array<std::uint32_t>(2, TEST_INDEX_FORMAT));
        auto empty = Take(view.Array<TestViewVertex>(3, TEST_VERTEX_FORMAT));
        Check(Take(vertices.Count()) == 5 && Take(indices.Count()) == 2 && Take(empty.Count()) == 0,
            "handle View actual multi-array shape");
        Check(!vertices.Read(5) && !empty.Read(0), "handle View bounds");
        double sum = 0;
        for (unsigned i = 0; i != 5; ++i) { auto v = Take(vertices.Read(i)); sum += v.X + v.Y + v.Z; }
        Check(sum == 60 && Take(indices.Read(0)) + Take(indices.Read(1)) == 2, "handle View actual values");
        return sum;
    }
    static TaskOutcome HandleWork(StructuredTaskContext& context, HandlePayload& payload) {
        auto view = Take(context.BorrowView(payload.View));
        InspectHandle(view);
        const auto identity = Take(view.Identity());
        Check(identity.Index == payload.Expected.Index && identity.Generation == payload.Expected.Generation,
            "Task View changed Command Resource identity");
        payload.Escaped = std::move(view); payload.Done = true; // Task Finish owns the omitted return.
        return TaskOutcome::Success;
    }
    void BindHandle(const TyeAbiCommandBindHostApi& host, TyeAbiModuleError* error) {
        unsigned index = 0, generation = 0;
        const auto* identity = std::getenv("TYE_TEST_TYPED_READ");
        Check(identity && std::sscanf(identity, "%u:%u", &index, &generation) == 2, "existing cross-owner Handle");
        const ReadOnlyHandle<Mesh> handle{index, generation};
        const TyeResourceViewKeyV1 key{TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0};
        const LogicalCommandId command{Command.Identity.Host, Command.Identity.Slot, Command.Identity.Generation};
        CommandBindContext context(command, {}, {}, abi::FromCAbi(Owner), {}, false, host.Extensions);
        HandleView = Take(context.DeclareView(Resources, handle, key));
        TyeResourceBindingHostV1 binding{};
        Check(Query(host.Extensions, TYE_RESOURCE_BINDING_INTERFACE_ID, TYE_RESOURCE_BINDING_CONTRACT_HASH,
            binding, error), "cross-owner complete Binding table");
        TyeResourceBindingRequestV1 request{}; request.StructSize = sizeof(request);
        request.Mode = TYE_ABI_ACCESS_READ; request.Provider = Resources.Leases.ProviderIdentity;
        request.StableType = StableTypeIdOf<Mesh>(); request.Resource = {index, generation};
        request.Representation = TYE_ACCESS_REPRESENTATION_STABLE_VIEW;
        request.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE; request.ViewKey = key;
        for (unsigned fault = 0; !std::getenv("TYE_TEST_HANDLE_POSITIVE_ONLY") && fault != 3; ++fault) {
            auto bad = request;
            if (fault == 0) bad.ViewKey.LayoutHash ^= 1;
            if (fault == 1) {
                bad.Representation = TYE_ACCESS_REPRESENTATION_NATIVE; bad.ViewKey = {};
                bad.NativeType = resource_detail::NativeTypeToken<NativeMesh>();
                bad.PayloadSize = sizeof(NativeMesh); bad.PayloadAlignment = alignof(NativeMesh);
            }
            if (fault == 2) bad.Mode = TYE_ABI_ACCESS_WRITE;
            TyeAccessGrant output{17, 19, 23}; const auto unchanged = output;
            Check(!binding.Declare(binding.Header.Context, &bad, &output, error) &&
                !std::memcmp(&output, &unchanged, sizeof(output)), "cross-owner negative changed output");
            const auto expected = fault == 2 ? "resource.binding_declaration_invalid" : "resource.lease_contract_mismatch";
            Check(std::string_view(error->Code) == expected, "cross-owner negative failed at wrong gate");
            std::printf("cross-owner Bind negative %u: %s\n", fault, error->Code);
        }
        // Same valid SDK request still works after every rejected C declaration.
        auto again = Take(context.DeclareView(Resources, handle, key));
        Check(again.IsValid() && HandleView.IsValid(), "negative damaged existing View Binding");
    }
    void RunHandle(const TyeAbiCommandRunHostApi& host) {
        const LogicalCommandId command{Command.Identity.Host, Command.Identity.Slot, Command.Identity.Generation};
        auto context = abi::CAbiCommandContextAccess::Create(command, {}, host.Execution);
        abi::CAbiCommandContextAccess::BindResourceLoads(context, host.Extensions);
        if (Runs) Check(!EscapedHandleView.Validate() && !EscapedHandleView.Release(), "old Command View survived Finish");
        auto view = Take(context.BorrowView(HandleView)); const auto identity = Take(view.Identity());
        const auto sum = InspectHandle(view); Check(bool(view.Release()), "Command View return");
        auto tasks = Take(context.Tasks()); auto group = Take(tasks.BeginShared(HandleView));
        auto payload = std::make_unique<HandlePayload>(); payload->View = HandleView; auto* original = payload.get();
        payload->Expected = identity;
        auto task = Take(group.SubmitShared<HandlePayload, HandleWork>(payload, sizeof(HandlePayload), HandleView));
        Check(!payload && bool(group.Join(0)), "cross-owner shared Task Join/transfer");
        auto result = Take(group.Reclaim(task));
        Check(result.Outcome == TaskOutcome::Success && result.Payload.get() == original && result.Payload->Done &&
            !result.Payload->Escaped.Validate() && !result.Payload->Escaped.Release(), "Task Finish/Reclaim original owner");
        Check(!group.Reclaim(task), "cross-owner payload reclaimed twice");
        result.Payload.reset(); Check(bool(group.Release()), "cross-owner group return");
        EscapedHandleView = Take(context.BorrowView(HandleView));
        const auto last = Take(EscapedHandleView.Identity());
        Check(last.Index == identity.Index && last.Generation == identity.Generation, "shared View changed Resource identity");
        auto* file = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab"); Check(file, "cross-owner trace");
        std::fprintf(file, "access %u %.0f\n", ++Runs, sum); std::fclose(file);
    }
    static double Inspect(const TyeAbiResourceViewV1& view) {
        Check(view.ArrayCount == 3 && view.PayloadRevision && view.Resource.Generation &&
            view.Key.LayoutHash == TEST_MESH_VIEW_HASH_V2, "Access View shape/version");
        const TyeResourceViewArrayV1* vertices = nullptr;
        const TyeResourceViewArrayV1* indices = nullptr;
        const TyeResourceViewArrayV1* empty = nullptr;
        for (unsigned i = 0; i < view.ArrayCount; ++i) {
            if (view.Arrays[i].Layout.ArrayId == 1) vertices = &view.Arrays[i];
            if (view.Arrays[i].Layout.ArrayId == 2) indices = &view.Arrays[i];
            if (view.Arrays[i].Layout.ArrayId == 3) empty = &view.Arrays[i];
        }
        Check(vertices && indices && empty && vertices->Count == 5 && indices->Count == 2 && !empty->Count,
            "Access View array identities/counts");
        Check(vertices->Layout.ElementFormat == TEST_VERTEX_FORMAT &&
            vertices->Layout.ElementBytes == sizeof(TestViewVertex) && vertices->StrideBytes >= sizeof(TestViewVertex),
            "Access View vertex format");
        double sum = 0;
        for (std::uint64_t i = 0; i < vertices->Count; ++i) {
            Check(i * vertices->StrideBytes + sizeof(TestViewVertex) <= vertices->ExtentBytes, "Access View extent");
            TestViewVertex v{};
            std::memcpy(&v, static_cast<const char*>(vertices->Data) + i * vertices->StrideBytes, sizeof(v));
            sum += v.X + v.Y + v.Z;
        }
        Check(sum == 60, "Access View original payload checksum");
        Check(indices->Layout.ElementFormat == TEST_INDEX_FORMAT &&
            indices->Layout.ElementBytes == sizeof(std::uint32_t) &&
            indices->StrideBytes > sizeof(std::uint32_t), "Access View strided indices format");
        std::uint32_t indexSum = 0;
        for (std::uint64_t i = 0; i < indices->Count; ++i) {
            Check(i * indices->StrideBytes + sizeof(std::uint32_t) <= indices->ExtentBytes, "Access View indices extent");
            std::uint32_t value = 0;
            std::memcpy(&value, static_cast<const char*>(indices->Data) + i * indices->StrideBytes, sizeof(value));
            indexSum += value;
        }
        Check(indexSum == 2, "Access View strided index values");
        return sum;
    }
    static void TYE_ABI_CALL Drop(void* p) { delete static_cast<Payload*>(p); }
    static void RunTask(const TyeStructuredTaskHostV2& tasks, TyeTaskGroup parent,
        TyeAccessGrant grant, const TyeAccessRunV1& foreign, unsigned shape, bool cancel = false) {
        TyeAbiModuleError error{};
        TyeGrantUseV1 use{grant, TYE_ABI_ACCESS_READ, 0};
        TyeTaskGroupRequestV1 r{}; r.StructSize = sizeof(r); r.Parent = parent;
        r.AccessMode = TYE_TASK_GRANTED_ACCESS; r.Access = &use; r.AccessCount = 1;
        TyeTaskGroup group{}; Check(tasks.Begin(tasks.Header.Context, &r, &group, &error), error.Code);
        auto payload = std::make_unique<Payload>(Payload{grant, foreign, shape}); auto* original = payload.get();
        TyeTaskRequestV2 task{}; task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_GRANTED_ACCESS;
        task.Access = &use; task.AccessCount = 1; task.Invoke = &Invoke;
        task.Payload = {sizeof(TyeTaskPayloadV1), 0, original, &Drop, sizeof(Payload)};
        TyeAbiTaskHandle handle{};
        Check(tasks.Submit(tasks.Header.Context, group, &task, &handle, &error), error.Code); payload.release();
        if (cancel) Check(tasks.Cancel(tasks.Header.Context, group, TYE_TASK_CANCEL_EXPLICIT, &error), error.Code);
        const auto outcome = cancel ? TYE_TASK_CANCELLED : shape == 2 ? TYE_TASK_FAILED : TYE_TASK_SUCCESS;
        Check(bool(tasks.Join(tasks.Header.Context, group, 0, &error)) == (outcome == TYE_TASK_SUCCESS), "Resource Task Join outcome");
        TyeTaskReclaimV1 reclaimed{}; reclaimed.StructSize = sizeof(reclaimed);
        Check(tasks.ReclaimPayload(tasks.Header.Context, handle, &reclaimed, &error), error.Code);
        const bool correct = reclaimed.Status == outcome && reclaimed.Payload.Object == original;
        reclaimed.Payload.Drop(reclaimed.Payload.Object); Check(correct, "Access View Task owner/outcome");
        Check(tasks.ReleaseGroup(tasks.Header.Context, group, &error), error.Code);
    }
    static std::uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2* invocation) {
        try {
            auto& p = *static_cast<Payload*>(invocation->Payload);
            Check(invocation->Access && invocation->Tasks, "Task View authority missing");
            TyeAbiModuleError error{}; TyeAbiResourceViewV1 v{}; v.StructSize = sizeof(v); const auto saved = v;
            Check(!p.Foreign.BorrowView(p.Foreign.Header.Context, p.Grant, &v, &error) &&
                !std::memcmp(&v, &saved, sizeof(v)), "parent Access table usable in Task");
            const auto& access = *invocation->Access;
            Check(access.BorrowView(access.Header.Context, p.Grant, &v, &error), error.Code); Inspect(v);
            if (p.Shape == 1) {
                RunTask(*invocation->Tasks, invocation->Self.Group, p.Grant, access, 0);
                RunTask(*invocation->Tasks, invocation->Self.Group, p.Grant, access, 2);
                // Parent occupies the sole permit; this child is cancelled
                // while queued and must never acquire a Resource guard.
                RunTask(*invocation->Tasks, invocation->Self.Group, p.Grant, access, 0, true);
            }
            // The actual Task Finish must return this original guard.
            return p.Shape == 2 ? TYE_TASK_FAILED : TYE_TASK_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "Access View Task: %s\n", e.what()); return TYE_TASK_FAILED; }
    }
    static std::uint32_t Bind(void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) noexcept {
        try {
            auto& self = *static_cast<AccessViewControl*>(p);
            if (std::getenv("TYE_TEST_HANDLE_VIEW")) { self.BindHandle(*host, error); return 1; }
            TyeAbiResourceLoadHostV1 loads{}; TyeAbiResourceViewHostV1 views{}; TyeAccessBindV1 access{};
            Check(Query(host->Extensions, TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, loads, error) &&
                Query(host->Extensions, TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH, views, error) &&
                Query(host->Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, access, error), "Access View Bind tables");
            TyeAbiResourceLoadRequestV1 load{}; load.StructSize = sizeof(load); load.StableType = StableTypeIdOf<Mesh>();
            load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY; load.Address = {"shared.fbx", 10};
            TyeAbiOpaqueHandle token{}; Check(loads.Declare(loads.Context, &load, &token, error), error->Code);
            self.Acquisition = token;
            TyeAbiResourceViewRequestV1 view{}; view.StructSize = sizeof(view); view.Acquisition = token;
            view.StableType = load.StableType; view.Access = TYE_ABI_ACCESS_READ;
            view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0};
            Check(views.Declare(views.Context, &view, error), error->Code);
            TyeResourceGrantSourceV1 source{}; source.StructSize = sizeof(source); source.Kind = TYE_ACCESS_SOURCE_LOAD;
            source.Token.Acquisition = token; TyeBacking backing{};
            Check(access.FromResource(access.Header.Context, &source, &backing, error), error->Code);
            TyeAccessRequestV1 r{}; r.StructSize = sizeof(r); r.Backing = backing; r.Mode = TYE_ABI_ACCESS_READ;
            r.Representation = TYE_ACCESS_REPRESENTATION_STABLE_VIEW; r.ViewKey = view.Key;
            for (unsigned fault = 0; fault < 4; ++fault) {
                auto invalid = r;
                if (fault == 0) invalid.PartitionOrdinal = 1;
                if (fault == 1) invalid.LayoutRevision = UINT64_MAX;
                if (fault == 2) invalid.ViewKey.LayoutHash ^= 1;
                if (fault == 3) invalid.Mode = TYE_ABI_ACCESS_WRITE;
                TyeAccessGrant rejected{17, 19, 23}; const auto unchanged = rejected;
                Check(!access.Bind(access.Header.Context, &invalid, &rejected, error) &&
                    !std::memcmp(&rejected, &unchanged, sizeof(rejected)), "invalid Resource Bind changed output");
            }
            Check(access.Bind(access.Header.Context, &r, &self.Grant, error), error->Code);
            return 1;
        } catch (const std::exception& e) { std::fprintf(stderr, "Access View Bind: %s\n", e.what()); return 0; }
    }
    static TyeAbiCommandResult Run(void* p, const TyeAbiCommandRunHostApi* host) noexcept {
        TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_FAILURE;
        try {
            auto& self = *static_cast<AccessViewControl*>(p); TyeAbiModuleError error{};
            if (std::getenv("TYE_TEST_HANDLE_VIEW")) {
                self.RunHandle(*host); result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
            }
            TyeAccessRunV1 access{}; TyeStructuredTaskHostV2 tasks{};
            Check(Query(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &error) &&
                Query(host->Extensions, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, tasks, &error), "Access View Run tables");
            TyeAbiResourceViewV1 v{}; v.StructSize = sizeof(v); const auto saved = v;
            if (self.Runs) Check(!self.Previous.BorrowView(self.Previous.Header.Context, self.Grant, &v, &error) &&
                !std::memcmp(&v, &saved, sizeof(v)), "previous Command retained View authority");
            self.Previous = access;
            TyeAbiResourceViewHostV1 originalViews{};
            Check(Query(host->Extensions, TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH, originalViews, &error), "original View table");
            Check(originalViews.Borrow(originalViews.Context, self.Acquisition, &v, &error), error.Code);
            const auto originalToken = v.Token;
            TyeAbiResourceViewV1 foreign{}; foreign.StructSize = sizeof(foreign); const auto unchanged = foreign;
            Check(!access.QueryView(access.Header.Context, originalToken, &foreign, &error) &&
                !std::memcmp(&foreign, &unchanged, sizeof(foreign)) &&
                !access.ReleaseView(access.Header.Context, originalToken, &error), "other View API token entered Access ledger");
            Check(originalViews.Release(originalViews.Context, originalToken, &error), error.Code);
            TyeBatchViewV1 bytes{}; bytes.StructSize = sizeof(bytes); const auto savedBytes = bytes;
            Check(!access.Borrow(access.Header.Context, self.Grant, &bytes, &error) &&
                !std::memcmp(&bytes, &savedBytes, sizeof(bytes)), "View grant exposed native bytes");
            Check(access.BorrowView(access.Header.Context, self.Grant, &v, &error), error.Code);
            const auto sum = Inspect(v); const auto token = v.Token;
            Check(access.QueryView(access.Header.Context, token, &v, &error), error.Code);
            Check(access.ReleaseView(access.Header.Context, token, &error), error.Code);
            Check(!access.ReleaseView(access.Header.Context, token, &error), "View released twice");
            v = {}; v.StructSize = sizeof(v); const auto released = v;
            Check(!access.QueryView(access.Header.Context, token, &v, &error) &&
                !std::memcmp(&v, &released, sizeof(v)), "released View still queryable");
            RunTask(tasks, {}, self.Grant, access, 1);
            Check(access.BorrowView(access.Header.Context, self.Grant, &v, &error), error.Code); Inspect(v);
            // Command Finish owns this sixth guard; no token escapes the DSO.
            auto* trace = std::fopen(std::getenv("TYE_TEST_VIEW_CONSUMER_TRACE"), "ab"); Check(trace, "Access View trace");
            std::fprintf(trace, "access %u %.0f\n", ++self.Runs, sum); std::fclose(trace);
            result.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "Access View Run: %s\n", e.what()); }
        return result;
    }
public:
    explicit AccessViewControl(const abi::ObjectHostContext& host) : Owner{{host.Owner.Index, host.Owner.Generation}, host.CodeGeneration}, Resources(host.Resources) {
        Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
        Command.ContractHash = TYE_PLAN_COMMAND_HASH; Command.Identity = {MakeTypeId("test.resource.access.view"), 0, 1};
        Command.Name = {"Access.View", 11}; Command.Context = this; Command.Bind = &Bind; Command.Run = &Run;
    }
    std::uint32_t BindControl(const abi::ControlBindContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& host, TyeAbiModuleError*) noexcept {
        host = {}; host.Header = {sizeof(host), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};

        host.Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash, TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
            auto& self = *static_cast<AccessViewControl*>(p); *out = {}; out->StructSize = sizeof(*out);
            out->InterfaceVersion = 1; out->ContractHash = TYE_PLAN_VIEW_HASH;
            out->Revision = 1; out->Name = {"ResourceAccess", 14}; self.PlanHost = {sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH,
                self.Command.Identity.Host, 0, out->Name, TYE_ABI_EXECUTION_ANY_WORKER, 0};
            out->Hosts = &self.PlanHost; out->HostCount = 1;
            out->Commands = &self.Command; out->CommandCount = std::getenv("TYE_TEST_ACCESS_LOAD_VIEW") && !std::getenv("TYE_TEST_TYPED_RESOURCE") ? 1 : 0; return 1;
        };
        host.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr auto StaticControl() {
    auto value = abi::MakeHostInjectedControlDescriptor<ViewControl<true>>(
        MakeTypeId("test.installed.sdk_view.static"), {"Static SDK view", 15}, UINT64_C(0x581328437451abce));
    value.Scope = abi::ObjectScope::Static;
    return value;
}
constexpr std::array Controls{abi::MakeHostInjectedControlDescriptor<ViewControl<false>>(
    MakeTypeId("test.installed.sdk_view.control"), {"Installed SDK view", 18}, UINT64_C(0x581328437451abcd)), StaticControl(),
    abi::MakeHostInjectedControlDescriptor<AccessViewControl>(MakeTypeId("test.installed.access_view.control"),
        {"Resource Access View", 20}, UINT64_C(0x581328437451abcf))};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
const auto Descriptor = [] {
auto d = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,
    {"test.installed.sdk_view", 23}, {"Installed SDK view", 18}, {"1.0.0", 5},
    Dependencies, HostServices, DataTypes, Controls, Launchers, Loaders, Capabilities);
if (!std::getenv("TYE_TEST_ACCESS_LOAD_VIEW")) return d;
static constexpr std::array<abi::ModuleDependencyDescriptor, 1> resourceDependencies{{
    {{"test.abi13.c_fixture", 20}, {"1.0.0", 5}, {"2.0.0", 5}}}};
d.Dependencies = resourceDependencies.data(); d.DependencyCount = resourceDependencies.size();
static constexpr std::array<abi::StringView, 2> required{{{"access-grant", 12}, {"structured-task", 15}}};
d.AsyncPresent = 1; d.Async = abi::MakeDefaultAsyncCapability(); auto& a = d.Async; a.RequiredFeatures = required.data(); a.RequiredFeatureCount = 2;
a.SynchronousFallback = 0; a.MaxExecutingTasks = 1; a.WorkBudgetBytes = 4096;
static const auto requests = abi::AuthorHostRequests(d.Async);
d.HostRequests = requests.data(); d.HostRequestCount = requests.size();
    return d;
}();
}
TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* output,
    std::uint32_t outputBytes, TyeAbiModuleError* error) {
    if (!abi::ExportRuntimeModuleC(bootstrap, output, outputBytes, error, Descriptor, TYE_RUNTIME_MODULE_BUILD_ID)) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host) { *output = {}; return 0; }
    if (!std::getenv("TYE_TEST_TYPED_RESOURCE") || std::getenv("TYE_TEST_SDK_METADATA")) return 1;
    static generated_resource_data::tye_fake_primary_data::tye__fake_data__Mesh_ResourceData data;
    static resource_author::CatalogCodec codec(data, RuntimeTypeRequestOf<NativeMesh>(), data.Schema().Name);
    TyeAbiResourceViewRegistrationV1 registration{}; registration.StructSize = sizeof(registration);
    auto& r = registration.Codec; r.StructSize = sizeof(r);
    r.CodecId = MakeTypeId("test.typed.codec"); r.Representation = MakeTypeId("test.typed.representation");
    r.Recipe = MakeTypeId("test.typed.recipe"); r.NativeType = resource_detail::NativeTypeToken<NativeMesh>(); r.Codec = codec.Api();
    TyeResourceViewContractV1 view{}; view.StructSize = sizeof(view); view.ArrayCount = 1;
    view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
    view.Arrays[0] = {1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)};
    view.Context = &codec;
    view.Export = [](void*, const void* object, TyeResourceViewExportV1* out, TyeResourceError*) -> std::uint32_t {
        const auto& mesh = *static_cast<const NativeMesh*>(object);
        *out = {}; out->StructSize = sizeof(*out); out->ArrayCount = 1; out->Guard = const_cast<NativeMesh*>(&mesh);
        out->Arrays[0] = {{1, TEST_VERTEX_FORMAT, sizeof(TestViewVertex), alignof(TestViewVertex)},
            mesh.Vertices.data(), mesh.Vertices.size() * sizeof(fake_data::Vertex), mesh.Vertices.size(), sizeof(fake_data::Vertex)};
        return 1;
    };
    view.ReleaseGuard = [](void*, void*) {};
    registration.Contracts = &view; registration.ContractCount = 1;
    TyeAbiResourceViewProviderHostV1 api{};
    TyeAbiHostExtensionRequest query{}; query.StructSize = sizeof(query); query.MinimumVersion = 1;
    query.MinimumStructSize = sizeof(api); query.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    query.InterfaceId = TYE_ABI_RESOURCE_VIEW_PROVIDER_ID; query.ContractHash = TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
    if (!host->Extensions.QueryExtension(host->Extensions.Context, &query, &api, sizeof(api), error) ||
        !api.Register(api.Context, &registration, error)) { *output = {}; return 0; }
    return 1;
}

#include "Source.h"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <dispatch/dispatch.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace tye;
using Frame = std::array<std::uint64_t, 16384>;
static_assert(sizeof(Frame) == 128 * 1024);
constexpr std::uint64_t ResultType = 0x19375024;
struct Summary { std::uint64_t Version, Length, Checksum, Status; };
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(std::string(why)); }
bool Mode(const char* name) { return !std::strcmp(std::getenv("TYE_TRIGGER_MODE"), name); }
bool Gate(const char* variable) {
    const char* path = std::getenv(variable); FILE* f = path ? std::fopen(path, "rb") : nullptr;
    if (!f) return false;
    std::fclose(f); return true;
}
template<class Predicate> bool Wait(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
std::uint64_t Value(unsigned lane, unsigned version, std::size_t i) { return version * UINT64_C(1000000) + lane * 10000 + i; }
std::uint64_t Sum(const Frame& frame) { std::uint64_t n = 0; for (auto v : frame) n += v; return n; }
template<class T> bool Query(const TyeAbiHostExtensionQueryApi& q, std::uint64_t id, std::uint64_t hash, T& api, TyeAbiModuleError* e) {
    TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = 1;
    r.MinimumStructSize = sizeof(T); r.Scope = q.Scope; r.InterfaceId = id; r.ContractHash = hash;
    return q.QueryExtension(q.Context, &r, &api, sizeof(api), e) != 0;
}
struct Seen { std::atomic<unsigned> Released{0}; };
struct Source {
    unsigned Lane, Round;
    std::shared_ptr<Seen> Observation;
    std::unique_ptr<const Frame> Snapshot;
    TyeAbiExternalWorkV1 Work{};
    dispatch_queue_t Queue = nullptr;
    dispatch_group_t Group = nullptr;
    // 0: preparing, 1: dispatched, 2: no executor. Set only after endpoint use.
    std::atomic<unsigned> State{0};
    std::atomic<bool> Wake{false};
    bool Drained = false;
    Source(unsigned lane, unsigned round, std::shared_ptr<Seen> seen) : Lane(lane), Round(round), Observation(std::move(seen)) {}
    ~Source() { if (Group) dispatch_release(Group); if (Queue) dispatch_release(Queue); }
    void EndWithoutExecutor() noexcept {
        TyeAbiModuleError e{};
        TriggerTrace("failed", Lane, Work.Completion.Fail(Work.Completion.Context, Work.Work, Work.Sequence, &e));
        TriggerTrace("last-access", Lane, Work.ConfirmExit(Work.Completion.Context, Work.Work, Work.Sequence, &e));
        State.store(2, std::memory_order_release);
    }
    static void Run(void* opaque) noexcept {
        auto& s = *static_cast<Source*>(opaque);
        const bool ready = Wait([&] { return Gate("TYE_SNAPSHOT_CONSUME") || s.Wake.load(std::memory_order_acquire); });
        TyeAbiModuleError e{};
        bool cancelled = s.Work.Cancellation.IsCancellationRequested(s.Work.Cancellation.Context) != 0;
        if (Mode("cancel")) {
            cancelled = Wait([&] { return s.Work.Cancellation.IsCancellationRequested(s.Work.Cancellation.Context) != 0; });
            TriggerTrace("cancel-observed", s.Lane, cancelled);
        }
        bool valid = ready && s.Snapshot != nullptr;
        if (!cancelled && valid) {
            for (std::size_t i = 0; i < s.Snapshot->size(); ++i)
                valid = valid && (*s.Snapshot)[i] == Value(s.Lane, 1, i);
            if (valid && s.Lane == 2) {
                FILE* f = std::fopen(std::getenv("TYE_SNAPSHOT_OUTPUT"), "wb");
                if (f) { valid = std::fwrite(s.Snapshot->data(), 1, sizeof(Frame), f) == sizeof(Frame); valid = std::fclose(f) == 0 && valid; }
                else valid = false;
            }
            TriggerTrace("verified-v1", s.Lane, valid);
            Summary summary{1, sizeof(Frame), Sum(*s.Snapshot), 1};
            const auto accepted = valid ? s.Work.Completion.Complete(s.Work.Completion.Context, s.Work.Work, s.Work.Sequence,
                ResultType, 1, &summary, sizeof(summary), &e) : s.Work.Completion.Fail(s.Work.Completion.Context, s.Work.Work, s.Work.Sequence, &e);
            TriggerTrace("completion", s.Lane, accepted);
        } else if (!cancelled) {
            TriggerTrace("completion", s.Lane, s.Work.Completion.Fail(s.Work.Completion.Context, s.Work.Work, s.Work.Sequence, &e));
        }
        TriggerTrace("last-access", s.Lane, s.Work.ConfirmExit(s.Work.Completion.Context, s.Work.Work, s.Work.Sequence, &e));
        // No endpoint or borrowed source data may be touched after ConfirmExit.
        const bool exit = Wait([] { return Gate("TYE_TRIGGER_EXIT"); });
        TriggerTrace("returning", s.Lane, exit);
    }
    static void Cancel(void* p) noexcept { static_cast<Source*>(p)->Wake.store(true, std::memory_order_release); }
    static std::uint32_t Poll(void* p) noexcept {
        auto& s = *static_cast<Source*>(p);
        const auto state = s.State.load(std::memory_order_acquire);
        if (!state) return TYE_WORK_SOURCE_PENDING;
        if (state == 1 && dispatch_group_wait(s.Group, DISPATCH_TIME_NOW)) return TYE_WORK_SOURCE_PENDING;
        if (!s.Drained) { s.Drained = true; TriggerTrace(state == 1 ? "group-exited" : "no-executor", s.Lane, s.Round); }
        return TYE_WORK_SOURCE_DRAINED;
    }
    static void Release(void* p) noexcept {
        auto* s = static_cast<Source*>(p);
        TriggerTrace("release-safe", s->Lane, s->Drained);
        const auto seen = s->Observation; const auto round = s->Round; const auto lane = s->Lane;
        s->Snapshot.reset(); delete s;
        TriggerTrace("released", lane, round);
        // Publish only after the trace: the next round's acquire must also
        // observe this evidence before it can produce another release line.
        seen->Released.fetch_add(1, std::memory_order_release);
    }
    TyeWorkSourceV1 Table() { return {sizeof(TyeWorkSourceV1), 1, this, Cancel, Poll, Release}; }
};
struct Domain { TyeAbiGenerationOwner Owner; std::array<Frame, 2> Frames; };
class Control {
    struct Lane { Control* Owner; unsigned Index, Phase = 0, Targets = 0; TyeAccessGrant Grant{};
        TyeAbiOpaqueHandle Token{}; bool Probed = false;
        std::shared_ptr<Seen> Observation = std::make_shared<Seen>(); };
    TyeAbiGenerationOwner Owner{}; TyeBacking Backing{};
    std::array<Lane, 2> Lanes{{{this, 1}, {this, 2}}};
    TyePlanHostV1 Host{};
    std::array<TyePlanCommandV2, 4> Commands{};
    std::array<TyePlanPointRefV1, 2> Refs{};
    std::array<TyePlanPointV1, 2> Points{};
    std::array<TyePlanTargetV1, 2> Targets{};
    std::array<TyePlanTriggerV1, 2> Triggers{};
    static std::uint32_t Bind(void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* e) noexcept {
        auto& lane = *static_cast<Lane*>(p); TyeAccessBindV1 api{};
        if (!Query(host->Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, api, e)) return 0;
        TyeAccessRequestV1 r{}; r.StructSize = sizeof(r); r.Backing = lane.Owner->Backing;
        r.Mode = TYE_ABI_ACCESS_WRITE; r.LayoutRevision = 1; r.PartitionOrdinal = lane.Index - 1; r.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        TriggerTrace("bound", lane.Index, 1);
        return api.Bind(api.Header.Context, &r, &lane.Grant, e);
    }
    static std::uint32_t BindTarget(void*, const TyeAbiCommandBindHostApi*, TyeAbiModuleError*) noexcept { return 1; }
    static TyeAbiCommandResult Produce(void* p, const TyeAbiCommandRunHostApi* host) noexcept {
        TyeAbiCommandResult out{}; out.StructSize = sizeof(out); out.Status = TYE_ABI_COMMAND_FAILURE;
        auto& lane = *static_cast<Lane*>(p);
        try {
            TyeAbiModuleError e{}; TyeAbiAsyncWorkHostApi work{}; TyeWorkSourceHostV1 sources{}; TyeAccessRunV1 access{};
            Check(Query(host->Extensions, TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID, TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH, work, &e), e.Code);
            Check(Query(host->Extensions, TYE_WORK_SOURCE_HOST_INTERFACE_ID, TYE_WORK_SOURCE_HOST_CONTRACT_HASH, sources, &e), e.Code);
            if (lane.Phase == 0 || (lane.Phase == 2 && lane.Targets == 1 && lane.Observation->Released.load(std::memory_order_acquire) == 1)) {
                const unsigned round = lane.Phase == 0 ? 1 : 2;
                auto s = std::make_unique<Source>(lane.Index, round, lane.Observation); const auto table = s->Table();
                TyeAbiAsyncWorkRequest r{}; r.StructSize = sizeof(r); r.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION;
                TyeAbiExternalWorkV1 external{}; external.StructSize = sizeof(external);
                if (!lane.Probed) {
                    r.BudgetBytes = 512 * 1024 + 1;
                    Check(!sources.Arm(sources.Header.Context, TEST_TRIGGER + lane.Index, &r, &table, &external, &e), "oversize Arm accepted");
                    Check(!s->Snapshot && !s->State.load(), "rejected Arm acquired snapshot or executor");
                    TriggerTrace("admission-rejected", lane.Index, round); lane.Probed = true;
                }
                r.BudgetBytes = sizeof(Source) + sizeof(Frame);
                if (!sources.Arm(sources.Header.Context, TEST_TRIGGER + lane.Index, &r, &table, &external, &e)) {
                    // Module Release is inside the Host retirement trampoline.
                    // Its observation does not prove the Host record has reaped
                    // or refunded yet. Retry only original budget backpressure;
                    // the runner's finite deadline bounds this next-Epoch wait.
                    if (round == 2 && !std::strcmp(e.Code, "async.admission_work_budget_exhausted")) {
                        TriggerTrace("readmit-wait", lane.Index, 1);
                        out.Status = TYE_ABI_COMMAND_SUCCESS; return out;
                    }
                    Check(false, e.Code);
                }
                lane.Probed = false;
                auto* accepted = s.release(); accepted->Work = external; lane.Token = external.Work;
                TriggerTrace("armed", lane.Index, round);
                if (round == 2) { lane.Phase = 3; accepted->EndWithoutExecutor(); }
                else {
                    lane.Phase = 2;
                    try {
                        Check(Query(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &e), e.Code);
                        TyeBatchViewV1 view{}; view.StructSize = sizeof(view);
                        Check(access.Borrow(access.Header.Context, lane.Grant, &view, &e), e.Code);
                        struct BorrowGuard { TyeAccessRunV1& Api; TyeBatchBorrow Borrow;
                            ~BorrowGuard() { TyeAbiModuleError e{}; Api.ReleaseBorrow(Api.Header.Context, Borrow, &e); } } guard{access, view.Borrow};
                        Check(view.ByteExtent == sizeof(Frame), "frame extent");
                        accepted->Snapshot = std::make_unique<const Frame>(*static_cast<const Frame*>(view.ReadData));
                        TriggerTrace("copied", lane.Index, sizeof(Frame));
                    } catch (...) { accepted->EndWithoutExecutor(); throw; }
                    TriggerTrace("borrow-ended", lane.Index, 1);
                    // Producer execution is parked while this Trigger is in
                    // flight. Replace the source after releasing the read copy,
                    // within the originating callback; no old-epoch Work calls.
                    TyeBatchViewV1 writable{}; writable.StructSize = sizeof(writable);
                    if (!access.Borrow(access.Header.Context, lane.Grant, &writable, &e)) { accepted->EndWithoutExecutor(); throw std::runtime_error(e.Code); }
                    auto& frame = *static_cast<Frame*>(writable.WriteData);
                    for (std::size_t i = 0; i < frame.size(); ++i) frame[i] = Value(lane.Index, 2, i);
                    if (!access.ReleaseBorrow(access.Header.Context, writable.Borrow, &e)) { accepted->EndWithoutExecutor(); throw std::runtime_error(e.Code); }
                    TriggerTrace("source-v2", lane.Index, 2);
                    if (Mode("admission-launch-failure")) accepted->EndWithoutExecutor();
                    else {
                        accepted->Queue = dispatch_queue_create("tye.snapshot.fixture", DISPATCH_QUEUE_SERIAL);
                        accepted->Group = dispatch_group_create();
                        if (!accepted->Queue || !accepted->Group) { accepted->EndWithoutExecutor(); throw std::runtime_error("queue allocation"); }
                        dispatch_group_async_f(accepted->Group, accepted->Queue, accepted, Source::Run);
                        accepted->State.store(1, std::memory_order_release);
                        if (Mode("cancel")) Check(work.WorkCancel(work.Context, lane.Token, TYE_ABI_ASYNC_CANCEL_EXPLICIT, &e), e.Code);
                    }
                }
            }
            out.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "snapshot producer: %s\n", e.what()); out.Code = {"snapshot.producer", 17}; out.Message = {"fixture failed", 14}; }
        return out;
    }
    static TyeAbiCommandResult Consume(void* p, const TyeAbiCommandRunHostApi* host) noexcept {
        auto& lane = *static_cast<Lane*>(p); TyeAbiCommandResult out{}; out.StructSize = sizeof(out); out.Status = TYE_ABI_COMMAND_FAILURE;
        try {
            TyeAbiModuleError e{}; TyeTriggerOccurrenceHostV1 occurrences{}; TyeAbiAsyncWorkHostApi work{};
            Check(Query(host->Extensions, TYE_TRIGGER_OCCURRENCE_INTERFACE_ID, TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH, occurrences, &e), e.Code);
            Check(Query(host->Extensions, TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID, TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH, work, &e), e.Code);
            TyeAbiAsyncTriggerView view{}; view.StructSize = sizeof(view); TyeAbiAsyncTriggerClaim claim{};
            Check(occurrences.Query(occurrences.Header.Context, TEST_TRIGGER + lane.Index, &view, &e), e.Code);
            Check(work.TriggerClaim(work.Context, TEST_TRIGGER + lane.Index, view.Sequence, &claim, &e), e.Code);
            const auto terminal = lane.Targets || Mode("admission-launch-failure") ? TYE_ABI_ASYNC_TERMINAL_FAILED :
                Mode("cancel") ? TYE_ABI_ASYNC_TERMINAL_CANCELLED : TYE_ABI_ASYNC_TERMINAL_COMPLETED;
            Check(view.Terminal == terminal, "snapshot terminal");
            if (terminal == TYE_ABI_ASYNC_TERMINAL_COMPLETED) {
                TyeAbiAsyncResultView result{}; result.StructSize = sizeof(result);
                Check(work.ResultBorrow(work.Context, view.Result, &host->Execution, ResultType, 1, &result, &e), e.Code);
                Summary value{}; Check(result.Size == sizeof(value), "summary size"); std::memcpy(&value, result.Data, sizeof(value));
                std::uint64_t sum = 0; for (std::size_t i = 0; i < 16384; ++i) sum += Value(lane.Index, 1, i);
                Check(value.Version == 1 && value.Length == sizeof(Frame) && value.Checksum == sum && value.Status == 1, "snapshot summary");
                Check(work.ResultRelease(work.Context, result.Borrow, &e), e.Code);
            }
            Check(work.TriggerCommit(work.Context, claim, &e), e.Code);
            TriggerTrace("target", lane.Index, ++lane.Targets); out.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "snapshot target: %s\n", e.what()); out.Code = {"snapshot.target", 15}; out.Message = {"fixture failed", 14}; }
        return out;
    }
public:
    explicit Control(const abi::ObjectHostContext& h) : Owner{{h.Owner.Index, h.Owner.Generation}, h.CodeGeneration} {
        Host = {sizeof(Host), 1, TYE_PLAN_HOST_HASH, 700, 0, {"Snapshot", 8}, TYE_ABI_EXECUTION_ANY_WORKER, 0};
        for (unsigned i = 0; i < 2; ++i) {
            Refs[i] = {700, 800 + i};
            Points[i] = {sizeof(TyePlanPointV1), 1, TYE_PLAN_POINT_HASH, Refs[i], i ? TyeAbiStringView{"second", 6} : TyeAbiStringView{"first", 5}, nullptr, 0, 0, nullptr};
            for (unsigned j = 0; j < 2; ++j) {
                auto& c = Commands[2*i+j]; c.StructSize = sizeof(c); c.DescriptorVersion = TYE_PLAN_COMMAND_VERSION; c.ContractHash = TYE_PLAN_COMMAND_HASH;
                c.Identity = {700, 2*i+j+1, 1}; c.Name = {"SnapshotCommand", 15}; c.Context = &Lanes[i];
                c.Bind = j ? BindTarget : Bind; c.Run = j ? Consume : Produce;
                if (j) { c.After = &Refs[i]; c.AfterCount = 1; } else { c.Before = &Refs[i]; c.BeforeCount = 1; }
            }
            Targets[i] = {sizeof(TyePlanTargetV1), 1, TYE_PLAN_TARGET_HASH, Commands[2*i+1].Identity, 1, 0};
            Triggers[i] = {sizeof(TyePlanTriggerV1), 1, TYE_PLAN_TRIGGER_HASH, 700, TEST_TRIGGER+i+1, Commands[2*i].Identity, Refs[i], &Targets[i], 1, 1};
        }
    }
    std::uint32_t BindCAbi(const TyeAbiObjectHostContext& host, TyeAbiModuleError* e) noexcept {
        try {
            TyeAccessProviderV1 api{}; if (!Query(host.Extensions, TYE_ACCESS_PROVIDER_INTERFACE_ID, TYE_ACCESS_PROVIDER_CONTRACT_HASH, api, e)) return 0;
            auto domain = std::make_unique<Domain>(); domain->Owner = Owner;
            for (unsigned lane = 1; lane <= 2; ++lane) for (std::size_t i = 0; i < 16384; ++i) domain->Frames[lane-1][i] = Value(lane, 1, i);
            std::array<TyeAccessRangeV1, 2> ranges{{{0, sizeof(Frame)}, {sizeof(Frame), 2*sizeof(Frame)}}};
            TyeNativeBackingV1 b{}; b.StructSize = sizeof(b); b.PartitionCount = 2; b.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
            b.LayoutRevision = 1; b.ByteExtent = 2*sizeof(Frame); b.Alignment = alignof(Frame); b.Base = domain->Frames.data();
            b.Partitions = ranges.data(); b.StorageOwner = domain.get(); b.DropStorageOwner = [](void* p) { delete static_cast<Domain*>(p); };
            b.Authorize = [](const void* p, const TyeAccessConsumerV1* c, std::uint32_t part) -> std::uint32_t {
                return c && part < 2 && !std::memcmp(&static_cast<const Domain*>(p)->Owner, &c->Owner, sizeof(c->Owner));
            };
            if (!api.RegisterNative(api.Header.Context, &b, &Backing, e)) return 0;
            domain.release(); return 1;
        } catch (...) { return 0; }
    }
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& source, TyeAbiModuleError*) noexcept {
        source = {}; source.Header = {sizeof(source), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};
        source.Snapshot = [](void* p, std::uint32_t v, std::uint64_t hash, TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || v != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
            auto& s = *static_cast<Control*>(p); *out = {}; out->StructSize = sizeof(*out); out->InterfaceVersion = 1; out->ContractHash = hash;
            out->Revision = 1; out->Name = {"Snapshot", 8}; out->Hosts = &s.Host; out->HostCount = 1;
            out->Commands = s.Commands.data(); out->CommandCount = 4; out->Points = s.Points.data(); out->PointCount = 2;
            out->Triggers = s.Triggers.data(); out->TriggerCount = 2; return 1;
        }; source.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> Services{};
constexpr std::array<abi::DataTypeDescriptor, 0> Data{};
constexpr std::array Controls{abi::MakeHostInjectedControlDescriptor<Control>(MakeTypeId("test.snapshot.control"), {"Snapshot", 8}, UINT64_C(0x1947624))};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
constexpr std::array<abi::StringView, 6> Required{{{"work-token", 10}, {"trigger", 7}, {"completion-adapter", 18}, {"trigger-occurrence", 18}, {"result-borrow", 13}, {"access-grant", 12}}};
const auto Descriptor = [] {
    auto d = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary, {"test.snapshot", 13}, {"Snapshot", 8}, {"1.0.0", 5},
        Dependencies, Services, Data, Controls, Launchers, Loaders, Capabilities);
    d.AsyncPresent = 1; d.Async = abi::MakeDefaultAsyncCapability(); d.Async.RequiredFeatures = Required.data(); d.Async.RequiredFeatureCount = Required.size();
    d.Async.SynchronousFallback = 0; d.Async.MaxAdmittedTasks = 8; d.Async.MaxExecutingTasks = 2; d.Async.MaxNestedDepth = 2;
    d.Async.WorkBudgetBytes = 512 * 1024; d.Async.ResultBudgetBytes = 256;
    static const auto requests = abi::AuthorHostRequests(d.Async); d.HostRequests = requests.data(); d.HostRequestCount = requests.size(); return d;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

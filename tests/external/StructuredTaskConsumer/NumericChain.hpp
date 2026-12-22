// Consumer-owned domain adapter. Only installed public tables cross the boundary.
namespace numeric {
constexpr unsigned Count = 4096;
bool Enabled() { const auto* m = AccessMode(); return m && !std::strncmp(m, "numeric-", 8); }
bool Single() { return !std::strcmp(AccessMode(), "numeric-single"); }
bool CancelMode() { return !std::strcmp(AccessMode(), "numeric-cancel"); }
enum Call { Query, Begin, Submit, Join, Borrow, ReleaseBorrow, Reclaim, Release, Cancel, Status, CallCount };
struct Observation {
    std::array<std::atomic<unsigned>, CallCount> Calls{};
    std::atomic<unsigned> Live{0}, Created{0}, Dropped{0}, Entered{0}, Active{0}, Peak{0};
    std::atomic<bool> Start{false};
    std::array<std::atomic<std::int64_t>, 2> Entry{}, Exit{};
};
using Clock = std::chrono::steady_clock;
std::int64_t Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
template<class Predicate> void Wait(Predicate predicate) {
    const auto until = Clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        Check(Clock::now() < until, "numeric bounded wait expired");
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
}
struct Payload {
    std::shared_ptr<Observation> Seen;
    std::array<TyeAccessGrant, 2> Grants{};
    unsigned Part = 0, Kind = 0; // parent, transform, reduction, cancellation waiter
    std::uint64_t Sum = 0;
    Payload(std::shared_ptr<Observation> seen, std::array<TyeAccessGrant, 2> grants, unsigned part, unsigned kind)
        : Seen(std::move(seen)), Grants(grants), Part(part), Kind(kind) { ++Seen->Live; ++Seen->Created; }
    ~Payload() { --Seen->Live; ++Seen->Dropped; }
};
void TYE_ABI_CALL Drop(void* p) { delete static_cast<Payload*>(p); }
std::uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2*) noexcept;
struct Batch {
    const TyeAccessRunV1& Api;
    Observation& Seen;
    TyeBatchViewV1 View{};
    Batch(const TyeAccessRunV1& api, Observation& seen, TyeAccessGrant grant) : Api(api), Seen(seen) {
        TyeAbiModuleError error{}; View.StructSize = sizeof(View); ++Seen.Calls[Borrow];
        Check(Api.Borrow(Api.Header.Context, grant, &View, &error), error.Code);
    }
    void Close() {
        TyeAbiModuleError error{}; ++Seen.Calls[ReleaseBorrow];
        Check(Api.ReleaseBorrow(Api.Header.Context, View.Borrow, &error), error.Code); View.Borrow = {};
    }
    ~Batch() {
        if (View.Borrow.Generation) { TyeAbiModuleError e{}; ++Seen.Calls[ReleaseBorrow]; Api.ReleaseBorrow(Api.Header.Context, View.Borrow, &e); }
    }
};
struct Group {
    const TyeStructuredTaskHostV2& Api;
    Observation& Seen;
    TyeTaskGroup Handle{};
    Group(const TyeStructuredTaskHostV2& api, Observation& seen, const TyeGrantUseV1* uses,
        unsigned count, TyeTaskGroup parent = {}) : Api(api), Seen(seen) {
        TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.Parent = parent;
        request.AccessMode = TYE_TASK_GRANTED_ACCESS; request.Access = uses; request.AccessCount = count;
        TyeAbiModuleError error{}; ++Seen.Calls[Begin];
        Check(Api.Begin(Api.Header.Context, &request, &Handle, &error), error.Code);
    }
    bool Put(std::unique_ptr<Payload>& payload, const TyeGrantUseV1* uses, unsigned count,
        TyeAbiTaskHandle& task, std::uint64_t budget, TyeAbiModuleError& error) {
        TyeTaskRequestV2 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
        request.Access = uses; request.AccessCount = count; request.Invoke = &Invoke;
        request.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.get(), &Drop, budget};
        ++Seen.Calls[Submit];
        if (!Api.Submit(Api.Header.Context, Handle, &request, &task, &error)) return false;
        payload.release(); return true;
    }
    bool WaitAll() {
        TyeAbiModuleError error{}; ++Seen.Calls[Join];
        return Api.Join(Api.Header.Context, Handle, UINT64_C(5000000000), &error) != 0;
    }
    std::unique_ptr<Payload> TakePayload(TyeAbiTaskHandle task, unsigned outcome) {
        TyeTaskReclaimV1 result{}; result.StructSize = sizeof(result); TyeAbiModuleError error{};
        ++Seen.Calls[Reclaim]; Check(Api.ReclaimPayload(Api.Header.Context, task, &result, &error), error.Code);
        std::unique_ptr<Payload> payload(static_cast<Payload*>(result.Payload.Object));
        Check(result.Payload.Drop == &Drop && result.Status == outcome, "numeric terminal/owner mismatch"); return payload;
    }
    void Close() {
        TyeAbiModuleError error{}; ++Seen.Calls[Release];
        Check(Api.ReleaseGroup(Api.Header.Context, Handle, &error), error.Code); Handle = {};
    }
    ~Group() {
        if (!Handle.Generation) return;
        TyeAbiModuleError error{}; ++Seen.Calls[Cancel]; Api.Cancel(Api.Header.Context, Handle, TYE_TASK_CANCEL_EXPLICIT, &error);
        ++Seen.Calls[Release]; Api.ReleaseGroup(Api.Header.Context, Handle, &error);
        // Original callback Finish retains any still-running descendant and owner.
    }
};
std::uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2* invocation) noexcept {
    try {
        auto& p = *static_cast<Payload*>(invocation->Payload); auto& seen = *p.Seen;
        Check(invocation->Tasks && invocation->Access, "numeric missing delegated interfaces");
        auto cancelled = [&] { return invocation->Cancellation.IsCancellationRequested(invocation->Cancellation.Context) != 0; };
        if (p.Kind == 3) {
            Batch batch(*invocation->Access, seen, p.Grants[p.Part]);
            ++seen.Entered; Wait(cancelled); batch.Close(); return TYE_TASK_CANCELLED;
        }
        if (p.Kind == 0) {
            Wait([&] { return seen.Start.load() || cancelled(); });
            if (cancelled()) return TYE_TASK_CANCELLED;
            TyeGrantUseV1 use{p.Grants[p.Part], TYE_ABI_ACCESS_WRITE, 0};
            Group child(*invocation->Tasks, seen, &use, 1, invocation->Self.Group);
            auto payload = std::make_unique<Payload>(p.Seen, p.Grants, p.Part, 1);
            TyeAbiTaskHandle task{}; TyeAbiModuleError error{};
            Check(child.Put(payload, &use, 1, task, sizeof(Payload), error), error.Code);
            Check(child.WaitAll(), "numeric nested Join failed");
            auto output = child.TakePayload(task, TYE_TASK_SUCCESS); p.Sum = output->Sum;
            output.reset(); child.Close(); return TYE_TASK_SUCCESS;
        }
        if (p.Kind == 1) {
            Batch batch(*invocation->Access, seen, p.Grants[p.Part]);
            Check(batch.View.ByteExtent == Count * sizeof(std::uint64_t) && batch.View.WriteData, "numeric chunk layout");
            seen.Entry[p.Part] = Now();
            const auto active = ++seen.Active;
            auto peak = seen.Peak.load(); while (peak < active && !seen.Peak.compare_exchange_weak(peak, active)) {}
            ++seen.Entered;
            if (!Single()) Wait([&] { return seen.Entered.load() == 2 || cancelled(); });
            auto* values = static_cast<std::uint64_t*>(batch.View.WriteData);
            for (unsigned i = 0; i != Count; ++i) { values[i] = values[i] * 3 + 7; p.Sum += values[i]; }
            seen.Exit[p.Part] = Now(); --seen.Active; batch.Close();
            return cancelled() ? TYE_TASK_CANCELLED : TYE_TASK_SUCCESS;
        }
        Check(p.Kind == 2, "unknown numeric job");
        for (unsigned part = 0; part != 2; ++part) {
            Batch batch(*invocation->Access, seen, p.Grants[part]);
            Check(!batch.View.WriteData && batch.View.ByteExtent == Count * sizeof(std::uint64_t), "reduction read-only subset");
            const auto* values = static_cast<const std::uint64_t*>(batch.View.ReadData);
            for (unsigned i = 0; i != Count; ++i) p.Sum += values[i];
            batch.Close();
        }
        return cancelled() ? TYE_TASK_CANCELLED : TYE_TASK_SUCCESS;
    } catch (const std::exception& error) { std::fprintf(stderr, "numeric task: %s\n", error.what()); return TYE_TASK_FAILED; }
}
class Control {
    struct Storage { std::array<std::uint64_t, Count * 2> Values{}; TyeAbiGenerationOwner Owner{}; };
    TyeAbiGenerationOwner Owner{};
    TyeAccessProviderV1 Provider{};
    TyeBacking Root{};
    std::array<TyeAccessGrant, 2> Writes{}, Reads{};
    TyeAccessGrant Structure{};
    TyePlanCommandV2 Command{};
    TyePlanHostV1 PlanHost{};
    bool Done = false;
    static std::uint32_t Bind(void* opaque, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) noexcept {
        auto& self = *static_cast<Control*>(opaque); TyeAccessBindV1 api{};
        if (!QueryTable(host->Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, api, error)) return 0;
        TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = self.Root;
        request.LayoutRevision = 1; request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        for (unsigned i = 0; i != 2; ++i) {
            request.PartitionOrdinal = i; request.Mode = TYE_ABI_ACCESS_WRITE;
            if (!api.Bind(api.Header.Context, &request, &self.Writes[i], error)) return 0;
            request.Mode = TYE_ABI_ACCESS_READ;
            if (!api.Bind(api.Header.Context, &request, &self.Reads[i], error)) return 0;
        }
        request.PartitionOrdinal = 0; request.Mode = TYE_ACCESS_STRUCTURE_WRITE;
        return api.Bind(api.Header.Context, &request, &self.Structure, error);
    }
    static TyeAbiCommandResult Run(void* opaque, const TyeAbiCommandRunHostApi* host) noexcept {
        auto& self = *static_cast<Control*>(opaque);
        TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_FAILURE;
        try {
            if (self.Done) { result.Status = TYE_ABI_COMMAND_SUCCESS; return result; }
            const auto started = Now(); auto seen = std::make_shared<Observation>();
            TyeAccessRunV1 access{}; TyeStructuredTaskHostV2 api{}; TyeAbiModuleError error{};
            seen->Calls[Query] += 2;
            Check(QueryTable(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &error), error.Code);
            Check(QueryTable(host->Extensions, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, api, &error), error.Code);
            std::array<TyeGrantUseV1, 2> uses{{{self.Writes[0], TYE_ABI_ACCESS_WRITE, 0}, {self.Writes[1], TYE_ABI_ACCESS_WRITE, 0}}};
            // Observe the original shared Work ledger through public admission.
            // Bounded calibration avoids assuming an unpublished group base charge.
            auto reserve = [&](std::uint64_t bytes) {
                TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request);
                request.AccessMode = TYE_TASK_GRANTED_ACCESS; request.Access = uses.data(); request.AccessCount = 2;
                request.ExtraBudgetBytes = bytes; TyeTaskGroup handle{}; const auto original = handle;
                ++seen->Calls[Begin];
                if (!api.Begin(api.Header.Context, &request, &handle, &error)) {
                    Check(!std::memcmp(&handle, &original, sizeof(handle)), "budget probe mutated rejected group");
                    return false;
                }
                ++seen->Calls[Join]; Check(api.Join(api.Header.Context, handle, UINT64_C(5000000000), &error), error.Code);
                ++seen->Calls[Release]; Check(api.ReleaseGroup(api.Header.Context, handle, &error), error.Code); return true;
            };
            std::uint64_t low = 0, high = 16384;
            Check(reserve(0) && !reserve(high), "numeric finite budget probe bounds");
            while (low + 1 < high) { const auto mid = low + (high - low) / 2; if (reserve(mid)) low = mid; else high = mid; }
            Check(low > 0, "numeric no available Work bytes");
            unsigned remaining = 2, abandoned = 0, published = 0, refused = 0;
            std::uint64_t sum = 0;
            {
                Group group(api, *seen, uses.data(), 2);
                // Same-domain read/write and whole-root structural delegation are
                // rejected by the real admission ledger, not by a local mock.
                const std::array<TyeGrantUseV1, 3> conflicts{{{self.Reads[0], TYE_ABI_ACCESS_READ, 0},
                    {self.Reads[1], TYE_ABI_ACCESS_READ, 0}, {self.Structure, TYE_ABI_ACCESS_WRITE, 0}}};
                for (const auto use : conflicts) {
                    TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
                    request.Access = &use; request.AccessCount = 1;
                    TyeTaskGroup other{17, 19, 23}; const auto before = other; ++seen->Calls[Begin];
                    Check(!api.Begin(api.Header.Context, &request, &other, &error) &&
                        !std::strcmp(error.Code, "access.range_delegated") && !std::memcmp(&other, &before, sizeof(other)), "numeric sibling conflict not rejected");
                    ++refused;
                }
                std::array<TyeAbiTaskHandle, 2> tasks{};
                for (unsigned part = 0; part != 2; ++part) {
                    auto payload = std::make_unique<Payload>(seen, self.Writes, part, CancelMode() ? 3 : 0);
                    auto* pointer = payload.get(); TyeAbiTaskHandle rejected{}; const auto before = rejected;
                    Check(!group.Put(payload, &uses[part], 1, rejected, UINT64_MAX, error) && payload.get() == pointer &&
                        !std::memcmp(&before, &rejected, sizeof(before)), "numeric budget rejection moved payload"); ++refused;
                    Check(group.Put(payload, &uses[part], 1, tasks[part], sizeof(Payload), error), error.Code);
                    if (part == 0) {
                        auto duplicate = std::make_unique<Payload>(seen, self.Writes, 0, 1);
                        auto* retained = duplicate.get(); TyeAbiTaskHandle denied{}; const auto original = denied;
                        TyeGrantUseV1 readSame{self.Writes[0], TYE_ABI_ACCESS_READ, 0};
                        Check(!group.Put(duplicate, &readSame, 1, denied, sizeof(Payload), error) &&
                            !std::strcmp(error.Code, "access.range_delegated") && duplicate.get() == retained &&
                            !std::memcmp(&original, &denied, sizeof(denied)), "conflicting Task Submit transferred payload"); ++refused;
                    }
                }
                seen->Start = true;
                if (CancelMode()) {
                    Wait([&] { return seen->Entered.load() >= 1; }); ++seen->Calls[Cancel];
                    Check(api.Cancel(api.Header.Context, group.Handle, TYE_TASK_CANCEL_EXPLICIT, &error), error.Code);
                    Check(!group.WaitAll(), "cancelled algorithm reported success");
                } else Check(group.WaitAll(), "numeric parent Join failed");
                TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status); ++seen->Calls[Status];
                Check(api.Query(api.Header.Context, group.Handle, &status, &error) && status.PhysicallyExited == 2 &&
                    status.Running == 0 && status.Queued == 0, "numeric Join did not close physical users");
                for (auto task : tasks) {
                    auto output = group.TakePayload(task, CancelMode() ? TYE_TASK_CANCELLED : TYE_TASK_SUCCESS);
                    if (CancelMode()) ++abandoned; else { sum += output->Sum; --remaining; }
                }
                group.Close();
            }
            if (!CancelMode()) {
                Check(remaining == 0, "reduction scheduled before dependencies ready");
                std::array<TyeGrantUseV1, 2> reads{{{self.Reads[0], TYE_ABI_ACCESS_READ, 0}, {self.Reads[1], TYE_ABI_ACCESS_READ, 0}}};
                Group reduction(api, *seen, reads.data(), 2);
                auto payload = std::make_unique<Payload>(seen, self.Reads, 0, 2); TyeAbiTaskHandle task{};
                Check(reduction.Put(payload, reads.data(), 2, task, sizeof(Payload), error), error.Code);
                Check(reduction.WaitAll(), "numeric reduction Join");
                auto output = reduction.TakePayload(task, TYE_TASK_SUCCESS); Check(output->Sum == sum, "block/reducer mismatch");
                ++published; output.reset(); reduction.Close();
            }
            std::uint64_t reference = 0;
            for (unsigned part = 0; part != 2; ++part) {
                Batch batch(access, *seen, self.Reads[part]);
                const auto* values = static_cast<const std::uint64_t*>(batch.View.ReadData);
                for (unsigned i = 0; i != Count; ++i) {
                    const auto initial = std::uint64_t(part * Count + i + 1);
                    const auto expected = CancelMode() ? initial : initial + initial + initial + 7;
                    Check(values[i] == expected, "numeric independent serial element mismatch"); reference += expected;
                }
                batch.Close();
            }
            if (CancelMode()) Check(published == 0 && remaining == 2 && abandoned == 2, "cancel advanced dependency success");
            else {
                Check(published == 1 && sum == reference, "numeric independent final reduction mismatch");
                if (!Single()) Check(seen->Peak == 2 && seen->Entry[0] < seen->Exit[1] && seen->Entry[1] < seen->Exit[0],
                    "disjoint transform callbacks did not overlap");
                else Check(seen->Peak == 1, "single worker exceeded one executing leaf");
            }
            Check(seen->Live == 0 && seen->Created == seen->Dropped, "numeric job owners not returned");
            // Isolate each partition: rejecting structure against the combined
            // set alone would not detect an implementation covering only block 0.
            for (const auto& use : uses) {
                Group part(api, *seen, &use, 1);
                TyeGrantUseV1 structure{self.Structure, TYE_ABI_ACCESS_WRITE, 0};
                TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
                request.Access = &structure; request.AccessCount = 1; TyeTaskGroup denied{};
                ++seen->Calls[Begin];
                Check(!api.Begin(api.Header.Context, &request, &denied, &error) &&
                    !std::strcmp(error.Code, "access.range_delegated") && !denied.Generation,
                    "structure failed to exclude an individual partition"); ++refused;
                Check(part.WaitAll(), "empty partition group Join"); part.Close();
            }
            {
                Batch structure(access, *seen, self.Structure);
                Check(structure.View.WriteData && structure.View.ByteExtent == Count * 16,
                    "whole-root access not restored after physical task exit"); structure.Close();
            }
            Check(reserve(low) && !reserve(high), "numeric Work budget did not return to original admission capacity");
            auto* file = std::fopen(std::getenv("TYE_TEST_STRUCTURED_TRACE"), "ab"); Check(file, "numeric trace");
            std::fprintf(file, "numeric %u %llu\n", refused, (unsigned long long)(CancelMode() ? 0 : sum)); std::fclose(file);
            std::printf("numeric mode=%s elements=%u remaining=%u abandoned=%u published=%u jobs=%u/%u peak=%u interval0=%lld:%lld interval1=%lld:%lld batch_ns=%lld calls=",
                AccessMode(), Count * 2, remaining, abandoned, published, seen->Created.load(), seen->Dropped.load(), seen->Peak.load(),
                (long long)seen->Entry[0].load(), (long long)seen->Exit[0].load(), (long long)seen->Entry[1].load(), (long long)seen->Exit[1].load(), (long long)(Now() - started));
            for (auto& call : seen->Calls) std::printf("%u,", call.load());
            std::printf(" restored_work_extra=%llu\n", (unsigned long long)low);
            self.Done = true; result.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "numeric command: %s\n", error.what());
            result.Code = {"test.numeric.failed", 19}; result.Message = {"Numeric batch failed", 20};
        }
        return result;
    }
public:
    explicit Control(const abi::ObjectHostContext& host) : Owner{{host.Owner.Index, host.Owner.Generation}, host.CodeGeneration} {
        Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
        Command.ContractHash = TYE_PLAN_COMMAND_HASH; Command.Identity = {MakeTypeId("test.numeric.command"), 0, 1};
        Command.Name = {"Numeric.Run", 11}; Command.Context = this; Command.Bind = &Bind; Command.Run = &Run;
    }
    std::uint32_t BindCAbi(const TyeAbiObjectHostContext& host, TyeAbiModuleError* error) noexcept {
        if (!Enabled()) return 1;
        try {
            if (!QueryTable(host.Extensions, TYE_ACCESS_PROVIDER_INTERFACE_ID, TYE_ACCESS_PROVIDER_CONTRACT_HASH, Provider, error)) return 0;
            auto storage = std::make_unique<Storage>(); storage->Owner = Owner;
            for (unsigned i = 0; i != Count * 2; ++i) storage->Values[i] = i + 1;
            const std::array<TyeAccessRangeV1, 2> ranges{{{0, Count * 8}, {Count * 8, Count * 16}}};
            TyeNativeBackingV1 backing{}; backing.StructSize = sizeof(backing); backing.PartitionCount = 2;
            backing.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT; backing.LayoutRevision = 1;
            backing.ByteExtent = sizeof(storage->Values); backing.Alignment = alignof(std::uint64_t);
            backing.Base = storage->Values.data(); backing.Partitions = ranges.data(); backing.StorageOwner = storage.get();
            backing.DropStorageOwner = [](void* p) { delete static_cast<Storage*>(p); AccessTrace("numeric-drop", 1, 0); };
            backing.Authorize = [](const void* p, const TyeAccessConsumerV1* consumer, std::uint32_t part) -> std::uint32_t {
                return consumer && part < 2 && !std::memcmp(&static_cast<const Storage*>(p)->Owner, &consumer->Owner, sizeof(consumer->Owner));
            };
            if (!Provider.RegisterNative(Provider.Header.Context, &backing, &Root, error)) return 0;
            storage.release(); return 1;
        } catch (...) { return 0; }
    }
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& host, TyeAbiModuleError*) noexcept {
        host = {}; host.Header = {sizeof(host), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};

        host.Snapshot = [](void* opaque, std::uint32_t version, std::uint64_t hash, TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
            auto& self = *static_cast<Control*>(opaque); *out = {}; out->StructSize = sizeof(*out);
            out->InterfaceVersion = 1; out->ContractHash = TYE_PLAN_VIEW_HASH;
            out->Revision = 1; out->Name = {"Numeric", 7}; self.PlanHost = {sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH,
                self.Command.Identity.Host, 0, out->Name, TYE_ABI_EXECUTION_ANY_WORKER, 0};
            out->Hosts = &self.PlanHost; out->HostCount = 1;
            out->Commands = &self.Command; out->CommandCount = Enabled() ? 1 : 0; return 1;
        };
        host.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
}

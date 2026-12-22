#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeDiagnosticSnapshot.hpp>

#include <algorithm>
#include <cstdio>
#include <charconv>
#include <memory_resource>
#include <string_view>
#include <utility>

namespace tye {
namespace {

class JsonWriter final {
public:
    explicit JsonWriter(std::pmr::memory_resource* resource = std::pmr::get_default_resource()) : _text(resource), _stack(resource) {}
    void Decimal(std::string_view name, std::uint64_t value) {
        char bytes[32]; const auto result = std::to_chars(bytes, bytes + sizeof(bytes), value);
        String(name, std::string_view(bytes, result.ptr - bytes));
    }
    void BeginRoot() {
        _text.push_back('{');
        _stack.push_back(Context{Kind::Object, true});
    }
    void EndRoot() { EndObject(); }

    void BeginObject(std::string_view name) {
        MemberPrefix(name);
        _text.push_back('{');
        _stack.push_back(Context{Kind::Object, true});
    }
    void BeginObjectValue() {
        ValuePrefix();
        _text.push_back('{');
        _stack.push_back(Context{Kind::Object, true});
    }
    void EndObject() {
        _text.push_back('}');
        _stack.pop_back();
    }
    void BeginArray(std::string_view name) {
        MemberPrefix(name);
        _text.push_back('[');
        _stack.push_back(Context{Kind::Array, true});
    }
    void EndArray() {
        _text.push_back(']');
        _stack.pop_back();
    }
    void String(std::string_view name, std::string_view value) {
        MemberPrefix(name);
        AppendQuoted(value);
    }
    void UInt(std::string_view name, std::uint64_t value) {
        MemberPrefix(name);
        _text += std::to_string(value);
    }
    void UIntValue(std::uint64_t value) {
        ValuePrefix();
        _text += std::to_string(value);
    }
    void StringValue(std::string_view value) {
        ValuePrefix();
        AppendQuoted(value);
    }
    void Boolean(std::string_view name, bool value) {
        MemberPrefix(name);
        _text += value ? "true" : "false";
    }
    void Null(std::string_view name) {
        MemberPrefix(name);
        _text += "null";
    }

    // The returned artifact is caller-owned; temporary formatting buffers are
    // Diagnostic PMR storage when execution diagnostics is enabled.
    [[nodiscard]] std::string Finish() && { return std::string(_text.data(), _text.size()); }

private:
    enum class Kind : std::uint8_t { Object, Array };
    struct Context final {
        Kind Type;
        bool First;
    };

    void MemberPrefix(std::string_view name) {
        auto& context = _stack.back();
        if (!context.First) _text.push_back(',');
        context.First = false;
        AppendQuoted(name);
        _text.push_back(':');
    }
    void ValuePrefix() {
        auto& context = _stack.back();
        if (!context.First) _text.push_back(',');
        context.First = false;
    }
    void AppendQuoted(std::string_view value) {
        _text.push_back('"');
        for (const unsigned char character : value) {
            switch (character) {
                case '"': _text += "\\\""; break;
                case '\\': _text += "\\\\"; break;
                case '\b': _text += "\\b"; break;
                case '\f': _text += "\\f"; break;
                case '\n': _text += "\\n"; break;
                case '\r': _text += "\\r"; break;
                case '\t': _text += "\\t"; break;
                default:
                    if (character < 0x20u) {
                        char escaped[7]{};
                        std::snprintf(
                            escaped, sizeof(escaped), "\\u%04x", character);
                        _text += escaped;
                    } else {
                        _text.push_back(static_cast<char>(character));
                    }
                    break;
            }
        }
        _text.push_back('"');
    }

    std::pmr::string _text;
    std::pmr::vector<Context> _stack;
};

std::string_view AvailabilityName(HostDiagnosticAvailability value) noexcept {
    switch (value) {
        case HostDiagnosticAvailability::Available: return "available";
        case HostDiagnosticAvailability::Disabled: return "disabled";
        case HostDiagnosticAvailability::Unavailable: return "unavailable";
    }
    return "unavailable";
}

std::string_view GraphStateName(DiagnosticGraphState value) noexcept {
    switch (value) {
        case DiagnosticGraphState::Active: return "active";
        case DiagnosticGraphState::Candidate: return "candidate";
        case DiagnosticGraphState::Blocked: return "blocked";
        case DiagnosticGraphState::Failed: return "failed";
        case DiagnosticGraphState::Retired: return "retired";
    }
    return "failed";
}

std::string_view RuntimeStateName(RuntimeChangeState value) noexcept {
    switch (value) {
        case RuntimeChangeState::WaitingToCompile: return "waitingToCompile";
        case RuntimeChangeState::Compiling: return "compiling";
        case RuntimeChangeState::WaitingForLeases: return "waitingForLeases";
        case RuntimeChangeState::ReadyToPublish: return "readyToPublish";
        case RuntimeChangeState::Queued: return "queued";
        case RuntimeChangeState::Published: return "published";
        case RuntimeChangeState::Failed: return "failed";
        case RuntimeChangeState::Cancelled: return "cancelled";
    }
    return "failed";
}

std::string_view RuntimePriorityName(RuntimeRequestPriority value) noexcept {
    switch (value) {
        case RuntimeRequestPriority::Critical: return "critical";
        case RuntimeRequestPriority::Interactive: return "interactive";
        case RuntimeRequestPriority::Normal: return "normal";
        case RuntimeRequestPriority::Background: return "background";
    }
    return "invalid";
}

std::string_view RuntimeRetirementParticipantName(
    RuntimeRetirementParticipantKind value) noexcept {
    switch (value) {
        case RuntimeRetirementParticipantKind::AsyncExecution:
            return "asyncExecution";
        case RuntimeRetirementParticipantKind::WorkerArena:
            return "workerArena";
        case RuntimeRetirementParticipantKind::Control: return "control";
        case RuntimeRetirementParticipantKind::System: return "system";
        case RuntimeRetirementParticipantKind::Launcher: return "launcher";
    }
    return "invalid";
}

std::string_view BudgetSubsystemName(BudgetSubsystem value) noexcept {
    switch (value) {
        case BudgetSubsystem::Resource: return "resource";
        case BudgetSubsystem::Runtime: return "runtime";
        case BudgetSubsystem::Module: return "module";
        case BudgetSubsystem::Graph: return "graph";
        case BudgetSubsystem::Diagnostic: return "diagnostic";
        case BudgetSubsystem::Count: break;
    }
    return "invalid";
}

std::string_view BudgetValueKindName(BudgetValueKind value) noexcept {
    switch (value) {
        case BudgetValueKind::Known: return "known";
        case BudgetValueKind::Estimated: return "estimated";
        case BudgetValueKind::ExternalUnknown: return "externalUnknown";
        case BudgetValueKind::Unavailable: return "unavailable";
        case BudgetValueKind::Count: break;
    }
    return "invalid";
}

std::string_view BudgetCategoryName(
    BudgetAdmissionCategory value) noexcept {
    switch (value) {
        case BudgetAdmissionCategory::Ordinary: return "ordinary";
        case BudgetAdmissionCategory::Rollback: return "rollback";
        case BudgetAdmissionCategory::Stop: return "stop";
        case BudgetAdmissionCategory::DiagnosticCritical:
            return "diagnosticCritical";
        case BudgetAdmissionCategory::Retirement: return "retirement";
        case BudgetAdmissionCategory::Count: break;
    }
    return "invalid";
}

void WriteHandle(JsonWriter& output, std::string_view name, auto handle) {
    output.BeginObject(name);
    output.UInt("index", handle.Index);
    output.UInt("generation", handle.Generation);
    output.EndObject();
}

void WriteOwner(
    JsonWriter& output,
    std::string_view name,
    ModuleGenerationOwner owner) {
    output.BeginObject(name);
    WriteHandle(output, "module", owner.Module);
    output.UInt("codeGeneration", owner.CodeGeneration);
    output.EndObject();
}

void WritePlanUnitId(
    JsonWriter& output,
    std::string_view name,
    PlanUnitId id) {
    output.BeginObject(name);
    output.UInt("domain", id.Domain);
    output.UInt("provider", id.Provider);
    output.UInt("object", id.Object);
    output.EndObject();
}

void WriteExecutionNode(
    JsonWriter& output,
    std::string_view name,
    ExecutionNodeId node) {
    output.BeginObject(name);
    output.UInt("host", node.Origin.Host);
    output.UInt("slot", node.Origin.Slot);
    output.UInt("generation", node.Origin.Generation);
    output.UInt("expansion", node.ExpansionIndex);
    output.EndObject();
}

void WriteLogicalCommand(
    JsonWriter& output,
    std::string_view name,
    LogicalCommandId command) {
    output.BeginObject(name);
    output.UInt("host", command.Host);
    output.UInt("slot", command.Slot);
    output.UInt("generation", command.Generation);
    output.EndObject();
}

void WriteScopedCheckPoint(
    JsonWriter& output,
    std::string_view name,
    ScopedCheckPoint point) {
    output.BeginObject(name);
    output.UInt("host", point.Host);
    output.UInt("type", point.Point);
    output.EndObject();
}

void WriteBuildTicket(
    JsonWriter& output,
    std::string_view name,
    const auto& ticket) {
    output.BeginObject(name);
    output.UInt("requestGeneration", ticket.RequestGeneration);
    output.UInt("basePlanGeneration", ticket.BasePlanGeneration);
    output.UInt("topologyRevision", ticket.BaseVersion.TopologyRevision);
    output.UInt("bindingRevision", ticket.BaseVersion.BindingRevision);
    output.UInt("codeRevision", ticket.BaseVersion.CodeRevision);
    output.EndObject();
}

void WriteRuntimeTicket(
    JsonWriter& output,
    std::string_view name,
    RuntimeChangeTicket ticket) {
    output.BeginObject(name);
    output.UInt("requestGeneration", ticket.RequestGeneration);
    WriteHandle(output, "module", ticket.Module);
    WriteHandle(output, "world", ticket.World);
    output.EndObject();
}

void WriteError(
    JsonWriter& output,
    std::string_view name,
    const std::optional<Error>& error) {
    if (!error.has_value()) {
        output.Null(name);
        return;
    }
    output.BeginObject(name);
    output.String("code", error->Code());
    output.String("message", error->Message());
    output.EndObject();
}

void WriteModuleError(
    JsonWriter& output,
    std::string_view name,
    const abi::ModuleError& error) {
    const auto read = [](const char* text, std::size_t capacity) noexcept {
        return std::string_view(
            text,
            std::find(text, text + capacity, '\0') - text);
    };
    output.BeginObject(name);
    output.String("code", read(error.Code, sizeof(error.Code)));
    output.String("message", read(error.Message, sizeof(error.Message)));
    output.EndObject();
}

void WriteResourceBinding(
    JsonWriter& output,
    std::string_view name,
    const std::optional<ResourceBinding>& binding) {
    if (!binding.has_value()) {
        output.Null(name);
        return;
    }
    output.BeginObject(name);
    output.UInt("token", binding->Token);
    WriteOwner(output, "owner", binding->Owner);
    output.EndObject();
}

void WriteBudgetAccountFields(
    JsonWriter& output,
    const BudgetAccountSnapshot& account) {
    output.UInt("softLimit", account.Limits.SoftLimit);
    output.UInt("admissionLimit", account.Limits.AdmissionLimit);
    output.UInt("hardLimit", account.Limits.HardLimit);
    output.UInt("chargedBytes", account.ChargedBytes);
    output.UInt("reservedBytes", account.ReservedBytes);
    output.UInt("policyChargeBytes", account.PolicyChargeBytes);
    output.UInt("highWaterBytes", account.HighWaterBytes);
    output.UInt("softLimitCrossings", account.SoftLimitCrossings);
    output.UInt("admissionRejections", account.AdmissionRejections);
    output.UInt("hardLimitRejections", account.HardLimitRejections);
    output.BeginArray("categories");
    for (std::size_t index = 0;
         index < BudgetAdmissionCategoryCount;
         ++index) {
        output.BeginObjectValue();
        output.String(
            "category",
            BudgetCategoryName(
                static_cast<BudgetAdmissionCategory>(index)));
        output.UInt("bytes", account.CategoryBytes[index]);
        output.EndObject();
    }
    output.EndArray();
    output.BeginArray("values");
    for (std::size_t index = 0; index < BudgetValueKindCount; ++index) {
        const auto& value = account.Values[index];
        output.BeginObjectValue();
        output.String("kind", BudgetValueKindName(value.Kind));
        output.Boolean("hasByteValue", value.HasByteValue);
        output.UInt("bytes", value.Bytes);
        output.UInt("sources", value.Sources);
        output.EndObject();
    }
    output.EndArray();
}

std::string_view ExecutionAvailability(GraphDiagnosticAvailability value) noexcept {
    switch (value) {
        case GraphDiagnosticAvailability::Available: return "available";
        case GraphDiagnosticAvailability::Disabled: return "disabled";
        case GraphDiagnosticAvailability::Unavailable: return "unavailable";
    }
    return "unavailable";
}
template<class Enum, std::size_t N>
std::string_view DiagnosticEnum(Enum value, const char* const (&names)[N]) noexcept {
    const auto index = static_cast<std::size_t>(value);
    return index < N ? names[index] : "unknown";
}
void ExactNode(JsonWriter& out, std::string_view name, ExecutionNodeId node) {
    if (!node.IsValid()) { out.Null(name); return; }
    out.BeginObject(name); out.Decimal("host", node.Origin.Host); out.Decimal("slot", node.Origin.Slot);
    out.Decimal("generation", node.Origin.Generation); out.Decimal("expansion", node.ExpansionIndex); out.EndObject();
}
void ExactOwner(JsonWriter& out, ModuleGenerationOwner owner) {
    if (!owner.IsValid()) { out.Null("owner"); return; }
    out.BeginObject("owner"); out.Decimal("moduleIndex", owner.Module.Index);
    out.Decimal("moduleGeneration", owner.Module.Generation); out.Decimal("codeGeneration", owner.CodeGeneration); out.EndObject();
}
void ExactScope(JsonWriter& out, AsyncScopeIdentity scope) {
    if (!scope.IsValid()) { out.Null("scope"); return; }
    out.BeginObject("scope");
    out.String("kind", DiagnosticEnum(scope.Kind, {"invalid", "world", "static", "core"}));
    out.Decimal("identity", scope.Identity); out.Decimal("generation", scope.Generation); out.EndObject();
}
void ExactPoint(JsonWriter& out, std::string_view name, ScopedCheckPoint point) {
    if (!point.IsValid()) { out.Null(name); return; }
    out.BeginObject(name); out.Decimal("host", point.Host); out.Decimal("type", point.Point); out.EndObject();
}
void ExactHandle(JsonWriter& out, std::string_view name, const auto& handle) {
    if (!handle.IsValid()) { out.Null(name); return; }
    out.BeginObject(name); out.Decimal("provider", handle.Provider); out.Decimal("index", handle.Index);
    out.Decimal("generation", handle.Generation); out.EndObject();
}
void ExactOptionalIdentity(JsonWriter& out, std::string_view name, std::uint64_t value) {
    if (value == 0) out.Null(name); else out.Decimal(name, value);
}
void WriteCompiledGraph(JsonWriter& out, const CompiledGraphDiagnosticView& view) {
    out.BeginObjectValue(); ExactOptionalIdentity(out, "graph", view.Graph);
    out.String("availability", ExecutionAvailability(view.Availability)); out.String("reason", view.Reason);
    if (!view.Value) { out.EndObject(); return; }
    const auto& graph = *view.Value;
    const bool parallel = graph.Mode == ExecutionMode::Parallel;
    out.String("mode", parallel ? "parallel" : "strict_stable");
    out.Boolean("ordinaryBackendGraphScheduled", parallel);
    out.Decimal("orderFingerprint", graph.OrderFingerprint);
    out.BeginArray("nodes");
    for (const auto& node : graph.Nodes) {
        out.BeginObjectValue(); out.Decimal("id", node.Id); out.String("name", node.Name);
        out.String("kind", DiagnosticEnum(node.Kind, {"command", "check_point", "start", "terminal", "ready", "scheduler_bridge", "strict_dispatcher"}));
        out.String("layer", node.Kind == GraphDiagnosticNodeKind::Command ? "logical_callback" : "host_backend");
        out.Boolean("scheduledInMode", node.ExecutedInMode);
        out.String("affinity", node.Affinity == ExecutionAffinity::SchedulerThread ? "scheduler_thread" : "any_worker");
        out.String("placementKind", DiagnosticEnum(node.PlacementKind, {"any_worker", "scheduler_thread", "named"}));
        out.Decimal("placementRole", node.PlacementRole); out.Decimal("locationProvider", node.LocationProvider);
        out.Decimal("locationIndex", node.LocationIndex); out.Decimal("locationGeneration", node.LocationGeneration);
        ExactNode(out, "command", node.Command); ExactOwner(out, node.Owner); ExactPoint(out, "checkPoint", node.CheckPoint);
        out.BeginArray("scopes");
        for (auto scope : node.Scopes) { out.BeginObjectValue(); out.Decimal("domain", scope.Domain);
            out.Decimal("provider", scope.Provider); out.Decimal("object", scope.Object); out.EndObject(); }
        out.EndArray(); out.EndObject();
    }
    out.EndArray();
    const auto edges = [&](std::string_view name, const auto& values) {
        out.BeginArray(name);
        for (const auto& edge : values) {
            out.BeginObjectValue(); out.Decimal("from", edge.From); out.Decimal("to", edge.To);
            out.String("kind", edge.Kind == ExecutionEdgeKind::Dependency ? "dependency" : "ordering");
            out.BeginArray("reasons");
            constexpr const char* names[]{"declared", "check_point_order", "placement", "access_conflict", "backend_bridge", "backend_start", "backend_terminal"};
            for (unsigned i = 0; i < 7; ++i) if (edge.Reasons & (1u << i)) out.StringValue(names[i]);
            out.EndArray(); out.EndObject();
        }
        out.EndArray();
    };
    edges("logicalEdges", graph.LogicalEdges); edges("backendEdges", graph.BackendEdges);
    out.BeginArray("commandMapping");
    for (const auto& command : graph.Commands) {
        out.BeginObjectValue(); out.Decimal("commandNode", command.Command);
        out.Decimal("backendInput", command.BackendInput); out.Decimal("backendOutput", command.BackendOutput);
        out.String("dispatch", DiagnosticEnum(command.Dispatch, {"ready_callback", "scheduler_queue", "strict_dispatcher", "scheduler_direct", "named_location_queue", "named_location_strict"}));
        if (command.HasDispatchNode) out.Decimal("dispatchNode", command.DispatchNode); else out.Null("dispatchNode");
        out.EndObject();
    }
    out.EndArray(); out.BeginArray("strictOrder");
    for (auto node : graph.StrictOrder) { out.BeginObjectValue(); ExactNode(out, "command", node); out.EndObject(); }
    out.EndArray(); out.BeginArray("triggers");
    for (const auto& trigger : graph.Triggers) {
        out.BeginObjectValue(); out.Decimal("type", trigger.Trigger); ExactHandle(out, "binding", trigger.Binding);
        ExactOptionalIdentity(out, "sourceHost", trigger.SourceHost);
        ExactOwner(out, trigger.Owner); ExactScope(out, trigger.Scope); ExactNode(out, "producer", trigger.Producer);
        ExactPoint(out, "releaseCheckPoint", trigger.ReleaseCheckPoint); out.UInt("queueDepth", trigger.QueueDepth);
        out.BeginObject("compileIdentity"); ExactOptionalIdentity(out, "executionSet", trigger.ExecutionSet);
        ExactOptionalIdentity(out, "planGeneration", trigger.PlanGeneration); ExactOptionalIdentity(out, "partition", trigger.Partition); out.EndObject();
        out.BeginArray("targets");
        for (const auto& target : trigger.Targets) {
            out.BeginObjectValue(); ExactNode(out, "command", target.Target);
            out.String("activation", target.Activation == AsyncTargetActivationPolicy::RequireSuccess ? "require_success" : "observe_terminal"); out.EndObject();
        }
        out.EndArray(); out.EndObject();
    }
    out.EndArray(); out.EndObject();
}
void WriteExecutionDiagnostics(JsonWriter& out, const SchedulerDiagnosticSnapshot& snapshot) {
    out.BeginObject("executionDiagnostics"); out.UInt("formatVersion", 1);
    out.String("identityScope", "host_process"); out.String("observation", "non_atomic_component_snapshot");
    out.Boolean("compiledCaptureEnabled", snapshot.CompiledCaptureEnabled);
    bool metadataComplete = snapshot.Complete;
    out.BeginArray("plans");
    for (const auto& plan : snapshot.Plans) {
        out.BeginObjectValue(); out.String("state", GraphStateName(plan.State)); out.Decimal("publicationGeneration", plan.PlanGeneration);
        out.Decimal("requestGeneration", plan.BuildTicket.RequestGeneration);
        out.String("availability", ExecutionAvailability(plan.Compiled.Availability)); out.String("reason", plan.Compiled.Reason);
        out.Decimal("expectedPartitionCount", plan.Partitions);
        out.BeginArray("expectedPartitions");
        for (auto identity : plan.ExpectedCompiledPartitions) {
            out.BeginObjectValue(); out.Decimal("partition", identity); out.EndObject();
        }
        out.EndArray();
        bool covered = plan.Compiled.Value && plan.Compiled.Value->Partitions.size() == plan.Partitions;
        if (plan.Compiled.Value) {
            for (const auto identity : plan.ExpectedCompiledPartitions) {
                const auto count = std::count_if(plan.Compiled.Value->Partitions.begin(), plan.Compiled.Value->Partitions.end(),
                    [&](const auto& partition) { return partition.Partition == identity; });
                covered &= count == 1;
            }
            for (const auto& partition : plan.Compiled.Value->Partitions) covered &= partition.Graph.Value != nullptr;
        }
        out.String("coverage", covered ? "complete" : plan.Compiled.Value ? "partial" : "unavailable");
        metadataComplete &= covered;
        out.BeginArray("partitions");
        if (plan.Compiled.Value) for (const auto& partition : plan.Compiled.Value->Partitions) {
            out.BeginObjectValue(); ExactOptionalIdentity(out, "executionSet", partition.ExecutionSet);
            out.String("executionSetAvailability", partition.ExecutionSet ? "available" : "not_observed");
            ExactOptionalIdentity(out, "planGeneration", partition.PlanGeneration); ExactOptionalIdentity(out, "partition", partition.Partition);
            ExactOptionalIdentity(out, "fingerprint", partition.Fingerprint);
            if (plan.State == DiagnosticGraphState::Retired && partition.Partition != 0)
                out.Boolean("retiredInPublication", partition.RetiredInPublication);
            else out.Null("retiredInPublication");
            out.BeginArray("graphs"); WriteCompiledGraph(out, partition.Graph); out.EndArray(); out.EndObject();
            metadataComplete &= partition.Graph.Value != nullptr;
        } else if (plan.Partitions != 0) metadataComplete = false;
        out.EndArray(); out.EndObject();
    }
    out.EndArray(); out.Boolean("planMetadataComplete", metadataComplete);
    out.BeginObject("trace"); out.String("availability", ExecutionAvailability(snapshot.TraceAvailability));
    out.String("reason", snapshot.TraceReason);
    if (snapshot.Trace) {
        const auto& trace = *snapshot.Trace;
        out.Decimal("window", trace.Window); out.String("clock", "steady_clock_relative_nanoseconds");
        out.Decimal("captureNanoseconds", trace.CaptureNanoseconds);
        out.String("state", !trace.Closed ? "open" : trace.EpochHolders || trace.Writers ? "closing" : "closed");
        out.Boolean("complete", trace.Complete); out.Boolean("windowComplete", trace.WindowComplete);
        out.Boolean("occurrencesComplete", trace.OccurrencesComplete); out.String("occurrenceCoverage", "observed_occurrences_only");
        out.Boolean("metadataComplete", trace.MetadataComplete); out.Boolean("interrupted", trace.Interrupted);
        out.Boolean("contentionLost", trace.ContentionLost); out.Boolean("dropCountExact", trace.DropCountExact);
        out.Decimal("capacity", trace.Capacity); out.Decimal("reserved", trace.Reserved); out.Decimal("ready", trace.Records.size());
        out.Decimal("dropped", trace.Dropped); out.Decimal("epochHolders", trace.EpochHolders); out.Decimal("writers", trace.Writers);
        out.BeginArray("graphs"); for (const auto& graph : trace.Graphs) WriteCompiledGraph(out, graph); out.EndArray();
        out.BeginArray("events");
        for (const auto& event : trace.Records) {
            out.BeginObjectValue(); out.Decimal("sequence", event.Sequence); out.Decimal("nanoseconds", event.Nanoseconds);
            out.Decimal("worker", event.Worker); ExactOptionalIdentity(out, "graph", event.Graph);
            if (event.HasNode) out.Decimal("node", event.Node); else out.Null("node");
            if (event.HasEpoch) out.Decimal("epoch", event.Epoch); else out.Null("epoch");
            ExactOptionalIdentity(out, "executionSet", event.ExecutionSet); ExactOptionalIdentity(out, "planGeneration", event.PlanGeneration);
            ExactOptionalIdentity(out, "partition", event.Partition);
            out.String("kind", DiagnosticEnum(event.Kind, {"callback_begin", "callback_end", "command_outcome", "dispatch_failed", "skipped", "waiting",
                "start", "terminal", "check_point", "ready", "scheduler_bridge", "strict_dispatch",
                "trigger_observation", "trigger_armed", "trigger_terminal", "trigger_claim", "trigger_commit", "trigger_abort", "trigger_reset", "trigger_retirement_reset"}));
            if (event.Kind == ExecutionTraceKind::CallbackEnd || event.Kind == ExecutionTraceKind::CommandOutcome)
                out.Boolean("succeeded", event.Succeeded); else out.Null("succeeded");
            if (event.Kind == ExecutionTraceKind::Skipped || event.Kind == ExecutionTraceKind::Waiting)
                out.String("skipReason", DiagnosticEnum(event.SkipReason, {"dependency_failed", "scope_not_runnable", "core_stopped", "trigger_waiting", "trigger_not_activated"}));
            else out.Null("skipReason");
            if (event.HasTrigger) {
                const auto& trigger = event.Trigger;
                out.BeginObject("occurrence"); ExactHandle(out, "binding", trigger.Binding); out.Decimal("type", trigger.Trigger);
                ExactOptionalIdentity(out, "sourceHost", trigger.SourceHost);
                ExactOwner(out, trigger.Owner); ExactScope(out, trigger.World);
                out.Decimal("sequence", trigger.Sequence); ExactOptionalIdentity(out, "originEpoch", trigger.OriginEpoch);
                ExactOptionalIdentity(out, "planGeneration", trigger.PlanGeneration);
                out.String("state", DiagnosticEnum(trigger.State, {"idle", "armed", "open"}));
                out.String("terminal", DiagnosticEnum(trigger.Terminal, {"none", "completed", "cancelled", "failed"}));
                out.String("samplePhase", event.Kind == ExecutionTraceKind::TriggerReset || event.Kind == ExecutionTraceKind::TriggerRetirementReset ? "before_reset" :
                    event.Kind == ExecutionTraceKind::TriggerObservation ? "query_observation" : "transition");
                out.Decimal("stateRevision", trigger.StateRevision); out.Decimal("lastStateChange", trigger.LastStateChange);
                ExactHandle(out, "work", trigger.Work); ExactHandle(out, "result", trigger.Result);
                if (event.HasPendingTargets) out.Decimal("pendingTargets", trigger.PendingTargets); else out.Null("pendingTargets");
                ExactNode(out, "target", event.Target); ExactOptionalIdentity(out, "claimRevision", event.ClaimRevision); out.EndObject();
            } else out.Null("occurrence");
            out.EndObject();
        }
        out.EndArray(); out.BeginArray("occurrences");
        for (const auto& value : trace.Occurrences) {
            out.BeginObjectValue(); ExactHandle(out, "binding", value.Binding); out.Decimal("sequence", value.Sequence);
            out.Decimal("originEpoch", value.OriginEpoch); out.Boolean("armObserved", value.ArmObserved);
            out.Boolean("terminalObserved", value.TerminalObserved); out.Boolean("resetObserved", value.ResetObserved);
            out.String("startCoverage", value.StartCoverage == TraceStartCoverage::Observed ? "observed" : "unknown");
            out.Boolean("complete", value.Complete); out.EndObject();
        }
        out.EndArray();
    } else out.Boolean("complete", false);
    out.EndObject();
    out.Boolean("complete", metadataComplete && snapshot.Trace && snapshot.Trace->Complete);
    out.EndObject();
}

}  // namespace

Result<std::string> FormatHostDiagnosticSnapshotJson(
    const HostDiagnosticSnapshot& snapshot) {
    try {
        auto storage = snapshot.Scheduler.Trace ? snapshot.Scheduler.Trace->Storage : std::shared_ptr<GraphDiagnosticStorage>{};
        if (!storage) for (const auto& plan : snapshot.Scheduler.Plans)
            if (plan.Compiled.Value) { storage = plan.Compiled.Value->Storage; break; }
        JsonWriter output(storage ? storage.get() : std::pmr::get_default_resource());
        output.BeginRoot();
        output.UInt("schemaVersion", snapshot.SchemaVersion);
        output.UInt("revision", snapshot.Revision);
        output.String(
            "captureMode",
            snapshot.CaptureMode == HostDiagnosticCaptureMode::Detailed
                ? "detailed"
                : "essential");
        output.Boolean("complete", snapshot.Complete);
        output.Boolean("evidenceComplete", snapshot.EvidenceComplete);
        output.Boolean("revisionExhausted", snapshot.RevisionExhausted);
        output.UInt("failedCaptures", snapshot.FailedCaptures);

        output.BeginObject("availability");
        output.String("systemHosts", AvailabilityName(snapshot.Availability.SystemHosts));
        output.String("commands", AvailabilityName(snapshot.Availability.Commands));
        output.String("graphs", AvailabilityName(snapshot.Availability.Graphs));
        output.String("tickets", AvailabilityName(snapshot.Availability.Tickets));
        output.String("worlds", AvailabilityName(snapshot.Availability.Worlds));
        output.String("modules", AvailabilityName(snapshot.Availability.Modules));
        output.String("resources", AvailabilityName(snapshot.Availability.Resources));
        output.String("budget", AvailabilityName(snapshot.Availability.Budget));
        output.String("events", AvailabilityName(snapshot.Availability.Events));
        output.EndObject();

        output.BeginObject("events");
        output.UInt("retained", snapshot.Events.Retained);
        output.UInt("capacity", snapshot.Events.Capacity);
        output.UInt("oldestRevision", snapshot.Events.OldestRevision);
        output.UInt("nextRevision", snapshot.Events.NextRevision);
        output.UInt("droppedCount", snapshot.Events.DroppedCount);
        output.UInt("failedEmitCount", snapshot.Events.FailedEmitCount);
        output.UInt("budgetRejectedCount", snapshot.Events.BudgetRejectedCount);
        output.EndObject();

        output.BeginObject("runtime");
        output.UInt("state", static_cast<std::uint8_t>(snapshot.Runtime.State));
        output.UInt("pendingChanges", snapshot.Runtime.PendingChanges);
        output.UInt("queuedRequests", snapshot.Runtime.QueuedRequests);
        output.BeginArray("queuedByPriority");
        for (std::size_t index = 0;
             index < snapshot.Runtime.QueuedRequestsByPriority.size();
             ++index) {
            output.BeginObjectValue();
            output.String(
                "priority",
                RuntimePriorityName(
                    static_cast<RuntimeRequestPriority>(index)));
            output.UInt(
                "count",
                snapshot.Runtime.QueuedRequestsByPriority[index]);
            output.EndObject();
        }
        output.EndArray();
        output.UInt("oldestQueuedAge", snapshot.Runtime.OldestQueuedAge);
        output.UInt("rejectedRequests", snapshot.Runtime.RejectedRequests);
        output.UInt("automaticRetries", snapshot.Runtime.AutomaticRetries);
        output.UInt("watchedModules", snapshot.Runtime.WatchedModules);
        output.Boolean("ownerThreadBound", snapshot.Runtime.OwnerThreadBound);
        output.Boolean(
            "ticketEvidenceIncomplete",
            snapshot.Runtime.TicketEvidenceIncomplete);
        output.UInt(
            "droppedTicketEvidence",
            snapshot.Runtime.DroppedTicketEvidence);
        WriteError(output, "lastFailure", snapshot.Runtime.LastFailure);
        output.EndObject();

        output.BeginObject("scheduler");
        output.UInt(
            "publicationRevision",
            snapshot.Scheduler.PublicationRevision);
        output.Boolean("complete", snapshot.Scheduler.Complete);
        WriteError(output, "failure", snapshot.Scheduler.Failure);
        output.Boolean(
            "systemHostsComplete",
            snapshot.Scheduler.SystemHosts.Complete);
        WriteError(
            output,
            "systemHostsFailure",
            snapshot.Scheduler.SystemHosts.Failure);
        output.BeginArray("systemHosts");
        for (const auto& host : snapshot.Scheduler.SystemHosts.Nodes) {
            output.BeginObjectValue();
            output.UInt("id", host.Id);
            output.UInt("parent", host.Parent);
            output.String("name", host.Name);
            WriteOwner(output, "owner", host.Owner);
            output.UInt("affinity", static_cast<std::uint8_t>(host.Affinity));
            output.Boolean("inheritScopes", host.Boundary.InheritScopes != 0);
            output.Boolean(
                "allowCrossHostDependencies",
                host.Boundary.AllowCrossHostDependencies != 0);
            output.UInt("revision", host.Revision);
            output.UInt("localRevision", host.LocalRevision);
            output.UInt("checkPointRevision", host.CheckPointRevision);
            output.UInt("localCommands", host.LocalCommands);
            output.UInt("localDependencies", host.LocalDependencies);
            output.UInt("localCheckPoints", host.LocalCheckPoints);
            output.BeginArray("commands");
            for (const auto& command : host.Commands) {
                output.BeginObjectValue();
                output.UInt("host", command.Id.Host);
                output.UInt("slot", command.Id.Slot);
                output.UInt("generation", command.Id.Generation);
                output.String("name", command.Name);
                WriteOwner(output, "owner", command.Owner);
                output.UInt(
                    "affinity",
                    static_cast<std::uint8_t>(command.Affinity));
                output.Boolean("bindingAttempted", command.BindingAttempted);
                output.BeginArray("bindingDiagnostics");
                for (const auto& diagnostic : command.BindingDiagnostics) {
                    output.BeginObjectValue();
                    output.String("code", diagnostic.Code());
                    output.String("message", diagnostic.Message());
                    output.EndObject();
                }
                output.EndArray();
                output.EndObject();
            }
            output.EndArray();
            output.BeginArray("dependencies");
            for (const auto& dependency : host.Dependencies) {
                output.BeginObjectValue();
                WriteLogicalCommand(
                    output, "command", dependency.Command);
                WriteLogicalCommand(
                    output, "dependency", dependency.Dependency);
                output.EndObject();
            }
            output.EndArray();
            output.EndObject();
        }
        output.EndArray();
        output.BeginArray("plans");
        for (const auto& plan : snapshot.Scheduler.Plans) {
            output.BeginObjectValue();
            output.String("state", GraphStateName(plan.State));
            output.UInt("buildState", static_cast<std::uint8_t>(plan.BuildState));
            WriteBuildTicket(output, "buildTicket", plan.BuildTicket);
            output.UInt("planGeneration", plan.PlanGeneration);
            output.UInt("topologyRevision", plan.Version.TopologyRevision);
            output.UInt("bindingRevision", plan.Version.BindingRevision);
            output.UInt("codeRevision", plan.Version.CodeRevision);
            output.UInt("closureId", plan.ClosureId);
            output.Boolean("globalClosure", plan.GlobalClosure);
            output.Boolean("detailAvailable", plan.DetailAvailable);
            output.UInt("partitions", plan.Partitions);
            WriteError(output, "failure", plan.Failure);
            output.BeginArray("units");
            for (const auto& unit : plan.Units) {
                output.BeginObjectValue();
                WritePlanUnitId(output, "id", unit.Id);
                output.UInt("revision", unit.Revision.Value);
                output.UInt("fingerprint", unit.Fingerprint.Value);
                output.UInt(
                    "topologyRevision", unit.Version.TopologyRevision);
                output.UInt(
                    "bindingRevision", unit.Version.BindingRevision);
                output.UInt("codeRevision", unit.Version.CodeRevision);
                output.UInt("validation", static_cast<std::uint8_t>(unit.Validation));
                output.UInt("scope", static_cast<std::uint8_t>(unit.Scope));
                if (unit.PrimaryScope.has_value()) {
                    output.BeginObject("primaryScope");
                    output.UInt("domain", unit.PrimaryScope->Domain);
                    output.UInt("provider", unit.PrimaryScope->Provider);
                    output.UInt("object", unit.PrimaryScope->Object);
                    output.EndObject();
                } else {
                    output.Null("primaryScope");
                }
                output.UInt("sourceHost", unit.SourceHost);
                output.UInt("sourceRevision", unit.SourceRevision);
                output.BeginArray("commands");
                for (const auto& command : unit.Commands) {
                    output.BeginObjectValue();
                    WriteExecutionNode(output, "node", command.Node);
                    output.String("name", command.Name);
                    WriteOwner(output, "owner", command.Owner);
                    output.UInt(
                        "affinity",
                        static_cast<std::uint8_t>(command.Affinity));
                    output.BeginArray("scopes");
                    for (const auto scope : command.Scopes) {
                        output.BeginObjectValue();
                        output.UInt("domain", scope.Domain);
                        output.UInt("provider", scope.Provider);
                        output.UInt("object", scope.Object);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("edges");
                for (const auto& edge : unit.Edges) {
                    output.BeginObjectValue();
                    WriteExecutionNode(output, "dependency", edge.Dependency);
                    WriteExecutionNode(output, "command", edge.Command);
                    output.String(
                        "reason",
                        edge.Kind == ExecutionEdgeKind::Dependency
                            ? "dependency"
                            : "ordering");
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("checkPoints");
                for (const auto& checkPoint : unit.CheckPoints) {
                    output.BeginObjectValue();
                    WriteScopedCheckPoint(
                        output, "point", checkPoint.Point);
                    output.String("name", checkPoint.StableName);
                    output.BeginArray("before");
                    for (const auto point : checkPoint.Before) {
                        output.BeginObjectValue();
                        output.UInt("host", point.Host);
                        output.UInt("type", point.Point);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.BeginArray("after");
                    for (const auto point : checkPoint.After) {
                        output.BeginObjectValue();
                        output.UInt("host", point.Host);
                        output.UInt("type", point.Point);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("placements");
                for (const auto& placement : unit.Placements) {
                    output.BeginObjectValue();
                    output.BeginArray("entries");
                    for (const auto node : placement.Boundary.Entries) {
                        output.BeginObjectValue();
                        output.UInt("host", node.Origin.Host);
                        output.UInt("slot", node.Origin.Slot);
                        output.UInt("generation", node.Origin.Generation);
                        output.UInt("expansion", node.ExpansionIndex);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.BeginArray("exits");
                    for (const auto node : placement.Boundary.Exits) {
                        output.BeginObjectValue();
                        output.UInt("host", node.Origin.Host);
                        output.UInt("slot", node.Origin.Slot);
                        output.UInt("generation", node.Origin.Generation);
                        output.UInt("expansion", node.ExpansionIndex);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.BeginArray("before");
                    for (const auto point : placement.Before) {
                        output.BeginObjectValue();
                        output.UInt("host", point.Host);
                        output.UInt("type", point.Point);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.BeginArray("after");
                    for (const auto point : placement.After) {
                        output.BeginObjectValue();
                        output.UInt("host", point.Host);
                        output.UInt("type", point.Point);
                        output.EndObject();
                    }
                    output.EndArray();
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("accesses");
                for (const auto& access : unit.Accesses) {
                    output.BeginObjectValue();
                    WriteLogicalCommand(output, "command", access.Command);
                    output.UInt("domain", access.Key.Domain);
                    output.UInt("provider", access.Key.Provider);
                    output.UInt("object", access.Key.Object);
                    output.UInt("type", access.Key.Type);
                    output.UInt("mode", static_cast<std::uint8_t>(access.Mode));
                    output.String("name", access.Name);
                    output.UInt("layoutRevision", access.LayoutRevision);
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("modulePins");
                for (const auto& pin : unit.ModulePins) {
                    output.BeginObjectValue();
                    WriteOwner(output, "owner", pin.Owner);
                    output.UInt("policy", static_cast<std::uint8_t>(pin.Policy));
                    output.Boolean("sharedStatic", pin.SharedStatic);
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("resourceLayouts");
                for (const auto& layout : unit.ResourceLayouts) {
                    output.BeginObjectValue();
                    output.UInt("domain", layout.Owner.Domain);
                    output.UInt("provider", layout.Owner.Provider);
                    output.UInt("object", layout.Owner.Object);
                    output.UInt("type", layout.Owner.Type);
                    output.UInt("layoutRevision", layout.LayoutRevision);
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("capabilities");
                for (const auto& capability : unit.Capabilities) {
                    output.BeginObjectValue();
                    output.UInt("type", capability.Capability);
                    WriteOwner(output, "provider", capability.Provider);
                    output.UInt("contractRevision", capability.Revision);
                    output.UInt("commandHost", capability.Command.Host);
                    output.UInt("commandSlot", capability.Command.Slot);
                    output.UInt("commandGeneration", capability.Command.Generation);
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("hostPorts");
                for (const auto& port : unit.HostPorts) {
                    output.BeginObjectValue();
                    output.UInt("portIdentity", port.PortIdentity);
                    output.UInt("connectionIdentity", port.ConnectionIdentity);
                    output.UInt("port", port.Port);
                    WriteOwner(output, "provider", port.Provider);
                    WriteOwner(output, "consumer", port.Consumer);
                    WritePlanUnitId(output, "providerUnit", port.ProviderUnit);
                    WritePlanUnitId(output, "consumerUnit", port.ConsumerUnit);
                    output.UInt("contractVersion", port.ContractVersion);
                    output.UInt(
                        "commandFormatVersion", port.CommandFormatVersion);
                    output.UInt("contractHash", port.ContractHash);
                    output.UInt("commandFormatHash", port.CommandFormatHash);
                    output.UInt("scopeRevision", port.ScopeRevision);
                    output.EndObject();
                }
                output.EndArray();
                output.BeginArray("launcherBindings");
                for (const auto& binding : unit.LauncherBindings) {
                    output.BeginObjectValue();
                    output.UInt(
                        "bindingIdentity", binding.BindingIdentity);
                    output.UInt("revision", binding.Revision);
                    WriteHandle(output, "world", binding.World);
                    output.UInt("launcher", binding.Launcher);
                    output.UInt("control", binding.Control);
                    WriteOwner(output, "owner", binding.Owner);
                    output.UInt("portIdentity", binding.PortIdentity);
                    WritePlanUnitId(
                        output, "launcherUnit", binding.LauncherUnit);
                    WritePlanUnitId(
                        output, "worldUnit", binding.WorldUnit);
                    output.UInt(
                        "activation",
                        static_cast<std::uint8_t>(binding.Activation));
                    output.EndObject();
                }
                output.EndArray();
                output.EndObject();
            }
            output.EndArray();
            output.BeginArray("relations");
            for (const auto& relation : plan.Relations) {
                output.BeginObjectValue();
                WritePlanUnitId(output, "from", relation.From);
                WritePlanUnitId(output, "to", relation.To);
                output.UInt("kind", static_cast<std::uint8_t>(relation.Kind));
                output.EndObject();
            }
            output.EndArray();
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();

        output.BeginObject("modules");
        output.UInt("capabilityRevision", snapshot.Modules.CapabilityRevision);
        output.Boolean("complete", snapshot.Modules.Complete);
        const auto& cleanup = snapshot.Modules.ProcessCleanup;
        output.BeginObject("processCleanup");
        output.UInt("capacity", cleanup.Capacity);
        output.UInt("reserved", cleanup.Reserved);
        output.UInt("retained", cleanup.Retained);
        output.UInt("burned", cleanup.Burned);
        output.UInt("capacityFailures", cleanup.CapacityFailures);
        output.BeginArray("entries");
        for (const auto& entry : cleanup.Entries) {
            output.BeginObjectValue();
            output.UInt("slot", entry.Slot);
            output.UInt("slotGeneration", entry.SlotGeneration);
            WriteOwner(output, "owner", entry.Owner);
            output.UInt("lastPhase", static_cast<std::uint8_t>(entry.LastPhase));
            output.UInt("resourceBlocker", entry.ResourceBlocker);
            output.Boolean("retained", entry.Retained);
            output.Boolean("claimed", entry.Claimed);
            output.UInt("estimatedBytes", entry.EstimatedBytes);
            output.UInt("coveredEstimatedBytes", entry.CoveredEstimatedBytes);
            output.UInt("uncoveredEstimatedBytes", entry.UncoveredEstimatedBytes);
            output.UInt("opaqueAdmissionBytes", entry.OpaqueAdmissionBytes);
            output.Boolean("externalBytesUnknown", entry.ExternalBytesUnknown);
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();
        output.BeginArray("items");
        for (const auto& module : snapshot.Modules.Modules) {
            output.BeginObjectValue();
            WriteHandle(output, "handle", module.Handle);
            output.String("name", module.Name);
            output.UInt("state", static_cast<std::uint8_t>(module.State));
            output.String("descriptorId", module.DescriptorId);
            output.String("descriptorVersion", module.DescriptorVersion);
            WriteOwner(output, "preferred", module.Preferred);
            output.BeginArray("residents");
            for (const auto& resident : module.Residents) {
                output.BeginObjectValue();
                WriteOwner(output, "owner", resident.Owner);
                output.UInt("state", static_cast<std::uint8_t>(resident.State));
                output.UInt("buildId", resident.BuildId);
                output.UInt("strongReferences", resident.StrongReferences);
                output.UInt("externalLeases", resident.ExternalLeases);
                output.EndObject();
            }
            output.EndArray();
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();

        output.BeginObject("worlds");
        output.UInt("publicationFingerprint", snapshot.Worlds.PublicationFingerprint);
        output.Boolean("complete", snapshot.Worlds.Complete);
        output.BeginArray("items");
        for (const auto& world : snapshot.Worlds.Worlds) {
            output.BeginObjectValue();
            WriteHandle(output, "handle", world.Handle);
            output.String("name", world.Name);
            output.UInt("state", static_cast<std::uint8_t>(world.State));
            output.UInt("validation", static_cast<std::uint8_t>(world.Validation));
            output.UInt("bindingRevision", world.BindingRevision);
            output.UInt("codeRevision", world.CodeRevision);
            output.UInt("rootSystemHost", world.RootSystemHost);
            output.BeginArray("controls");
            for (const auto control : world.Controls) {
                output.UIntValue(control);
            }
            output.EndArray();
            output.BeginArray("systems");
            for (const auto system : world.Systems) {
                output.UIntValue(system);
            }
            output.EndArray();
            output.BeginArray("bindings");
            for (const auto& binding : world.Bindings) {
                output.BeginObjectValue();
                WriteOwner(output, "owner", binding.Owner);
                output.Boolean("static", binding.Static);
                output.EndObject();
            }
            output.EndArray();
            output.BeginArray("launcherBindings");
            for (const auto& binding : world.LauncherBindings) {
                output.BeginObjectValue();
                WriteHandle(output, "binding", binding.View.Binding);
                output.UInt("revision", binding.View.Revision);
                output.UInt(
                    "activation",
                    static_cast<std::uint8_t>(binding.View.Activation));
                output.UInt(
                    "policy",
                    static_cast<std::uint8_t>(binding.View.Policy));
                output.UInt(
                    "state",
                    static_cast<std::uint8_t>(binding.View.State));
                WriteHandle(output, "world", binding.View.World);
                output.UInt("launcher", binding.View.Launcher);
                output.UInt("control", binding.View.Control);
                WriteOwner(output, "owner", binding.View.Owner);
                WriteHandle(output, "port", binding.View.Port);
                WritePlanUnitId(
                    output, "launcherUnit", binding.LauncherUnit);
                WritePlanUnitId(output, "worldUnit", binding.WorldUnit);
                output.EndObject();
            }
            output.EndArray();
            output.EndObject();
        }
        output.EndArray();
        output.BeginArray("staticBindings");
        for (const auto& binding : snapshot.Worlds.StaticBindings) {
            output.BeginObjectValue();
            WriteOwner(output, "owner", binding.Owner);
            output.Boolean("static", binding.Static);
            output.EndObject();
        }
        output.EndArray();
        output.UInt(
            "launcherInstanceCount",
            snapshot.Worlds.LauncherInstanceCount);
        output.BeginArray("launcherBindings");
        for (const auto& binding : snapshot.Worlds.LauncherBindings) {
            output.BeginObjectValue();
            WriteHandle(output, "binding", binding.View.Binding);
            output.UInt("revision", binding.View.Revision);
            output.UInt(
                "activation",
                static_cast<std::uint8_t>(binding.View.Activation));
            output.UInt(
                "policy",
                static_cast<std::uint8_t>(binding.View.Policy));
            output.UInt(
                "state", static_cast<std::uint8_t>(binding.View.State));
            WriteHandle(output, "world", binding.View.World);
            output.UInt("launcher", binding.View.Launcher);
            output.UInt("control", binding.View.Control);
            WriteOwner(output, "owner", binding.View.Owner);
            WriteHandle(output, "port", binding.View.Port);
            WritePlanUnitId(output, "launcherUnit", binding.LauncherUnit);
            WritePlanUnitId(output, "worldUnit", binding.WorldUnit);
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();

        output.BeginObject("resources");
        output.UInt("pendingUpdates", snapshot.Resources.PendingUpdates);
        output.UInt("pendingBytes", snapshot.Resources.PendingBytes);
        output.Boolean("complete", snapshot.Resources.Complete);
        output.Boolean("globalMetadataBudgetCovered", snapshot.Resources.GlobalMetadataBudgetCovered);
        output.Boolean("globalMetadataAccountingFailed", snapshot.Resources.GlobalMetadataAccountingFailed);
        output.UInt("globalMetadataAllocatorBytes", snapshot.Resources.GlobalMetadataAllocatorBytes);
        output.BeginObject("hostCleanup");
        output.UInt("providerLifecycle", snapshot.Resources.ProviderLifecycle);
        output.UInt("activeHostCalls", snapshot.Resources.ActiveHostCalls);
        output.UInt("capacity", snapshot.Resources.CleanupCapacity);
        output.Boolean("processQuarantined", snapshot.Resources.ProcessQuarantined);
        output.UInt("ownerLostTransactions", snapshot.Resources.OwnerLostTransactions);
        output.Boolean("reloadBudgetAvailable", snapshot.Resources.ReloadBudgetAvailable);
        output.Boolean("metadataBytesCovered", snapshot.Resources.CleanupMetadataBytesCovered);
        output.Boolean("dynamicBytesUnknown", snapshot.Resources.CleanupDynamicBytesUnknown);
        output.Boolean("processOverheadUnknown", snapshot.Resources.CleanupProcessOverheadUnknown);
        output.UInt("metadataBudgetBytes", snapshot.Resources.CleanupMetadataBudgetBytes);
        output.UInt("allocatorRequestedBytes", snapshot.Resources.CleanupAllocatorBytes);
        output.UInt("metadataUncoveredEstimateBytes", snapshot.Resources.CleanupMetadataUncoveredEstimateBytes);
        output.BeginArray("transactions");
        for (const auto& entry : snapshot.Resources.CleanupTransactions) {
            output.BeginObjectValue();
            output.UInt("slot", entry.Slot);
            WriteOwner(output, "previousOwner", entry.PreviousOwner);
            WriteOwner(output, "candidateOwner", entry.CandidateOwner);
            output.Boolean("reserved", entry.Reserved);
            output.Boolean("retained", entry.Retained);
            output.Boolean("claimed", entry.Claimed);
            output.UInt("lastBlocker", entry.LastBlocker);
            output.UInt("remainingResources", entry.RemainingResources);
            output.UInt("budgetBytes", entry.BudgetBytes);
            output.UInt("allocatorRequestedBytes", entry.AllocatorBytes);
            output.UInt("peakAllocatorRequestedBytes", entry.PeakAllocatorBytes);
            output.Boolean("accountingFailed", entry.AccountingFailed);
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();
        output.BeginArray("items");
        for (const auto& resource : snapshot.Resources.Resources) {
            output.BeginObjectValue();
            WriteHandle(output, "handle", resource.Handle);
            output.UInt("type", resource.Type);
            WriteOwner(output, "owner", resource.Owner);
            output.UInt("contentRevision", resource.ContentRevision);
            output.UInt("transition", static_cast<std::uint8_t>(resource.Transition));
            output.UInt("instance", resource.Instance.Value);
            output.UInt("layoutRevision", resource.LayoutRevision);
            WriteResourceBinding(
                output, "activeBinding", resource.ActiveBinding);
            WriteResourceBinding(
                output, "candidateBinding", resource.CandidateBinding);
            output.EndObject();
        }
        output.EndArray();
        output.EndObject();

        if (!snapshot.Budget.has_value()) {
            output.Null("budget");
        } else {
            output.BeginObject("budget");
            output.UInt("revision", snapshot.Budget->Revision);
            output.Boolean("complete", snapshot.Budget->Complete);
            output.UInt("failedOperations", snapshot.Budget->FailedOperations);
            output.Boolean(
                "reservationIdExhausted",
                snapshot.Budget->ReservationIdExhausted);
            output.BeginObject("global");
            WriteBudgetAccountFields(output, snapshot.Budget->Global);
            output.EndObject();
            output.BeginArray("subsystems");
            for (std::size_t index = 0;
                 index < BudgetSubsystemCount;
                 ++index) {
                output.BeginObjectValue();
                output.String(
                    "subsystem",
                    BudgetSubsystemName(
                        static_cast<BudgetSubsystem>(index)));
                WriteBudgetAccountFields(
                    output, snapshot.Budget->Subsystems[index]);
                output.EndObject();
            }
            output.EndArray();
            output.BeginArray("emergency");
            for (std::size_t index = 0;
                 index < BudgetEmergencyCategoryCount;
                 ++index) {
                const auto category = static_cast<BudgetAdmissionCategory>(
                    index + 1);
                output.BeginObjectValue();
                output.String("category", BudgetCategoryName(category));
                output.UInt(
                    "capacityBytes",
                    snapshot.Budget->EmergencyCategoryBytes[index]);
                output.UInt(
                    "usedBytes",
                    snapshot.Budget->EmergencyCategoryUsed[index]);
                output.EndObject();
            }
            output.EndArray();
            output.EndObject();
        }

        output.BeginArray("tickets");
        for (const auto& ticket : snapshot.Tickets) {
            output.BeginObjectValue();
            WriteRuntimeTicket(output, "ticket", ticket.Ticket);
            WriteRuntimeTicket(output, "actualTicket", ticket.ActualTicket);
            WriteHandle(output, "world", ticket.World);
            WriteOwner(output, "owner", ticket.Owner);
            output.UInt("operation", static_cast<std::uint8_t>(ticket.Operation));
            output.String("state", RuntimeStateName(ticket.Status.State));
            output.UInt("planGeneration", ticket.Status.PlanGeneration);
            output.UInt("attempt", ticket.Status.Attempt);
            WriteRuntimeTicket(output, "parentTicket", ticket.Status.ParentTicket);
            WriteRuntimeTicket(output, "retryTicket", ticket.Status.RetryTicket);
            output.UInt("rebaseSequence", ticket.Status.RebaseSequence);
            WriteBuildTicket(
                output, "rebaseFromBuild", ticket.Status.RebaseFromBuild);
            WriteBuildTicket(
                output, "rebaseToBuild", ticket.Status.RebaseToBuild);
            WriteError(output, "rebaseCause", ticket.Status.RebaseCause);
            output.BeginArray("rebaseAttempts");
            for (std::size_t index = 0;
                 index < ticket.Status.RebaseAttemptCount;
                 ++index) {
                const auto& attempt = ticket.Status.RebaseAttempts[index];
                output.BeginObjectValue();
                output.UInt("attempt", attempt.Attempt);
                WriteBuildTicket(
                    output, "parentBuild", attempt.ParentTicket);
                WriteBuildTicket(output, "build", attempt.Ticket);
                WriteError(output, "rootFailure", attempt.RootFailure);
                output.EndObject();
            }
            output.EndArray();
            output.UInt(
                "oldestRebaseAttempt",
                ticket.Status.OldestRebaseAttempt);
            output.UInt(
                "nextRebaseAttempt",
                ticket.Status.NextRebaseAttempt);
            output.UInt("droppedRebaseAttempts", ticket.Status.DroppedRebaseAttempts);
            output.Boolean("evidenceIncomplete", ticket.Status.EvidenceIncomplete);
            output.Boolean(
                "retirementBlocked", ticket.Status.RetirementBlocked);
            output.UInt(
                "droppedRetirementBlockers",
                ticket.Status.DroppedRetirementBlockers);
            output.BeginArray("retirementBlockers");
            for (std::size_t index = 0;
                 index < ticket.Status.RetirementBlockerCount;
                 ++index) {
                const auto& blocker =
                    ticket.Status.RetirementBlockers[index];
                output.BeginObjectValue();
                output.String(
                    "kind",
                    RuntimeRetirementParticipantName(blocker.Kind));
                WriteOwner(output, "owner", blocker.Owner);
                output.UInt(
                    "scopeKind",
                    static_cast<std::uint8_t>(blocker.Scope.Kind));
                output.UInt("scopeIdentity", blocker.Scope.Identity);
                output.UInt("scopeGeneration", blocker.Scope.Generation);
                output.UInt("type", blocker.Type);
                output.UInt("partition", blocker.Partition);
                WriteModuleError(output, "error", blocker.Error);
                output.EndObject();
            }
            output.EndArray();
            output.Boolean("acceptedEmitted", ticket.AcceptedEmitted);
            output.Boolean("terminalEmitted", ticket.TerminalEmitted);
            output.UInt("evidenceSequence", ticket.EvidenceSequence);
            WriteError(output, "failure", ticket.Status.Failure);
            output.EndObject();
        }
        output.EndArray();
        WriteExecutionDiagnostics(output, snapshot.Scheduler);
        output.EndRoot();
        return Result<std::string>::Success(std::move(output).Finish());
    } catch (...) {
        return Result<std::string>::Failure(
            "diagnostic.snapshot_format_failed",
            "The host diagnostic snapshot could not be formatted as JSON.");
    }
}

}  // namespace tye

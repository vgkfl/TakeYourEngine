#ifndef TYE_CORE_SCHEDULER_BASE_SYSTEM_HOST_HPP
#define TYE_CORE_SCHEDULER_BASE_SYSTEM_HOST_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <array>
#include <map>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <Scheduler/include/Interface/tye/system/CommandSpec.hpp>
#include <Scheduler/include/Interface/tye/system/CommandRegistration.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerCommand.hpp>
#include <Scheduler/include/Support/tye/system/CommandFormat.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>
#include <Scheduler/include/Interface/tye/system/BoundaryContract.hpp>
#include <Scheduler/include/Interface/tye/system/ExecutionAffinity.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/HostSynchronization.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

class ISystemHost;
class SystemHostUpdate;
class SystemHostTopologyTransaction;
class SystemHostDiagnosticInspector;
namespace system_host_test { struct Access; }
struct HostCommandRecord;

class SystemHostConnectionToken final {
public:
    SystemHostConnectionToken() noexcept = default;
    ~SystemHostConnectionToken() noexcept;
    SystemHostConnectionToken(const SystemHostConnectionToken&) = delete;
    SystemHostConnectionToken& operator=(
        const SystemHostConnectionToken&) = delete;
    SystemHostConnectionToken(SystemHostConnectionToken&&) noexcept = default;
    SystemHostConnectionToken& operator=(
        SystemHostConnectionToken&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept;

private:
    struct State;

    explicit SystemHostConnectionToken(std::shared_ptr<State> state) noexcept
        : _state(std::move(state)) {}
    void Reset() noexcept;

    std::shared_ptr<State> _state;

    friend class ISystemHost;
};

struct SystemHostConnectionSnapshot final {
    ISystemHost* Parent = nullptr;
    BoundaryContract Boundary;
};

struct HostCheckPointDeclaration final {
    CheckPoint Point;
    std::vector<CheckPoint> Before;
    std::vector<CheckPoint> After;
};

struct HostBuildContext final {
    struct VisibleCheckPoint final {
        ScopedCheckPoint Scoped;
        std::string StableName;
    };

    std::vector<Error> Diagnostics;

    Result<void> SetCapabilityProviderScope(
        std::span<const ModuleGenerationOwner> owners) {
        try {
            _capabilityProviderScopeSpecified = false;
            _capabilityProviders.assign(owners.begin(), owners.end());
            for (const auto owner : _capabilityProviders) {
                if (!owner.IsValid()) {
                    _capabilityProviders.clear();
                    return Result<void>::Failure(
                        "system_host.capability_provider_scope_invalid",
                        "A plan scope contains an invalid Capability provider generation.");
                }
            }
            std::sort(
                _capabilityProviders.begin(),
                _capabilityProviders.end(),
                [](ModuleGenerationOwner left, ModuleGenerationOwner right) {
                    if (left.Module.Index != right.Module.Index) {
                        return left.Module.Index < right.Module.Index;
                    }
                    if (left.Module.Generation != right.Module.Generation) {
                        return left.Module.Generation < right.Module.Generation;
                    }
                    return left.CodeGeneration < right.CodeGeneration;
                });
            _capabilityProviders.erase(
                std::unique(
                    _capabilityProviders.begin(),
                    _capabilityProviders.end()),
                _capabilityProviders.end());
            _capabilityProviderScopeSpecified = true;
            return Result<void>::Success();
        } catch (...) {
            _capabilityProviders.clear();
            return Result<void>::Failure(
                "system_host.capability_provider_scope_allocation_failed",
                "The plan builder could not freeze its Capability provider scope.");
        }
    }

    [[nodiscard]] std::span<const ModuleGenerationOwner>
    CapabilityProviderScope() const noexcept {
        if (_capabilityProviderScopeSpecified &&
            _capabilityProviders.empty()) {
            static constexpr ModuleGenerationOwner explicitEmptyScope{};
            return {&explicitEmptyScope, 0};
        }
        return _capabilityProviders;
    }
    [[nodiscard]] bool CapabilityProviderScopeSpecified() const noexcept {
        return _capabilityProviderScopeSpecified;
    }
    [[nodiscard]] std::uint64_t
    CapabilityProviderScopeFingerprint() const noexcept {
        std::uint64_t fingerprint = 1469598103934665603ull;
        const auto append = [&fingerprint](std::uint64_t value) noexcept {
            fingerprint ^= value;
            fingerprint *= 1099511628211ull;
        };
        append(_capabilityProviderScopeSpecified ? 1 : 0);
        append(_capabilityProviders.size());
        for (const auto owner : _capabilityProviders) {
            append(owner.Module.Index);
            append(owner.Module.Generation);
            append(owner.CodeGeneration);
        }
        return fingerprint == 0 ? 1 : fingerprint;
    }

    Result<void> SetOptionalCommandSelection(
        const std::unordered_set<TypeId>& selected) {
        try {
            std::vector<TypeId> candidate(selected.begin(), selected.end());
            if (std::find(candidate.begin(), candidate.end(), TypeId{}) !=
                candidate.end()) {
                return Result<void>::Failure(
                    "system_host.command_selection_invalid",
                    "A selected Command requires a nonzero stable identity.");
            }
            std::sort(candidate.begin(), candidate.end());
            _selectedOptionalCommands.swap(candidate);
            _optionalCommandSelectionSpecified = true;
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure(
                "system_host.command_selection_allocation_failed",
                "The plan builder could not freeze its optional Command selection.");
        }
    }
    [[nodiscard]] bool AdmitCommand(
        const RegisteredCommandType& registration) const noexcept {
        return !_optionalCommandSelectionSpecified ||
               !registration.IsRegistered() || registration.Required ||
               std::binary_search(_selectedOptionalCommands.begin(),
                                  _selectedOptionalCommands.end(),
                                  registration.StableId);
    }

    Result<void> PushCheckPointScope(
        SystemHostId host,
        std::span<const HostCheckPointDeclaration> declarations);
    void PopCheckPointScope() noexcept;
    Result<ScopedCheckPoint> Resolve(CheckPoint point) const;
    [[nodiscard]] std::uint64_t VisibleCheckPointFingerprint() const noexcept;

    // ABI 13 snapshots retain Command callbacks but bind them only after the
    // Host has rebuilt the publication closure and supplied C function tables.
    void DeferCommandBindingsForAbiExport() noexcept {
        _deferCommandBindingsForAbiExport = true;
    }
    [[nodiscard]] bool CommandBindingsDeferredForAbiExport() const noexcept {
        return _deferCommandBindingsForAbiExport;
    }

private:
    friend class detail::HostBuildContextAccess;
    template <CommandFormat TCommand> friend class SystemHost;
    void ConfigureControlDeclarations(CommandBindContext& bind) const noexcept {
        bind._controlDeclarations = _controlDeclarations;
    }
    static std::vector<Error> TakeBindDiagnostics(CommandBindContext& bind) noexcept {
        return std::move(bind._diagnostics);
    }
    const abi::ControlAccessHostApi* _controlDeclarations = nullptr;
    const void* _bindAuthority = nullptr;
    bool (*_ownsFirstBind)(const void*, const HostCommandRecord&) noexcept = nullptr;
    // Canonical ordering is established at scope admission. Fingerprinting
    // and cache qualification then need no scratch allocation or OOM fallback.
    std::vector<std::map<TypeId, VisibleCheckPoint>> _scopes;
    std::vector<ModuleGenerationOwner> _capabilityProviders;
    bool _capabilityProviderScopeSpecified = false;
    std::vector<TypeId> _selectedOptionalCommands;
    bool _optionalCommandSelectionSpecified = false;
    bool _deferCommandBindingsForAbiExport = false;
};

struct CommandRef final {
    LogicalCommandId Id;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id.IsValid();
    }
};

struct TriggerTargetSpec final {
    CommandRef Command;
    TriggerTargetPolicy Policy = TriggerTargetPolicy::RequireSuccess;
};

struct TriggerSpec final {
    TypeId Trigger = 0;
    CommandRef Producer;
    CheckPoint ReleasePoint;
    std::vector<TriggerTargetSpec> Targets;
    std::uint32_t QueueDepth = 1;
};

struct HostCommandRecord final {
    LogicalCommandId Id;
    CommandSpec Spec;
    RegisteredCommandType Registration;
    ModuleGenerationOwner Owner;
    std::shared_ptr<const void> CodeLifetime;
    std::shared_ptr<void> Instance;
    void (*Bind)(void*, CommandBindContext&) noexcept = nullptr;
    std::shared_ptr<void> (*PrepareBindingInstance)(const void*) = nullptr;
    SchedulerCommandInvoke Run = nullptr;
    mutable std::shared_ptr<const CommandContextTable> Contexts;
    mutable std::shared_ptr<CommandBindingState> Binding;

    mutable std::mutex BindingMutex;
    mutable bool BindingAttempted = false;
    mutable std::vector<Error> BindingDiagnostics;
};

struct HostCommandDependency final {
    LogicalCommandId Command;
    LogicalCommandId Dependency;
};

struct HostCommandExport final {
    TypeId Port = 0;
    std::string Name;
    LogicalCommandId Command;
};

struct HostCommandGroup final {
    CommandGroupRef Ref;
    CommandGroupSpec Spec;
};

struct HostCommandGroupMembership final {
    CommandGroupRef Group;
    LogicalCommandId Command;
};

struct HostPlan final {
    // Original source/code owner, updated through the owning Host. Readers
    // observe immutable values; retaining a plan also retains its storage fee.
    mutable std::shared_ptr<const void> CodeLifetime;
    std::uint64_t Revision = 1;
    std::vector<std::shared_ptr<HostCommandRecord>> Commands;
    std::vector<HostCommandDependency> Dependencies;
    std::vector<HostCommandExport> Exports;
    std::vector<HostCheckPointDeclaration> CheckPoints;
    std::vector<TriggerSpec> Triggers;
    std::vector<HostCommandGroup> Groups;
    std::vector<HostCommandGroupMembership> GroupMemberships;
};

template <typename T>
concept PersistentCommandOutput = CommandFormat<T> && requires(
    T command,
    std::string name,
    ExecutionAffinity affinity,
    CommandScopeSet scopes,
    ModuleGenerationOwner owner,
    std::shared_ptr<void> instance,
    std::shared_ptr<const CommandContextTable> contexts,
    SchedulerCommandInvoke invoke) {
    command.Name = std::move(name);
    command.Affinity = affinity;
    command.Scopes = std::move(scopes);
    command.Owner = owner;
    command.Instance = std::move(instance);
    command.Contexts = std::move(contexts);
    command.Invoke = invoke;
};

class ISystemHost {
public:
    virtual ~ISystemHost();

    ISystemHost(const ISystemHost&) = delete;
    ISystemHost& operator=(const ISystemHost&) = delete;
    ISystemHost(ISystemHost&&) = delete;
    ISystemHost& operator=(ISystemHost&&) = delete;

    [[nodiscard]] const std::string& Name() const noexcept { return _name; }
    [[nodiscard]] SystemHostId Id() const noexcept { return _id; }
    [[nodiscard]] std::uint64_t Revision() const noexcept;
    [[nodiscard]] std::uint64_t LocalRevision() const noexcept {
        return _localRevision.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint64_t CheckPointRevision() const noexcept {
        // Inherited declaration inputs: static checkpoints and scope membership.
        return _checkPointRevision.load(std::memory_order_acquire);
    }
    [[nodiscard]] CodeOwnerHandle Owner() const noexcept { return _owner.Module; }
    [[nodiscard]] ModuleGenerationOwner OwnerGeneration() const noexcept {
        return _owner;
    }
    [[nodiscard]] ExecutionAffinity Affinity() const noexcept {
        return _affinity;
    }
    [[nodiscard]] ISystemHost* Parent() noexcept;
    [[nodiscard]] const ISystemHost* Parent() const noexcept;
    [[nodiscard]] SystemHostConnectionSnapshot ConnectionSnapshot() noexcept;
    [[nodiscard]] std::optional<SchedulerScopeId> PrimaryScope() const noexcept;
    [[nodiscard]] CommandScopeSet EffectiveScopes() const;
    [[nodiscard]] BoundaryContract Boundary() const noexcept;

    virtual CommandFormatView OutputFormat() const noexcept = 0;
    virtual bool AcceptsInput(CommandFormatView format) const noexcept = 0;
    virtual Result<ErasedCommandPackage> BuildErased(
        HostBuildContext& context) const = 0;
    virtual Result<CommandPackage<SchedulerCommand>> BuildCAbiPackage(
        HostBuildContext& context) const = 0;

    Result<void> Connect(ISystemHost& parent, BoundaryContract boundary = {});
    Result<SystemHostConnectionToken> PrepareConnect(
        ISystemHost& parent,
        BoundaryContract boundary = {});
    [[nodiscard]] bool CommitPreparedConnect(
        SystemHostConnectionToken& token) noexcept;
    void CancelPreparedConnect(SystemHostConnectionToken& token) noexcept;
    void Disconnect() noexcept;

    SystemHostUpdate BeginUpdate();
    Result<void> SetPrimaryScope(SchedulerScopeId scope);
    Result<void> AttachScope(SchedulerScopeId scope);
    void SetCodeLifetime(std::shared_ptr<const void> lifetime) noexcept;

    template <typename T>
    Result<void> ProvideContext(T& context) {
        return ProvideContextUntyped(
            StableTypeIdOf<std::remove_cv_t<T>>(),
            &context,
            &context);
    }

    template <typename T, typename TBind, typename TRun>
    Result<void> ProvideContext(TBind& bind, TRun& run) {
        return ProvideContextUntyped(
            StableTypeIdOf<T>(),
            &bind,
            &run);
    }

protected:
    ISystemHost(
        std::string name,
        ModuleGenerationOwner owner,
        ExecutionAffinity affinity);
    void SetCommandDomain(CommandDomain domain) noexcept { _commandDomain = domain; }

    [[nodiscard]] std::shared_ptr<const HostPlan> Plan() const;
    [[nodiscard]] std::vector<ISystemHost*> Children() const;
    [[nodiscard]] std::shared_ptr<const void> CodeLifetime() const;
    [[nodiscard]] std::shared_ptr<const CommandContextTable>
    CaptureCommandContexts() const;
    std::vector<std::array<std::uint64_t, 3>> CaptureScopeBuildInputs() const;
    [[nodiscard]] std::uint32_t AllocateCommandSlot() noexcept;
    [[nodiscard]] std::uint32_t AllocateGroupSlot() noexcept;
    void MarkChanged() noexcept;
    void MarkLocalChanged() noexcept;

    template <typename T>
    Result<void> HideAncestorContext() {
        static_assert(HasStableTypeId<std::remove_cv_t<T>>);
        return HideAncestorContextUntyped(
            StableTypeIdOf<std::remove_cv_t<T>>());
    }

private:
    friend class SystemHostUpdate;
    friend class SystemHostTopologyTransaction;
    friend class SystemHostDiagnosticInspector;
    friend struct system_host_test::Access;

    struct PreparedChildRegistry;

    static SystemHostId NextSystemHostId(
        ModuleGenerationOwner owner);
    Result<void> TryPublishPlan(
        std::uint64_t expectedRevision,
        const std::shared_ptr<HostPlan>& plan);
    [[nodiscard]] ISystemHost* MarkLocalChangedLocked() noexcept;
    [[nodiscard]] bool CommitPreparedConnect(
        SystemHostConnectionToken& token,
        bool markChanged) noexcept;
    void CancelPreparedConnectState(
        const std::shared_ptr<SystemHostConnectionToken::State>& state) noexcept;
    [[nodiscard]] bool HasPreparedChildLocked(
        const ISystemHost& child,
        const SystemHostConnectionToken::State& state) const noexcept;
    void RemovePreparedChildLocked(
        const ISystemHost& child,
        const SystemHostConnectionToken::State& state) noexcept;
    void ClearPreparedConnect() noexcept;
    void ClearPreparedChildren() noexcept;
    void Disconnect(bool markChanged) noexcept;
    Result<void> ProvideContextUntyped(
        TypeId type,
        void* bind,
        void* run);
    Result<void> HideAncestorContextUntyped(TypeId type);

    std::string _name;
    SystemHostId _id = 0;
    ModuleGenerationOwner _owner;
    ExecutionAffinity _affinity = ExecutionAffinity::AnyWorker;
    CommandDomain _commandDomain = CommandDomain::Shared;
    mutable std::mutex _mutex;
    std::optional<SchedulerScopeId> _primaryScope;
    std::vector<SchedulerScopeId> _attachedScopes;
    ISystemHost* _parent = nullptr;
    BoundaryContract _boundary;
    ISystemHost* _preparedParent = nullptr;
    BoundaryContract _preparedBoundary;
    std::shared_ptr<SystemHostConnectionToken::State> _preparedTokenState;
    std::unique_ptr<PreparedChildRegistry> _preparedChildren;
    std::vector<ISystemHost*> _children;
    std::shared_ptr<const HostPlan> _plan;
    std::atomic<std::uint64_t> _revision{1};
    std::atomic<std::uint64_t> _localRevision{1};
    std::atomic<std::uint64_t> _checkPointRevision{1};
    std::shared_ptr<const void> _codeLifetime;
protected:
    [[nodiscard]] std::uint64_t SourcePlanFingerprint() const noexcept { return _sourcePlanFingerprint; }
private:
    std::uint64_t _sourcePlanFingerprint = 0;
    std::unordered_map<TypeId, CommandContextObjects> _contexts;
    std::unordered_set<TypeId> _hiddenAncestorContexts;
    mutable bool _contextsFrozen = false;
    std::atomic<std::uint32_t> _nextCommandSlot{1};
    std::atomic<std::uint32_t> _nextGroupSlot{1};
};

class SystemHostUpdate final {
public:
    SystemHostUpdate(const SystemHostUpdate&) = delete;
    SystemHostUpdate& operator=(const SystemHostUpdate&) = delete;
    SystemHostUpdate(SystemHostUpdate&&) noexcept = default;
    SystemHostUpdate& operator=(SystemHostUpdate&&) noexcept = default;

    template <typename T, typename... Args>
    Result<CommandRef> Bind(CommandSpec spec, Args&&... args) {
        return BindRegistered<T>(RegisteredCommandOf<T>(), std::move(spec),
                                 std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    Result<CommandRef> BindRegistered(
        RegisteredCommandType registration, CommandSpec spec,
        Args&&... args) {
        if (_committed) {
            return Result<CommandRef>::Failure(
                "system_host.update_already_committed",
                "A committed SystemHost update cannot bind another command.");
        }
        if (spec.Name.empty()) {
            return Result<CommandRef>::Failure(
                "system_host.invalid_command_spec",
                "A persistent command requires a name.");
        }
        constexpr auto domain = [] {
            if constexpr (requires { T::TyeCommandDomain; }) {
                static_assert(std::same_as<decltype(T::TyeCommandDomain), const CommandDomain>);
                return T::TyeCommandDomain;
            }
            return CommandDomain::Shared;
        }();
        static_assert(domain == CommandDomain::Shared || domain == CommandDomain::Editor ||
            domain == CommandDomain::Runtime, "Unexpected command domain.");
        if (domain != CommandDomain::Shared && domain != _host->_commandDomain) {
            return Result<CommandRef>::Failure(Error::Compose("system_host.command_domain_mismatch",
                {"Command ", spec.Name, " cannot be registered with Host ", _host->Name(), "."}));
        }
        if (registration.IsRegistered()
                ? registration.StableKey.empty() ||
                      registration.HistoryNumber == 0 ||
                      registration.StableId != MakeTypeId(registration.StableKey)
                : !registration.StableKey.empty() ||
                      registration.HistoryNumber != 0 || !registration.Required) {
            return Result<CommandRef>::Failure(
                "system_host.command_registration_invalid",
                "A Command registration requires a matching stable key, identity and history number.");
        }
        static_assert(
            requires(T& value, CommandBindContext& bind, CommandRunContext& run) {
                value.Bind(bind);
                { value.Run(run) } -> std::same_as<CommandResult>;
            },
            "A persistent Command must provide Bind(CommandBindContext&) and CommandResult Run(CommandRunContext&).");

        try {
            const LogicalCommandId id{
                _host->Id(), _host->AllocateCommandSlot(), 1};
            if (id.Slot == 0) return Result<CommandRef>::Failure(
                "system_host.command_identity_exhausted",
                "The SystemHost Command slot identity space is exhausted.");
            auto instance = std::make_shared<T>(std::forward<Args>(args)...);
            auto record = std::shared_ptr<HostCommandRecord>(new HostCommandRecord,
                [](HostCommandRecord* value) noexcept {
                    // CodeLifetime can also own the original Source storage
                    // charge. Keep its current owner through all record fields
                    // and the record allocation, without retaining a weak block.
                    auto lifetime = std::move(value->CodeLifetime);
                    delete value;
                });
            record->Id = id;
            record->Spec = std::move(spec);
            record->Registration = std::move(registration);
            record->Owner = _host->OwnerGeneration();
            record->CodeLifetime = _host->CodeLifetime();
            record->Instance = std::move(instance);
            if constexpr(requires(const T& source){{source.PrepareBindingInstance()}->std::same_as<std::shared_ptr<T>>;}){
                record->PrepareBindingInstance=[](const void* source)->std::shared_ptr<void>{return static_cast<const T*>(source)->PrepareBindingInstance();};
            }
            record->Bind = [](void* storage, CommandBindContext& context) noexcept {
                try {
                    if constexpr (std::same_as<
                                      decltype(std::declval<T&>().Bind(context)),
                                      Result<void>>) {
                        auto result = static_cast<T*>(storage)->Bind(context);
                        if (!result) {
                            context.Reject(
                                result.GetError().Code(),
                                result.GetError().Message());
                        }
                    } else {
                        static_cast<T*>(storage)->Bind(context);
                    }
                } catch (const std::exception& exception) {
                    context.Reject(
                        "system_host.command_bind_failed",
                        exception.what());
                } catch (...) {
                    context.Reject(
                        "system_host.command_bind_failed",
                        "A Command threw an unknown exception while binding.");
                }
            };
            record->Run = [](void* storage, CommandRunContext& context) noexcept {
                try {
                    return static_cast<T*>(storage)->Run(context);
                } catch (const std::exception& exception) {
                    return CommandResult::AllScopesFailure(
                        Severity::RecoverableError,
                        "executor.command_exception",
                        exception.what());
                } catch (...) {
                    return CommandResult::AllScopesFailure(
                        Severity::RecoverableError,
                        "executor.command_exception",
                        "A Command threw an unknown exception.");
                }
            };
            _candidate->Commands.push_back(std::move(record));
            return Result<CommandRef>::Success(CommandRef{id});
        } catch (const std::exception& exception) {
            return Result<CommandRef>::Failure(
                "system_host.command_allocation_failed",
                exception.what());
        } catch (...) {
            return Result<CommandRef>::Failure(
                "system_host.command_allocation_failed",
                "Core could not allocate a persistent Command instance.");
        }
    }

    template <typename T, typename... Args>
    Result<CommandRef> Bind(
        CommandGroupRef group,
        CommandSpec spec,
        Args&&... args) {
        if (!Contains(group)) {
            return Result<CommandRef>::Failure(
                "system_host.invalid_command_group",
                "A command can bind only to a candidate CommandGroup.");
        }
        auto command = Bind<T>(std::move(spec), std::forward<Args>(args)...);
        if (!command) {
            return command;
        }
        auto added = AddToGroup(group, command.Value());
        if (!added) {
            static_cast<void>(Remove(command.Value()));
            return Result<CommandRef>::Failure(added.GetError());
        }
        return command;
    }

    Result<void> DeclareCheckPoint(CheckPointSpec spec);
    Result<void> DeclareTrigger(TriggerSpec spec);
    Result<CommandGroupRef> DeclareCommandGroup(CommandGroupSpec spec);
    Result<void> AddToGroup(CommandGroupRef group, CommandRef command);
    Result<void> DependsOn(CommandRef command, CommandRef dependency);

    template <typename TPort>
    Result<void> Export(CommandRef command, std::string name = {}) {
        static_assert(HasStableTypeId<TPort>);
        if (name.empty()) {
            name = std::string(TPort::TyeStableTypeName);
        }
        return ExportUntyped(StableTypeIdOf<TPort>(), std::move(name), command);
    }

    Result<void> Export(
        TypeId port,
        CommandRef command,
        std::string name = {}) {
        return ExportUntyped(port, std::move(name), command);
    }

    Result<void> Remove(CommandRef command);
    Result<void> Remove(CommandGroupRef group);
    Result<void> Commit();
    [[nodiscard]] const std::vector<Error>& Diagnostics() const noexcept {
        return _diagnostics;
    }

private:
    friend class ISystemHost;
    friend class SystemHostTopologyTransaction;
    SystemHostUpdate(
        ISystemHost& host,
        std::shared_ptr<HostPlan> candidate) noexcept
        : _host(&host), _candidate(std::move(candidate)) {}

    Result<void> ExportUntyped(TypeId port, std::string name, CommandRef command);
    [[nodiscard]] bool Contains(LogicalCommandId command) const noexcept;
    [[nodiscard]] bool Contains(CommandGroupRef group) const noexcept;

    ISystemHost* _host = nullptr;
    std::shared_ptr<HostPlan> _candidate;
    std::vector<Error> _diagnostics;
    bool _committed = false;
};

template <CommandFormat TUpstreamCommand>
class SystemHost : public ISystemHost {
public:
    using OutputCommand = TUpstreamCommand;
    using Builder = CommandPackageBuilder<TUpstreamCommand>;

    SystemHost(
        std::string name,
        ModuleGenerationOwner owner,
        ExecutionAffinity affinity = ExecutionAffinity::AnyWorker)
        : ISystemHost(std::move(name), owner, affinity) {
        RegisterInput<TUpstreamCommand>(
            [](const CommandPackage<TUpstreamCommand>& input,
               Builder& output,
               HostBuildContext&) -> Result<void> {
                return output.Merge(CommandPackage<TUpstreamCommand>(input));
            });
    }

    SystemHost(
        std::string name,
        CodeOwnerHandle owner,
        ExecutionAffinity affinity = ExecutionAffinity::AnyWorker)
        : SystemHost(
              std::move(name),
              ModuleGenerationOwner{owner, owner.IsValid() ? 1u : 0u},
              affinity) {}

    [[nodiscard]] CommandFormatView OutputFormat() const noexcept override {
        return CommandFormatOf<TUpstreamCommand>();
    }

    [[nodiscard]] bool AcceptsInput(
        CommandFormatView format) const noexcept override {
        auto lock = detail::LockSystemHostMutex(_inputMutex);
        const auto found = _inputs.find(format.Type);
        return found != _inputs.end() && found->second.Format == format;
    }

    template <CommandFormat TInput, typename Translator>
    void RegisterInput(Translator&& translator) {
        Input input;
        input.Format = CommandFormatOf<TInput>();
        input.Translate = [function = std::forward<Translator>(translator)](
                              const ErasedCommandPackage& erased,
                              Builder& output,
                              HostBuildContext& context) mutable -> Result<void> {
            const auto* typed = erased.As<TInput>();
            if (typed == nullptr) {
                return Result<void>::Failure(
                    "system_host.command_format_mismatch",
                    "A child command package did not match its registered input format.");
            }
            return function(*typed, output, context);
        };
        {
            auto lock = detail::LockSystemHostMutex(_inputMutex);
            _inputs.insert_or_assign(input.Format.Type, std::move(input));
            MarkLocalChanged();
        }
    }

    Result<ErasedCommandPackage> BuildErased(
        HostBuildContext& context) const override {
        const auto revision = Revision();
        const auto scopeInputs = CaptureScopeBuildInputs();
        const auto plan = Plan();
        auto scope = context.PushCheckPointScope(Id(), plan->CheckPoints);
        if (!scope) {
            return Result<ErasedCommandPackage>::Failure(scope.GetError());
        }
        struct ScopeGuard final {
            HostBuildContext& Context;
            ~ScopeGuard() { Context.PopCheckPointScope(); }
        } scopeGuard{context};
        const auto children = Children();
        const auto capabilityProviderFingerprint =
            context.CapabilityProviderScopeFingerprint();
        const auto capabilityProviderScope =
            context.CapabilityProviderScope();
        const auto capabilityProviderScopeSpecified =
            context.CapabilityProviderScopeSpecified();
        const auto& optionalCommandSelection =
            context._selectedOptionalCommands;
        const auto optionalCommandSelectionSpecified =
            context._optionalCommandSelectionSpecified;
        std::vector<ModuleGenerationOwner> capabilityProviderSnapshot(
            capabilityProviderScope.begin(), capabilityProviderScope.end());
        std::vector<ErasedCommandPackage> childPackages;
        childPackages.reserve(children.size());
        for (const auto* child : children) {
            auto package = child->BuildErased(context);
            if (!package) {
                return package;
            }
            childPackages.push_back(std::move(package).Value());
        }
        // Candidate topology transactions intentionally avoid bumping the
        // published parent revision while projecting a staged connection.
        // Hash the resulting child package identities so a changed descendant
        // invalidates every ancestor cache, even when no public revision was
        // marked during the projection.
        std::uint64_t childFingerprint = 1469598103934665603ull;
        for (std::size_t index = 0; index < childPackages.size(); ++index) {
            const auto append = [&](std::uint64_t value) {
                childFingerprint ^= value;
                childFingerprint *= 1099511628211ull;
            };
            append(children[index] == nullptr ? 0 : children[index]->Id());
            append(reinterpret_cast<std::uintptr_t>(
                childPackages[index].Storage.get()));
            append(childPackages[index].Format.Type);
            append(childPackages[index].SourceRevision);
        }

        if (!context.CommandBindingsDeferredForAbiExport()) {
            auto lock = detail::LockSystemHostMutex(_cacheMutex);
            auto cachedInputs = _cachedPackageStorage.lock();
            auto cachedStorage = cachedInputs ? cachedInputs->Package.lock() : nullptr;
            if (cachedStorage && _cachedRevision == revision &&
                _cachedCheckPointFingerprint ==
                    context.VisibleCheckPointFingerprint() &&
                _cachedChildFingerprint == childFingerprint &&
                _cachedCapabilityProviderFingerprint ==
                    capabilityProviderFingerprint &&
                _cachedCapabilityProviderScopeSpecified ==
                    capabilityProviderScopeSpecified &&
                _cachedCapabilityProviderScope == capabilityProviderSnapshot &&
                _cachedOptionalCommandSelectionSpecified ==
                    optionalCommandSelectionSpecified &&
                _cachedOptionalCommandSelection == optionalCommandSelection &&
                cachedInputs->Scopes.size() == scopeInputs.size() &&
                std::equal(cachedInputs->Scopes.begin(), cachedInputs->Scopes.end(), scopeInputs.begin(),
                    [](const auto& previous, const auto& current) { return previous[0] == current[0] && previous[1] == current[1]; })) {
                if (CaptureScopeBuildInputs() != scopeInputs)
                    return Result<ErasedCommandPackage>::Failure("system_host.scope_changed_during_build",
                        "A SystemHost ancestry changed while its cached package was being qualified.");
                return Result<ErasedCommandPackage>::Success(
                    ErasedCommandPackage{
                        _cachedPackageFormat,
                        _cachedPackageSourceHost,
                        _cachedPackageSourceRevision,
                        std::move(cachedStorage)});
            }
        }

        Builder builder(Id(), revision);
        if (SourcePlanFingerprint()) {
            builder.AddSourcePlanInput(Id(), SourcePlanFingerprint());
            builder.Retain(CodeLifetime());
        }
        if (context.CommandBindingsDeferredForAbiExport()) {
            auto recorded = builder.AddHost({Id(), 0, Name(), Affinity()});
            if (!recorded) return Result<ErasedCommandPackage>::Failure(recorded.GetError());
        }
        for (const auto& child : childPackages) {
            Input input;
            {
                auto lock = detail::LockSystemHostMutex(_inputMutex);
                const auto found = _inputs.find(child.Format.Type);
                if (found == _inputs.end() || found->second.Format != child.Format) {
                    return Result<ErasedCommandPackage>::Failure(
                        "system_host.parent_format_rejected",
                        "A parent SystemHost cannot consume a child command format.");
                }
                input = found->second;
            }
            auto translated = input.Translate(child, builder, context);
            if (!translated) {
                return Result<ErasedCommandPackage>::Failure(translated.GetError());
            }
        }
        for (const auto& declaration : plan->CheckPoints) {
            ScopedCheckPointDefinition translated;
            translated.Point = ScopedCheckPoint{
                Id(), declaration.Point.Id};
            translated.StableName =
                std::string(declaration.Point.StableName);
            for (const auto& point : declaration.Before) {
                auto resolved = context.Resolve(point);
                if (!resolved) {
                    return Result<ErasedCommandPackage>::Failure(resolved.GetError());
                }
                translated.Before.push_back(resolved.Value());
            }
            for (const auto& point : declaration.After) {
                auto resolved = context.Resolve(point);
                if (!resolved) {
                    return Result<ErasedCommandPackage>::Failure(resolved.GetError());
                }
                translated.After.push_back(resolved.Value());
            }
            auto added = builder.AddCheckPoint(std::move(translated));
            if (!added) {
                return Result<ErasedCommandPackage>::Failure(added.GetError());
            }
        }
        auto local = TranslateLocal(context, builder);
        if (!local) {
            return Result<ErasedCommandPackage>::Failure(local.GetError());
        }
        if (Revision() != revision || CaptureScopeBuildInputs() != scopeInputs) {
            return Result<ErasedCommandPackage>::Failure(
                "system_host.revision_changed_during_build",
                "A SystemHost changed while its candidate package was being built.");
        }
        std::vector<std::shared_ptr<const void>> childStorage;
        childStorage.reserve(childPackages.size());
        for (const auto& child : childPackages) {
            childStorage.push_back(child.Storage);
        }
        std::shared_ptr<CachedBuildInputs> cacheInputs;
        if (!context.CommandBindingsDeferredForAbiExport()) {
            cacheInputs = std::make_shared<CachedBuildInputs>();
            cacheInputs->Scopes = scopeInputs;
            childStorage.push_back(cacheInputs);
        }
        auto erased = EraseCommandPackage(
            std::move(builder).Finish(), std::move(childStorage));
        if (!context.CommandBindingsDeferredForAbiExport()) {
            auto lock = detail::LockSystemHostMutex(_cacheMutex);
            _cachedRevision = revision;
            _cachedCheckPointFingerprint =
                context.VisibleCheckPointFingerprint();
            _cachedChildFingerprint = childFingerprint;
            _cachedCapabilityProviderFingerprint =
                capabilityProviderFingerprint;
            _cachedCapabilityProviderScopeSpecified =
                capabilityProviderScopeSpecified;
            _cachedCapabilityProviderScope =
                std::move(capabilityProviderSnapshot);
            _cachedOptionalCommandSelectionSpecified =
                optionalCommandSelectionSpecified;
            _cachedOptionalCommandSelection = optionalCommandSelection;
            _cachedPackageFormat = erased.Format;
            _cachedPackageSourceHost = erased.SourceHost;
            _cachedPackageSourceRevision = erased.SourceRevision;
            cacheInputs->Package = erased.Storage;
            _cachedPackageStorage = cacheInputs;
        }
        return Result<ErasedCommandPackage>::Success(std::move(erased));
    }

    Result<CommandPackage<SchedulerCommand>> BuildCAbiPackage(
        HostBuildContext& context) const override {
        auto erased = BuildErased(context);
        if (!erased) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(erased.GetError());
        }
        const auto* source = erased.Value().template As<TUpstreamCommand>();
        if (source == nullptr) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(
                "system_host.c_abi_command_format_mismatch",
                "The ABI 13 snapshot could not normalize its Command format.");
        }
        CommandPackageBuilder<SchedulerCommand> output(
            source->SourceHost, source->SourceRevision);
        auto transformed = output.TransformFrom(
            *source,
            [](const TUpstreamCommand& input) {
                if constexpr (PersistentCommandOutput<TUpstreamCommand>) {
                    SchedulerCommand command;
                    command.Name = input.Name;
                    command.Affinity = input.Affinity;
                    command.Scopes = input.Scopes;
                    command.Owner = input.Owner;
                    command.Instance = input.Instance;
                    command.Contexts = input.Contexts;
                    command.Invoke = input.Invoke;
                    return Result<SchedulerCommand>::Success(
                        std::move(command));
                } else {
                    return Result<SchedulerCommand>::Failure(
                        "system_host.c_abi_command_format_unsupported",
                        "The ABI 13 snapshot requires a persistent Command output format.");
                }
            });
        if (!transformed) {
            return Result<CommandPackage<SchedulerCommand>>::Failure(transformed.GetError());
        }
        return Result<CommandPackage<SchedulerCommand>>::Success(
            std::move(output).Finish());
    }

protected:
    Result<ErasedCommandPackage> BuildLocalErased(
        HostBuildContext& context) const {
        const auto revision = LocalRevision();
        const auto checkPointRevision = CheckPointRevision();
        const auto scopeInputs = CaptureScopeBuildInputs();
        const auto plan = Plan();
        auto scope = context.PushCheckPointScope(Id(), plan->CheckPoints);
        if (!scope) {
            return Result<ErasedCommandPackage>::Failure(scope.GetError());
        }
        struct ScopeGuard final {
            HostBuildContext& Context;
            ~ScopeGuard() { Context.PopCheckPointScope(); }
        } scopeGuard{context};

        Builder builder(Id(), revision);
        if (SourcePlanFingerprint()) {
            builder.AddSourcePlanInput(Id(), SourcePlanFingerprint());
            builder.Retain(CodeLifetime());
        }
        auto declarations = AddCheckPointDeclarations(
            *plan, context, builder);
        if (!declarations) {
            return Result<ErasedCommandPackage>::Failure(declarations.GetError());
        }
        auto local = TranslateLocal(context, builder);
        if (!local) {
            return Result<ErasedCommandPackage>::Failure(local.GetError());
        }
        if (LocalRevision() != revision ||
            CheckPointRevision() != checkPointRevision || CaptureScopeBuildInputs() != scopeInputs) {
            return Result<ErasedCommandPackage>::Failure(
                "system_host.local_revision_changed_during_build",
                "A SystemHost local declaration changed while its plan unit was being built.");
        }
        return Result<ErasedCommandPackage>::Success(
            EraseCommandPackage(std::move(builder).Finish()));
    }

    Result<ErasedCommandPackage> BuildChildErased(
        const ISystemHost& child,
        HostBuildContext& context) const {
        if (child.Parent() != this) {
            return Result<ErasedCommandPackage>::Failure(
                "system_host.plan_child_not_attached",
                "A sliced plan unit can translate only a direct child SystemHost.");
        }
        const auto localRevision = LocalRevision();
        const auto checkPointRevision = CheckPointRevision();
        const auto scopeInputs = CaptureScopeBuildInputs();
        const auto childRevision = child.Revision();
        const auto plan = Plan();
        auto scope = context.PushCheckPointScope(Id(), plan->CheckPoints);
        if (!scope) {
            return Result<ErasedCommandPackage>::Failure(scope.GetError());
        }
        struct ScopeGuard final {
            HostBuildContext& Context;
            ~ScopeGuard() { Context.PopCheckPointScope(); }
        } scopeGuard{context};

        auto childPackage = child.BuildErased(context);
        if (!childPackage) {
            return childPackage;
        }
        Builder builder(child.Id(), childRevision);
        auto translated = TranslateInputPackage(
            childPackage.Value(), builder, context);
        if (!translated) {
            return Result<ErasedCommandPackage>::Failure(translated.GetError());
        }
        auto declarations = AddCheckPointDeclarations(
            *plan, context, builder);
        if (!declarations) {
            return Result<ErasedCommandPackage>::Failure(declarations.GetError());
        }
        auto finalized = FinalizeChildTranslation(context, builder);
        if (!finalized) {
            return Result<ErasedCommandPackage>::Failure(finalized.GetError());
        }
        if (LocalRevision() != localRevision ||
            CheckPointRevision() != checkPointRevision || CaptureScopeBuildInputs() != scopeInputs ||
            child.Revision() != childRevision || child.Parent() != this) {
            return Result<ErasedCommandPackage>::Failure(
                "system_host.child_revision_changed_during_build",
                "A parent or child SystemHost changed while its sliced plan unit was being built.");
        }
        return Result<ErasedCommandPackage>::Success(
            EraseCommandPackage(std::move(builder).Finish()));
    }

    virtual Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const {
        const auto plan = Plan();
        if constexpr (!PersistentCommandOutput<TUpstreamCommand>) {
            if (!plan->Commands.empty()) {
                return Result<void>::Failure(
                    "system_host.local_translator_missing",
                    "A typed SystemHost must translate its local Commands into the parent format.");
            }
            return Result<void>::Success();
        } else {
            std::unordered_map<LogicalCommandId, ExecutionNodeId, LogicalCommandIdHash>
                nodes;
            for (const auto& record : plan->Commands) {
                const bool admitted = context.AdmitCommand(record->Registration);
                if (admitted) {
                    auto lock = detail::LockSystemHostMutex(record->BindingMutex);
                    if (!record->BindingAttempted &&
                        !context.CommandBindingsDeferredForAbiExport()) {
                        if (context._ownsFirstBind && !context._ownsFirstBind(context._bindAuthority, *record)) {
                            // A borrowed resident instance cannot be rolled back:
                            // its author callback can mutate arbitrary local state.
                            // Refuse before touching the record or calling Bind.
                            return Result<void>::Failure("system_host.candidate_bind_not_owned",
                                "A candidate may first-bind only its own prepared Command instance.");
                        }
                        auto contexts = CaptureCommandContexts();
                        auto declarations = std::make_shared<CommandBindingState>();
                        CommandBindContext bind(
                            record->Id,
                            contexts,
                            declarations,
                            record->Owner,
                            context.CapabilityProviderScope(),
                            context.CapabilityProviderScopeSpecified());
                        context.ConfigureControlDeclarations(bind);
                        // The original record owns first-bind admission. Keep
                        // mutable callback output private until it returns;
                        // concurrent builds/diagnostics see only this complete
                        // pending result, never a partially written recorder.
                        record->BindingDiagnostics = {{"system_host.command_bind_pending",
                            "The original first Bind invocation has not returned."}};
                        record->BindingAttempted = true;
                        lock.unlock();
                        record->Bind(record->Instance.get(), bind);
                        auto diagnostics = context.TakeBindDiagnostics(bind);
                        lock = detail::LockSystemHostMutex(record->BindingMutex);
                        record->Contexts = bind.Contexts();
                        record->Binding = std::move(declarations);
                        record->BindingDiagnostics = std::move(diagnostics);
                    }
                    if (!record->BindingDiagnostics.empty()) {
                        context.Diagnostics.insert(
                            context.Diagnostics.end(),
                            record->BindingDiagnostics.begin(),
                            record->BindingDiagnostics.end());
                        const auto& failure =
                            record->BindingDiagnostics.front();
                        return Result<void>::Failure(
                            "system_host.command_bind_failed",
                            failure.Message().empty()
                                ? "A persistent Command failed while binding its context."
                                : failure.Message());
                    }
                    if (context.CommandBindingsDeferredForAbiExport() &&
                        record->Contexts == nullptr) {
                        record->Contexts = CaptureCommandContexts();
                    }
                    const auto providerScope =
                        context.CapabilityProviderScope();
                    if (context.CapabilityProviderScopeSpecified() &&
                        record->Binding != nullptr) {
                        for (const auto& capability :
                             record->Binding->Capabilities) {
                            if (std::find(
                                    providerScope.begin(),
                                    providerScope.end(),
                                    capability.Provider) != providerScope.end()) {
                                continue;
                            }
                            Error failure{
                                "system_host.command_capability_scope_stale",
                                "A persistent Command Capability provider is no longer present in the current plan scope."};
                            context.Diagnostics.push_back(failure);
                            return Result<void>::Failure(std::move(failure));
                        }
                        for (const auto& control :
                             record->Binding->Controls) {
                            if (std::find(
                                    providerScope.begin(),
                                    providerScope.end(),
                                    control.Provider) != providerScope.end()) {
                                continue;
                            }
                            Error failure{
                                "system_host.command_control_scope_stale",
                                "A persistent Command typed Control provider is no longer present in the current plan scope."};
                            context.Diagnostics.push_back(failure);
                            return Result<void>::Failure(std::move(failure));
                        }
                    }
                }
                const ExecutionNodeId node{record->Id, 0};
                TUpstreamCommand command;
                command.Name = record->Spec.Name;
                command.Affinity =
                    Affinity() == ExecutionAffinity::SchedulerThread ||
                            record->Spec.Affinity ==
                                ExecutionAffinity::SchedulerThread
                        ? ExecutionAffinity::SchedulerThread
                        : ExecutionAffinity::AnyWorker;
                command.Scopes = EffectiveScopes();
                if (record->Binding != nullptr) {
                    for (const auto scope : record->Binding->Scopes) {
                        command.Scopes.Add(scope);
                    }
                }
                command.Owner = record->Owner;
                command.Instance = record->Instance;
                command.Contexts = record->Contexts;
                command.Invoke = record->Run;
                std::shared_ptr<const DeferredCommandBinding> deferredBinding;
                if (context.CommandBindingsDeferredForAbiExport()) {
                    deferredBinding = std::make_shared<DeferredCommandBinding>(
                        DeferredCommandBinding{
                            record->Id,
                            record->Owner,
                            record->Instance,
                            record->Contexts,
                            record->Bind,record->PrepareBindingInstance});
                }
                auto added = output.AddNode(
                    node, std::move(command), std::move(deferredBinding),
                    record->Registration);
                if (!added) {
                    return added;
                }
                nodes.emplace(record->Id, node);
                output.Retain(record->CodeLifetime);
                if (!admitted) continue;

                std::vector<CheckPoint> before = record->Spec.Before;
                std::vector<CheckPoint> after = record->Spec.After;
                for (const auto& membership : plan->GroupMemberships) {
                    if (membership.Command != record->Id) {
                        continue;
                    }
                    const auto group = std::find_if(
                        plan->Groups.begin(),
                        plan->Groups.end(),
                        [&](const auto& candidate) {
                            return candidate.Ref == membership.Group;
                        });
                    if (group == plan->Groups.end()) {
                        return Result<void>::Failure(
                            "system_host.missing_command_group",
                            "A command references a missing CommandGroup.");
                    }
                    before.insert(
                        before.end(),
                        group->Spec.Before.begin(),
                        group->Spec.Before.end());
                    after.insert(
                        after.end(),
                        group->Spec.After.begin(),
                        group->Spec.After.end());
                }
                CommandCheckPointPlacement placement;
                placement.Boundary = CommandBoundary{{node}, {node}};
                const auto resolve = [&](const auto& source, auto& target)
                    -> Result<void> {
                    for (const auto& point : source) {
                        auto resolved = context.Resolve(point);
                        if (!resolved) {
                            return Result<void>::Failure(resolved.GetError());
                        }
                        if (std::find(
                                target.begin(),
                                target.end(),
                                resolved.Value()) == target.end()) {
                            target.push_back(resolved.Value());
                        }
                    }
                    return Result<void>::Success();
                };
                auto beforeResolved = resolve(before, placement.Before);
                if (!beforeResolved) {
                    return beforeResolved;
                }
                auto afterResolved = resolve(after, placement.After);
                if (!afterResolved) {
                    return afterResolved;
                }
                if (!placement.Before.empty() || !placement.After.empty()) {
                    auto placed = output.AddPlacement(std::move(placement));
                    if (!placed) {
                        return placed;
                    }
                }
                if (record->Binding != nullptr) {
                    output.RetainHostAccess(record->Binding->HostAccessGrants());
                    for (const auto& access : record->Binding->Accesses) {
                        auto addedAccess = output.AddAccess(
                            CommandAccessBoundary{
                                record->Id,
                                access.Key,
                                access.Mode,
                                access.DebugName,
                                CommandBoundary{{node}, {node}},
                                0,
                                access.Layout,
                            });
                        if (!addedAccess) {
                            return addedAccess;
                        }
                    }
                    for (const auto& capability :
                         record->Binding->Capabilities) {
                        auto addedCapability =
                            output.AddCapability(capability);
                        if (!addedCapability) {
                            return addedCapability;
                        }
                    }
                }
            }
            for (const auto& source : plan->Triggers) {
                const auto producer = nodes.find(source.Producer.Id);
                auto release = context.Resolve(source.ReleasePoint);
                if (producer == nodes.end() || !release)
                    return Result<void>::Failure("system_host.trigger_source_missing", "A Trigger requires a live Producer and visible release CheckPoint.");
                CommandTriggerDefinition trigger{Id(), source.Trigger, producer->second, release.Value(), {}, source.QueueDepth};
                for (const auto& target : source.Targets) {
                    const auto found = nodes.find(target.Command.Id);
                    if (found == nodes.end()) return Result<void>::Failure("system_host.trigger_target_missing", "A Trigger references a removed Command.");
                    trigger.Targets.push_back({found->second, target.Policy});
                }
                auto added = output.AddTrigger(std::move(trigger));
                if (!added) return added;
            }
            for (const auto& edge : plan->Dependencies) {
                const auto command = nodes.find(edge.Command);
                const auto dependency = nodes.find(edge.Dependency);
                if (command == nodes.end() || dependency == nodes.end()) {
                    return Result<void>::Failure(
                        "system_host.missing_local_dependency",
                        "A local dependency references a missing persistent Command.");
                }
                auto added = output.AddEdge(dependency->second, command->second);
                if (!added) {
                    return added;
                }
            }
            for (const auto& exported : plan->Exports) {
                const auto node = nodes.find(exported.Command);
                if (node == nodes.end()) {
                    return Result<void>::Failure(
                        "system_host.missing_export_command",
                        "A command export references a missing persistent Command.");
                }
                auto added = output.Export(
                    exported.Port,
                    exported.Name,
                    CommandBoundary{{node->second}, {node->second}});
                if (!added) {
                    return added;
                }
            }
            return Result<void>::Success();
        }
    }

    virtual Result<void> FinalizeChildTranslation(
        HostBuildContext&,
        Builder&) const {
        return Result<void>::Success();
    }

private:
    struct Input;

    Result<void> TranslateInputPackage(
        const ErasedCommandPackage& child,
        Builder& output,
        HostBuildContext& context) const {
        Input input;
        {
            auto lock = detail::LockSystemHostMutex(_inputMutex);
            const auto found = _inputs.find(child.Format.Type);
            if (found == _inputs.end() || found->second.Format != child.Format) {
                return Result<void>::Failure(
                    "system_host.parent_format_rejected",
                    "A parent SystemHost cannot consume a child command format.");
            }
            input = found->second;
        }
        return input.Translate(child, output, context);
    }

    Result<void> AddCheckPointDeclarations(
        const HostPlan& plan,
        HostBuildContext& context,
        Builder& output) const {
        for (const auto& declaration : plan.CheckPoints) {
            ScopedCheckPointDefinition translated;
            translated.Point = ScopedCheckPoint{
                Id(), declaration.Point.Id};
            translated.StableName =
                std::string(declaration.Point.StableName);
            for (const auto& point : declaration.Before) {
                auto resolved = context.Resolve(point);
                if (!resolved) {
                    return Result<void>::Failure(resolved.GetError());
                }
                translated.Before.push_back(resolved.Value());
            }
            for (const auto& point : declaration.After) {
                auto resolved = context.Resolve(point);
                if (!resolved) {
                    return Result<void>::Failure(resolved.GetError());
                }
                translated.After.push_back(resolved.Value());
            }
            auto added = output.AddCheckPoint(std::move(translated));
            if (!added) {
                return added;
            }
        }
        return Result<void>::Success();
    }

    struct Input final {
        CommandFormatView Format;
        std::function<Result<void>(
            const ErasedCommandPackage&,
            Builder&,
            HostBuildContext&)> Translate;
    };

    mutable std::mutex _inputMutex;
    std::unordered_map<TypeId, Input> _inputs;
    mutable std::mutex _cacheMutex;
    mutable std::uint64_t _cachedRevision = 0;
    mutable std::uint64_t _cachedCheckPointFingerprint = 0;
    mutable std::uint64_t _cachedChildFingerprint = 0;
    mutable std::uint64_t _cachedCapabilityProviderFingerprint = 0;
    mutable bool _cachedCapabilityProviderScopeSpecified = false;
    mutable std::vector<ModuleGenerationOwner>
        _cachedCapabilityProviderScope;
    mutable std::vector<TypeId> _cachedOptionalCommandSelection;
    mutable bool _cachedOptionalCommandSelectionSpecified = false;
    // Translation caches must never become an independent lifetime owner for
    // Command instances or module code. Published/candidate plans own package
    // storage; the cache only reuses storage while one of those owners exists.
    mutable CommandFormatView _cachedPackageFormat;
    mutable SystemHostId _cachedPackageSourceHost = 0;
    mutable std::uint64_t _cachedPackageSourceRevision = 0;
    struct CachedBuildInputs final {
        std::vector<std::array<std::uint64_t, 3>> Scopes;
        std::weak_ptr<const void> Package;
    };
    // The package's existing dependency owner holds this immutable input;
    // both links back to package storage/cache stay weak. No Host field grows.
    static_assert(sizeof(std::weak_ptr<const CachedBuildInputs>) == sizeof(std::weak_ptr<const void>));
    static_assert(alignof(std::weak_ptr<const CachedBuildInputs>) == alignof(std::weak_ptr<const void>));
    mutable std::weak_ptr<const CachedBuildInputs> _cachedPackageStorage;
};

using SchedulerSystemHost = SystemHost<SchedulerCommand>;

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_BASE_SYSTEM_HOST_HPP

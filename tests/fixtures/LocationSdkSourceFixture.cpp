#include "LocationSourceFixture.h"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <stdexcept>
#include <cstdlib>
#include <WorldManager/include/Interface/tye/world/WorldContext.hpp>

using namespace tye;
namespace {
LocationSourceEvidence DefaultEvidence = [] {
    LocationSourceEvidence evidence{};
    evidence.Mode = evidence.Executable = evidence.Installation = evidence.QuiesceMode = 1;
    return evidence;
}();
LocationSourceEvidence* Evidence = &DefaultEvidence;
struct LocationLoadType { static constexpr const char* TyeStableTypeName = "tye.fake.mesh"; };
struct Command {
    LocationSourceEvidence* E;
    unsigned* State;
    bool* Provider = nullptr;
    unsigned Slot = 0;
    ControlBinding<LocationControlApi> Binding;
    ControlLease<LocationControlApi> Held;
    const WorldContext* BoundWorld = nullptr;
    ResourceLoadDeclaration<LocationLoadType> Resource;
    bool BindAttempted=false;
    Command(LocationSourceEvidence* e, unsigned* state, bool* provider = nullptr,
        unsigned slot = 0, SystemHostId source = 0)
        : E(e), State(state), Provider(provider), Slot(slot), SourceHost(source) {}
    void Bind(CommandBindContext& context) noexcept {
        if(E->Ordinary && BindAttempted){++E->BadOrder;context.Reject("fixture.binding_repeated","An exported candidate rebound the same native instance.");return;}
        BindAttempted=true;
        ++E->CommandBinds;
        if (!E->Live) ++E->BadOrder;
        if (E->Control && (E->Snapshots != 1 || E->Releases != 1)) ++E->BadOrder;
        if (E->Observe) E->Observe(E->Host, 3);
        if (E->RuntimeFailure == 2) context.Reject("fixture.bind_rejected", "SDK Bind declined");
        if (E->ControlBorrow && !E->Mixed && Provider && !*Provider) {
            auto target = E->StaticControl ? context.Get<StaticContext>().Get<LocationControlApi>() : context.Get<WorldContext>().Get<LocationControlApi>();
            auto bound = Slot ? context.Write(target) : context.Read(target);
            if (!bound) context.Reject(bound.GetError().Code(), bound.GetError().Message());
            else Binding = std::move(bound).Value();
        }
        if (E->RemoteContextChecks && !E->StaticControl) {
            BoundWorld = &context.Get<WorldContext>();
            if (&BoundWorld->GetStaticContext() != E->ExpectedStaticContext ||
                !BoundWorld->GetStaticContext().IsWorldActive(BoundWorld->GetWorld())) ++E->BadOrder;
            ++E->ContextChecks;
        }
        if (E->RemoteContextChecks && E->Observe) E->Observe(E->Host, 15);
        if (E->ResourceMode) {
            auto declared = context.DeclareLoad<LocationLoadType>("remote.fbx");
            if (!declared) context.Reject(declared.GetError().Code(), declared.GetError().Message());
            else Resource = declared.Value();
        }
        if (BoundWorld) {
            if (!BoundWorld->IsValid() || !BoundWorld->GetStaticContext().IsWorldActive(BoundWorld->GetWorld())) ++E->BadOrder;
            ++E->ContextChecks;
        }
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        if (E->ResourceMode) {
            auto resource = context.Resolve(Resource);
            if (!resource || !resource.Value().IsValid()) ++E->BadOrder;
            else ++E->ResourceResolved;
        }
        if (BoundWorld) {
            if (&context.Get<WorldContext>() != BoundWorld ||
                &BoundWorld->GetStaticContext() != E->ExpectedStaticContext) ++E->BadOrder;
            ++E->ContextChecks;
        }
        ++E->Runs;
        LocationProjectTrace("run", E);
        if (E->Candidate && *State != (E->RestoreMode == 0 ? 42u : 0u)) ++E->BadOrder;
        if (!E->Live) ++E->BadOrder;
        if (E->Control && (E->Snapshots != 1 || E->Releases != 1)) ++E->BadOrder;
        if (E->Observe) E->Observe(E->Host, 4);
        if (E->RuntimeFailure == 4) return CommandResult::Fatal("fixture.named_fatal", "fatal before cancel finish");
        if (E->ControlBorrow && !E->Mixed && Provider && !*Provider) {
            // Host identity differs from the local Source graph identity.
            if (context.Command().Host != SourceHost) ++E->MappedIdentity;
            auto borrowed = Slot ? context.Write(Binding) : context.Read(Binding);
            if (E->ExpectedDenied) {
                if (!borrowed && borrowed.GetError().Code() == "control.location_execution_mismatch") ++E->Denied;
                else ++E->BadOrder;
                return CommandResult::Success();
            }
            if (!borrowed) return CommandResult::Failure(Severity::RecoverableError, borrowed.GetError());
            auto lease = std::move(borrowed).Value();
            E->LastProvider = lease.Instance();
            if (Slot) {
                if (lease.Api().Read(lease.Instance()) != *State) ++E->BadOrder;
                lease.Api().Write(lease.Instance(), ++*State); ++E->Writes;
                if (lease.Api().Read(lease.Instance()) != *State) ++E->BadOrder;
                Held = std::move(lease); E->Consumer = this;
                E->CheckExpired = [](void* p) -> uint32_t { auto* command = static_cast<Command*>(p); return !command->Held && command->Held.Instance() == nullptr; };
            } else { if (lease.Api().Read(lease.Instance()) != *State) ++E->BadOrder;
                ++E->Reads; if (!lease.Release()) ++E->BadOrder; }
        }
        if (E->ControlBorrow && E->RuntimeFailure == 3 && Slot) return CommandResult::Failure(Severity::RecoverableError, "fixture.borrow_return", "callback failed after borrow");
        if (E->ControlBorrow && E->RuntimeFailure == 7 && Slot) { auto result = CommandResult::Success(); result.Level = static_cast<Severity>(99); return result; }
        return CommandResult::Success();
    }
    SystemHostId SourceHost = 0;
    std::shared_ptr<Command> PrepareBindingInstance()const{return std::make_shared<Command>(E,State,Provider,Slot,SourceHost);}
};
struct Object;
Object* OrdinaryMutableSource=nullptr;
struct Object {
    static constexpr std::uint64_t ExecutionLocationRole = 9;
    SystemHost<SchedulerCommand> Host;
    unsigned State = 0;
    bool Provider = false;
    std::array<CommandRef,2> SourceCommands{};
    abi::ObjectHostContext OriginalContext;
    TyeAbiOpaqueHandle QuiesceToken{};
    std::uint32_t PrepareQuiesceCAbi(const TyeAbiObjectQuiesceContext& context, TyeAbiModuleError*) noexcept {
        ++Evidence->Prepares;
        LocationRecordPrepare(Evidence, this);
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 8);
        if (Evidence->QuiesceMode == 4 || (Evidence->QuiesceMode == 10 && Evidence->Prepares == 2) ||
            (Evidence->QuiesceMode >= 12 && Evidence->Prepares == 3) ||
            (Evidence->QuiesceMode == 16 && Evidence->Prepares == 5)) return 0;
        QuiesceToken = context.Transaction;
        return 1;
    }
    std::uint32_t CommitQuiesceCAbi(TyeAbiOpaqueHandle token, TyeAbiModuleError*) noexcept {
        ++Evidence->Commits;
        LocationRecordFinish(Evidence, this, 1);
        if (!QuiesceToken.Provider || std::memcmp(&token, &QuiesceToken, sizeof(token))) ++Evidence->BadOrder;
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 10);
        if (Evidence->QuiesceMode == 11 && Evidence->Commits == 2) return 0;
        if (Evidence->CommitFailures) { --Evidence->CommitFailures; return 0; }
        QuiesceToken = {};
        return 1;
    }
    std::uint32_t AbortQuiesceCAbi(TyeAbiOpaqueHandle token, TyeAbiModuleError* error) noexcept {
        ++Evidence->Aborts;
        LocationRecordFinish(Evidence, this, 0);
        if (!QuiesceToken.Provider || std::memcmp(&token, &QuiesceToken, sizeof(token))) ++Evidence->BadOrder;
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 11);
        if (Evidence->QuiesceMode == 6 && error)
            std::strcpy(error->Code, "world.location_quiesce_pending");
        if (Evidence->QuiesceMode == 6 || (Evidence->QuiesceMode >= 12 &&
            Evidence->PreparedObjects[0] == reinterpret_cast<uintptr_t>(this)) ||
            (Evidence->QuiesceMode == 16 && Evidence->Aborts == 3)) return 0;
        QuiesceToken = {};
        return 1;
    }
    std::uint32_t CaptureStateCAbi(TyeAbiStateWriter& writer, TyeAbiModuleError*) const noexcept {
        ++Evidence->Captures;
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 9);
        const std::uint8_t value = 73;
        if (Evidence->QuiesceMode == 5) return 0;
        const auto written = writer.Write(writer.Context, &value, sizeof(value));
        return Evidence->QuiesceMode == 9 ? 1 : written;
    }
    explicit Object(const abi::ObjectHostContext& context, bool provider = false)
        : Host("SDK.Named", {context.Owner, context.CodeGeneration},
            Evidence->RuntimeFailure == 6 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker), Provider(provider), OriginalContext(context) {
        ++Evidence->Constructs; ++Evidence->Live;
        LocationProjectTrace("construct", Evidence);
        if (Provider) {
            if (Evidence->Ordinary) OrdinaryMutableSource = this;
            return;
        }
        RebuildSource();
    }
    void RebuildSource(){
        auto update = Host.BeginUpdate();
        for(const auto command:SourceCommands)if(command.IsValid() && !update.Remove(command))throw std::runtime_error("SDK fixture original command removal failed");
        auto bound = update.Bind<Command>(CommandSpec{"SDK.Command",
            Evidence->RuntimeFailure == 5 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker}, Evidence, &State, &Provider, 0u, Host.Id());
        if (!bound) throw std::runtime_error("SDK fixture graph failed");
        std::array<CommandRef,2> next{};next[0]=bound.Value();
        if (Evidence->Topology) {
            auto second = update.Bind<Command>(CommandSpec{"SDK.Second"}, Evidence, &State, &Provider, 1u, Host.Id());
            if (!second || !update.DependsOn(second.Value(), bound.Value())) throw std::runtime_error("SDK topology graph failed");
            next[1]=second.Value();
        }
        if (!update.Commit()) throw std::runtime_error("SDK fixture graph failed");
        SourceCommands=next;
    }
    ~Object() {
        if(OrdinaryMutableSource==this)OrdinaryMutableSource=nullptr;
        if (Evidence->Candidate && !Evidence->Launcher && Evidence->Observe) Evidence->Observe(Evidence->Host, 6);
        ++Evidence->Destroys; --Evidence->Live;
        LocationProjectTrace("destroy", Evidence);
    }
    std::uint32_t BindControl(const abi::ControlBindContext& context, abi::ModuleError*) noexcept {
        ++Evidence->Binds;
        if (context.World != OriginalContext.World) ++Evidence->BadOrder;
        if (Evidence->Candidate && Evidence->Control && Evidence->Releases != 1) ++Evidence->BadOrder;
        return 1;
    }
    std::uint32_t RestoreStateCAbi(const TyeAbiStateReader& reader, TyeAbiModuleError*) noexcept {
        ++Evidence->Restores;
        if (!OriginalContext.CodeGeneration || !Evidence->Binds) ++Evidence->BadOrder;
        if (reader.Size > 1 || (!reader.Size && reader.Data)) ++Evidence->BadOrder;
        State = reader.Size ? *static_cast<const uint8_t*>(reader.Data) : 0;
        Evidence->RestoredValue = State;
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 7);
        return Evidence->RestoreMode != 3 && Evidence->RestoreMode != 5;
    }
    ISystemHost& GetSystemHost() noexcept { ++Evidence->GetsNew; return Host; }
};
// The explicit author path wraps the same object-owned SDK bridge to observe
// actual Snapshot/Release. The System below exercises automatic selection.
struct OtherOwnerObject : Object {
    using Object::Object;
    static constexpr std::uint64_t ExecutionLocationRole = 10;
};
struct LauncherObject : Object {
    abi::ObjectHostContext Context;
    abi::HostPortIdentity Port;
    explicit LauncherObject(const abi::ObjectHostContext& context) : Object(context), Context(context) {
        abi::HostPortRegistrationRequest request{.StructSize = sizeof(request), .Scope = abi::ObjectScope::Static,
            .Port = 713, .ProviderObject = 901, .World = context.World, .ContractVersion = 1,
            .CommandFormatVersion = 1, .ContractHash = 714, .CommandFormatHash = 715,
            .ProviderOwner = {context.Owner, context.CodeGeneration}};
        abi::ModuleError error{};
        if (context.World.IsValid() || !Context.Ports.Register ||
            !Context.Ports.Register(Context.Ports.Context, &request, &Port, &error)) ++Evidence->BadOrder;
        else ++Evidence->PortRegisters;
        ++request.ProviderOwner.CodeGeneration;
        abi::HostPortIdentity wrong;
        if (Context.Ports.Register(Context.Ports.Context, &request, &wrong, &error)) ++Evidence->BadOrder;
        else ++Evidence->PortRejects;
    }
    std::uint32_t BindControl(const abi::ControlBindContext& context, abi::ModuleError*) noexcept {
        ++Evidence->Binds;
        if (context.World != Context.World || context.Scope != abi::ObjectScope::Static) ++Evidence->BadOrder;
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 5);
        return Evidence->Failure != 8;
    }
    ~LauncherObject() {
        if (Evidence->Observe) Evidence->Observe(Evidence->Host, 6);
        abi::ModuleError error{};
        if (!Context.Ports.Unregister(Context.Ports.Context, Port, &error)) ++Evidence->BadOrder;
        else ++Evidence->PortUnregisters;
    }
};
template<class Base> struct ExplicitSource : Base {
    using Base::Base;
    TyeLocationPlanSourceV1 Inner{};
    // Both author methods exist: the selected new method must never fallback.
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1&, TyeAbiModuleError*) noexcept {
        ++Evidence->GetsOld; return 0;
    }
    std::uint32_t GetLocationPlanSourceCAbi(TyeLocationPlanSourceV1& out, TyeAbiModuleError* error) noexcept {
        if (Evidence->Failure == 1) return 0;
        auto* bridge = abi::CAbiCppObjectHostRegistry<ExplicitSource>::Find(this);
        if (!bridge || !bridge->ExportLocationSystemHost(this->GetSystemHost(), Base::ExecutionLocationRole, Inner, error)) return 0;
        out = Inner; out.Header.Context = this;
        out.Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash, TyeLocationPlanViewV1* view,
            std::uint32_t bytes, TyeAbiModuleError* error) -> std::uint32_t {
            auto& self = *static_cast<ExplicitSource*>(p);
            if (Evidence->Failure == 2) return 0;
            auto accepted = self.Inner.Snapshot(self.Inner.Header.Context, version, hash, view, bytes, error);
            // The registry borrows the current plan snapshot; it creates no
            // second snapshot and requires no separate ReleaseSnapshot call.
            if (accepted && version == 1 && hash == TYE_LOCATION_PLAN_VIEW_HASH)
                ++Evidence->Snapshots;
            return accepted;
        };
        out.ReleaseSnapshot = [](void* p, const TyeLocationPlanViewV1* view) {
            auto& self = *static_cast<ExplicitSource*>(p);
            self.Inner.ReleaseSnapshot(self.Inner.Header.Context, view); ++Evidence->Releases;
        };
        return 1;
    }
};
using ExplicitObject = ExplicitSource<Object>;
using ExplicitLauncher = ExplicitSource<LauncherObject>;
struct BorrowProvider : Object {
    explicit BorrowProvider(const abi::ObjectHostContext& context) : Object(context, true) {}
};
struct OrdinaryObject : Object {
    using Object::Object;
    static constexpr std::uint64_t ExecutionLocationRole = 0;
};
struct OrdinaryProvider : BorrowProvider {
    using BorrowProvider::BorrowProvider;
    static constexpr std::uint64_t ExecutionLocationRole = 0;
};
const LocationControlApi BorrowApi{
    [](const void* p) -> uint32_t { return static_cast<const BorrowProvider*>(p)->State; },
    [](void* p, uint32_t value) { static_cast<BorrowProvider*>(p)->State = value; }
};
struct PairedControl { explicit PairedControl(const abi::ObjectHostContext&) {} };
struct Root {
    abi::ControlDescriptor Control = abi::MakeHostInjectedControlDescriptor<ExplicitObject>(901, {"SDKControl", 10}, 9001);
    abi::SystemDescriptor System = abi::MakeHostInjectedSystemDescriptor<Object>(902, {"SDKSystem", 9}, 9002);
    abi::LauncherDescriptor Launcher;
    abi::HostPortDescriptor Port{.Port = 713, .Name = {"port", 4}, .ProviderObject = 901,
        .Scope = abi::ObjectScope::Static, .ContractVersion = 1, .CommandFormatVersion = 1,
        .ContractHash = 714, .CommandFormatHash = 715};
    abi::HostPortRequirementDescriptor Requirement{.Port = 713, .Name = {"port", 4}, .ConsumerObject = 901,
        .Scope = abi::ObjectScope::Static, .ContractVersion = 1, .CommandFormatVersion = 1,
        .ContractHash = 714, .CommandFormatHash = 715};
    TyeLocationSourceDeclarationV1 Declaration{sizeof(Declaration), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
        TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 256, 4096, 2, 16};
    abi::RuntimeModuleDescriptor Descriptor;
    std::unique_ptr<abi::RuntimeModuleCExportState> Export;
    Root() {
        if (Evidence->Role == 10)
            System = abi::MakeHostInjectedSystemDescriptor<OtherOwnerObject>(902, {"SDKSystem", 9}, 9002);
        Descriptor.StructSize = sizeof(Descriptor);
        Descriptor.ModuleId = {"fixture.location.sdk", 20}; Descriptor.DisplayName = Descriptor.ModuleId;
        Descriptor.Version = {"1.0.0", 5};
        if (Evidence->RuntimeFailure == 1) {
            Control.ExecutionLocationRole = 10; System.ExecutionLocationRole = 10;
        }
        if (Evidence->Launcher) {
            Control = abi::MakeHostInjectedControlDescriptor<PairedControl>(901, {"paired", 6}, 9001);
            Launcher = Evidence->Control ? abi::MakeLauncherDescriptor<ExplicitLauncher>(901, 901, 713, {"launcher", 8}, 1, 1, 711, 712) :
                abi::MakeLauncherDescriptor<LauncherObject>(901, 901, 713, {"launcher", 8}, 1, 1, 711, 712);
            if (Evidence->Installation) {
                Launcher.Activation = abi::LauncherActivation::AlwaysActive;
                Control.Type = 904; Launcher.Control = 904; Requirement.ConsumerObject = 904;
            }
            if (Evidence->RuntimeFailure == 1) Launcher.ExecutionLocationRole = 10;
            Descriptor.Kind = abi::RuntimeModuleKind::Launcher;
            Descriptor.Controls = &Control; Descriptor.ControlCount = 1;
            Descriptor.Launchers = &Launcher; Descriptor.LauncherCount = 1;
            Descriptor.HostPorts = &Port; Descriptor.HostPortCount = 1;
            Descriptor.RequiredHostPorts = &Requirement; Descriptor.RequiredHostPortCount = 1;
            Descriptor.Contracts = abi::MakeRuntimeContractSummary(std::array{Control}, std::array<abi::SystemDescriptor, 0>{},
                std::array{Port}, std::array{Requirement}, std::array{Launcher});
        }
        else if (Evidence->ControlBorrow) {
            Control = Evidence->Ordinary
                ? abi::MakeHostInjectedControlDescriptor<OrdinaryProvider>(9901, {"SDKProvider", 11}, 9902)
                : abi::MakeHostInjectedControlDescriptor<BorrowProvider>(9901, {"SDKProvider", 11}, 9902);
            if (Evidence->Ordinary)
                System = abi::MakeHostInjectedSystemDescriptor<OrdinaryObject>(902, {"SDKSystem", 9}, 9002);
            Control.Scope = Evidence->StaticControl ? abi::ObjectScope::Static : abi::ObjectScope::World;
            Control.AllowedAccess = abi::ControlAccessRead | abi::ControlAccessWrite;
            Control.InterfaceVersion = 1; Control.InterfaceSize = sizeof(BorrowApi); Control.Interface = &BorrowApi;
            Descriptor.Controls = &Control; Descriptor.ControlCount = 1;
            if (Evidence->CrossModule) {
                Descriptor.Contracts = abi::MakeRuntimeContractSummary(std::array{Control},
                    std::array<abi::SystemDescriptor, 0>{},
                    std::array<abi::HostPortDescriptor, 0>{},
                    std::array<abi::HostPortRequirementDescriptor, 0>{},
                    std::array<abi::LauncherDescriptor, 0>{});
            } else {
                Descriptor.Systems = &System; Descriptor.SystemCount = 1;
                Descriptor.Contracts = abi::MakeRuntimeContractSummary(std::array{Control}, std::array{System},
                    std::array<abi::HostPortDescriptor, 0>{}, std::array<abi::HostPortRequirementDescriptor, 0>{}, std::array<abi::LauncherDescriptor, 0>{});
            }
        }
        else if (Evidence->Control) { Descriptor.Controls = &Control; Descriptor.ControlCount = 1; }
        else { Descriptor.Systems = &System; Descriptor.SystemCount = 1;
            Descriptor.Contracts = abi::MakeRuntimeContractSummary(std::array<abi::ControlDescriptor, 0>{},
                std::array{System}, std::array<abi::HostPortDescriptor, 0>{},
                std::array<abi::HostPortRequirementDescriptor, 0>{}, std::array<abi::LauncherDescriptor, 0>{}); }
        Descriptor.LocationSourceDeclaration = Evidence->Ordinary ? nullptr : &Declaration;
        Export = std::make_unique<abi::RuntimeModuleCExportState>(Descriptor);
    }
    ~Root() { ++Evidence->RootDestroys; }
};
}
extern "C" TYE_ABI_EXPORT void ConfigureLocationSource(LocationSourceEvidence* e) { Evidence = e; }
extern "C" TYE_ABI_EXPORT std::uint32_t RebuildOrdinarySource(){try{if(!OrdinaryMutableSource)return 0;OrdinaryMutableSource->RebuildSource();return 1;}catch(...){return 0;}}
extern "C" TYE_ABI_EXPORT LocationSourceEvidence* DefaultLocationSourceEvidence() { return &DefaultEvidence; }
extern "C" TYE_ABI_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* output, std::uint32_t bytes, TyeAbiModuleError*) {
    if (!TyeValidateModuleBootstrapV1(bootstrap, output, bytes)) return 0;
    try {
        if (Evidence == &DefaultEvidence && std::getenv("TYE_LOCATION_PROJECT_MIXED")) {
            DefaultEvidence.ControlBorrow = 1;
            DefaultEvidence.StaticControl = 1;
            DefaultEvidence.Mixed = 1;
        }
        if (Evidence == &DefaultEvidence && std::getenv("TYE_LOCATION_PROJECT_CROSS_MODULE")) {
            DefaultEvidence.ControlBorrow = 1;
            DefaultEvidence.StaticControl = std::getenv("TYE_LOCATION_PROJECT_CROSS_STATIC") != nullptr;
            DefaultEvidence.CrossModule = 1;
        }
        auto root = std::make_unique<Root>();
        *output = {};
        output->StructSize = sizeof(*output); output->AbiVersion = TYE_MODULE_ROOT_VERSION;
        output->ContractHash = TYE_MODULE_ROOT_HASH; output->BuildId = 1;
        output->Instance = root.get(); output->Destroy = [](void* p) { delete static_cast<Root*>(p); };
        output->Protocols = root->Export->Protocols(); output->ProtocolCount = root->Export->ProtocolCount();
        root.release(); return 1;
    } catch (...) { return 0; }
}

#import <AppKit/AppKit.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <pthread.h>
#include <AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

// Installed-SDK-only prototype. No scheduling or Host authority is imported.
namespace {
using namespace tye;
using Clock = std::chrono::steady_clock;
std::mutex TraceMutex;
std::uint64_t Thread() { std::uint64_t id = 0; pthread_threadid_np(nullptr, &id); return id; }
void Trace(const char* event, std::uint64_t value = 0) noexcept {
    std::lock_guard lock(TraceMutex);
    if (const char* path = std::getenv("TYE_G2_TRACE")) {
        if (auto* file = std::fopen(path, "a")) {
            std::fprintf(file, "%s %llu %d %llu %llu\n", event,
                static_cast<unsigned long long>(Thread()), pthread_main_np(),
                static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::now().time_since_epoch()).count()), static_cast<unsigned long long>(value));
            std::fclose(file);
        }
    }
}
struct Service {
    const std::uint64_t Owner = Thread();
    bool Gui = std::getenv("TYE_G2_GUI") != nullptr;
    NSWindow* Window = nil;
    CFRunLoopTimerRef Timer = nullptr;
    unsigned Ticks = 0;
    Service() {
        if (Gui && !pthread_main_np()) {
            Trace("gui-owner-rejected");
            throw std::runtime_error("g2.gui_requires_process_main_thread");
        }
        Trace("service-created");
        if (Gui) {
            @autoreleasepool {
                [NSApplication sharedApplication];
                [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
                [NSApp finishLaunching];
                Window = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, 240, 100)
                    styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
                if (!Window) throw std::runtime_error("g2.window_unavailable");
                [Window setReleasedWhenClosed:NO];
                [Window setTitle:@"TYE bounded Launcher prototype"];
                [Window orderFront:nil];
                Trace("window-created", [Window windowNumber]);
            }
        }
    }
    ~Service() {
        // Never move teardown to a different worker as an affinity workaround.
        Trace("service-destroy", Thread() == Owner);
        if (Timer) { CFRunLoopTimerInvalidate(Timer); CFRelease(Timer); }
        if (Window) { @autoreleasepool { [Window close]; [Window release]; } Trace("window-destroyed"); }
    }
    void Pump(bool after) {
        if (Thread() != Owner) throw std::runtime_error("g2.service_wrong_thread");
        Trace(after ? "pump-after" : "pump-before", Ticks);
        if (!Gui) return;
        @autoreleasepool {
            if (!Timer) {
                CFRunLoopTimerContext context{0, this, nullptr, nullptr, nullptr};
                Timer = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + .01,
                    .01, 0, 0, [](CFRunLoopTimerRef, void* p) {
                        auto& self = *static_cast<Service*>(p); ++self.Ticks; Trace("timer-fired", self.Ticks);
                    }, &context);
                if (!Timer) throw std::runtime_error("g2.timer_unavailable");
                CFRunLoopAddTimer(CFRunLoopGetCurrent(), Timer, kCFRunLoopDefaultMode);
                [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                    location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:[Window windowNumber]
                    context:nil subtype:73 data1:1 data2:0] atStart:NO];
            }
            for (unsigned i = 0; i < 64; ++i) {
                NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast]
                    inMode:NSDefaultRunLoopMode dequeue:YES];
                if (!event) break;
                if ([event type] == NSEventTypeApplicationDefined && [event subtype] == 73) Trace("application-event");
                [NSApp sendEvent:event];
            }
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, .001, true);
            [NSApp updateWindows];
        }
    }
};
struct PumpCommand {
    Service* State; bool After;
    PumpCommand(Service* state, bool after) : State(state), After(after) {}
    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) noexcept {
        try { State->Pump(After); return CommandResult::Success(); }
        catch (...) { return CommandResult::Failure(Severity::RecoverableError, "g2.pump_failed", "Launcher pump failed"); }
    }
};
struct CpuCommand {
    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) noexcept {
        Trace("cpu-start");
        const auto end = Clock::now() + std::chrono::milliseconds(200);
        std::uint64_t iterations = 0;
        while (Clock::now() < end) ++iterations;
        Trace("cpu-end", iterations);
        return CommandResult::Success();
    }
};
class Launcher final : public ISystemHostProvider {
    Service _service;
    SchedulerSystemHost _host;
    abi::QuiesceTransactionHandle _transaction;
public:
#if defined(TYE_G2_PROCESS_MAIN)
    static constexpr std::uint64_t ExecutionLocationRole = MakeTypeId("tye.location.process_main");
#endif
    explicit Launcher(const abi::ObjectHostContext& context)
        : _host("G2.Launcher", {context.Owner, context.CodeGeneration}) {
        auto update = _host.BeginUpdate();
#if defined(TYE_G2_PROCESS_MAIN)
        // Every command of a named source inherits its location. The World
        // control runs the CPU work separately, outside the AppKit source.
        auto before = update.Bind<PumpCommand>({.Name="G2.PumpBefore"}, &_service, false);
        auto after = update.Bind<PumpCommand>({.Name="G2.PumpAfter"}, &_service, true);
        // The port orders the World producer before the first AppKit pump.
        if (!before || !after || !update.DependsOn(after.Value(), before.Value()) ||
            !update.Export<real::PlatformEventPort>(before.Value()) || !update.Commit())
#else
        auto before = update.Bind<PumpCommand>({.Name="G2.PumpBefore", .Affinity=ExecutionAffinity::SchedulerThread}, &_service, false);
        auto cpu = update.Bind<CpuCommand>({.Name="G2.Cpu", .Affinity=ExecutionAffinity::AnyWorker});
        auto after = update.Bind<PumpCommand>({.Name="G2.PumpAfter", .Affinity=ExecutionAffinity::SchedulerThread}, &_service, true);
        if (!before || !cpu || !after || !update.DependsOn(cpu.Value(), before.Value()) ||
            !update.DependsOn(after.Value(), cpu.Value()) || !update.Export<real::PlatformEventPort>(after.Value()) || !update.Commit())
#endif
            throw std::runtime_error("g2.graph_failed");
        abi::HostPortRegistrationRequest request{.StructSize=sizeof(request), .Scope=abi::ObjectScope::Static,
            .Port=real::PlatformEventPortType, .ProviderObject=real::AppKitLauncherType,
            .ContractVersion=real::PlatformEventContractVersion, .CommandFormatVersion=real::PlatformEventFormatVersion,
            .ContractHash=real::PlatformEventContractHash, .CommandFormatHash=real::PlatformEventFormatHash,
            .ProviderOwner={context.Owner, context.CodeGeneration}};
        abi::HostPortIdentity port{}; abi::ModuleError error{};
        if (!context.Ports.Register(context.Ports.Context, &request, &port, &error)) throw std::runtime_error(error.Code);
    }
    ISystemHost& GetSystemHost() noexcept override { return _host; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& c, abi::ModuleError*) noexcept {
        Trace("quiesce-prepare", Thread() == _service.Owner); _transaction=c.Transaction; return Thread()==_service.Owner;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle t, abi::ModuleError*) noexcept {
        Trace("quiesce-commit", Thread() == _service.Owner); return t==_transaction && Thread()==_service.Owner;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle t, abi::ModuleError*) noexcept {
        Trace("quiesce-abort", Thread() == _service.Owner); return t==_transaction && Thread()==_service.Owner;
    }
};
class Control final : public ISystemHostProvider {
    struct Upload {
        Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
        CommandResult Run(CommandRunContext&) noexcept { return CommandResult::Success(); }
    };
    WorldCommandSystemHost _host;
public:
    explicit Control(const abi::ObjectHostContext& c) : _host("G2.Control", {c.Owner,c.CodeGeneration}) {
        auto update=_host.BeginUpdate();
#if defined(TYE_G2_PROCESS_MAIN)
        auto upload=update.Bind<CpuCommand>({.Name="G2.Cpu", .Affinity=ExecutionAffinity::AnyWorker});
#else
        auto upload=update.Bind<Upload>({.Name="G2.Upload"});
#endif
        if (!upload || !update.Export<real::PlatformEventPort>(upload.Value()) || !update.Commit())
            throw std::runtime_error("g2.upload_failed");
        abi::HostPortConnectionRequest request{.StructSize=sizeof(request), .Port=real::PlatformEventPortType,
            .Scope=abi::ObjectScope::Static, .ContractVersion=real::PlatformEventContractVersion,
            .CommandFormatVersion=real::PlatformEventFormatVersion, .ContractHash=real::PlatformEventContractHash,
            .CommandFormatHash=real::PlatformEventFormatHash, .ConsumerOwner={c.Owner,c.CodeGeneration}};
        abi::HostPortConnectionIdentity connection{}; abi::ModuleError error{};
        if (!c.Ports.Connect(c.Ports.Context,&request,&connection,&error)) throw std::runtime_error(error.Code);
    }
    ISystemHost& GetSystemHost() noexcept override { return _host; }
    std::uint32_t BindControl(const abi::ControlBindContext&, abi::ModuleError*) noexcept { return 1; }
};
constexpr std::array<abi::ModuleDependencyDescriptor,0> Dependencies{};
constexpr std::array<abi::StringView,0> Services{};
constexpr std::array<abi::DataTypeDescriptor,0> Data{};
const std::array Controls{abi::MakeHostInjectedControlDescriptor<Control>(real::AppKitLauncherControlType, {"G2 Control",10}, 0x7350ee9e30e0ccf1ull)};
constexpr std::array Ports{abi::HostPortDescriptor{real::PlatformEventPortType, {"G2 Port",7}, real::AppKitLauncherType,
    abi::ObjectScope::Static, abi::HostPortMultiplicity::Multiple, 0, real::PlatformEventContractVersion,
    real::PlatformEventFormatVersion, real::PlatformEventContractHash, real::PlatformEventFormatHash}};
constexpr std::array Required{abi::HostPortRequirementDescriptor{real::PlatformEventPortType, {"G2 Port",7},
    real::AppKitLauncherControlType, abi::ObjectScope::Static, abi::LauncherBindingPolicy::Required, 0,
    real::PlatformEventContractVersion, real::PlatformEventFormatVersion, real::PlatformEventContractHash,
    real::PlatformEventFormatHash}};
const std::array Launchers{abi::MakeLauncherDescriptor<Launcher>(real::AppKitLauncherType, real::AppKitLauncherControlType,
    real::PlatformEventPortType, {"G2 Launcher",11}, 1, 1, 0xe86157c39d2704bfull, 0x7350ee9e30e0ccf1ull, abi::LauncherActivation::AlwaysActive)};
constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
const auto Descriptor = [] {
    auto result = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Launcher,
    {"tye.prototype.execution_location",32}, {"G2 execution position",21}, {"1.0.0",5},
    Dependencies, Services, Data, Controls, Ports, Required, Launchers, Loaders, Capabilities);
#if defined(TYE_G2_PROCESS_MAIN)
    static constexpr TyeLocationSourceDeclarationV1 location{
        sizeof(TyeLocationSourceDeclarationV1), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
        TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 1024, 8192, 4, 32};
    result.LocationSourceDeclaration = &location;
#endif
    return result;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

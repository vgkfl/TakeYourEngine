#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace tye;
namespace {
void Require(bool value, std::string_view why) { if (!value) throw std::runtime_error(std::string(why)); }
template<class T> void Success(const Result<T>& r, const char* why) {
    Require(bool(r), r ? why : std::string(why)+": "+std::string(r.GetError().Code())+" "+std::string(r.GetError().Message()));
}
struct Row { std::string Event; std::uint64_t Thread=0, Main=0, Time=0, Value=0; };
std::vector<Row> Rows(const std::filesystem::path& trace) {
    std::ifstream in(trace); std::vector<Row> rows; Row r;
    while (in >> r.Event >> r.Thread >> r.Main >> r.Time >> r.Value) rows.push_back(r);
    return rows;
}
void Run(const std::filesystem::path& manifest, const std::filesystem::path& root, bool reject) {
    auto eventOwner=std::make_unique<EventLog>(); auto& events=*eventOwner;
    auto resourceOwner=std::make_unique<ResourceManager>(events,test::ExplicitResourceBudget()); auto& resources=*resourceOwner;
    auto moduleOwner=std::make_unique<ModuleManager>(events,test::ExplicitResourceBudget()); auto& modules=*moduleOwner;
    modules.BindResourceManager(resources);
    auto worldOwner=std::make_unique<WorldManager>(events); auto& worlds=*worldOwner;
    Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capabilities");
    auto executorOwner=std::make_unique<Executor>(AsyncTaskGroupRuntimeConfig{.WorkerConcurrency=2}); auto& executor=*executorOwner;
    auto schedulerOwner=std::make_unique<Scheduler>(executor,events); auto& scheduler=*schedulerOwner;
    auto runtimeOwner=std::make_unique<RuntimeControl>(resources,modules,worlds,scheduler,events); auto& runtime=*runtimeOwner;
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "scopes");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "topology");
    RuntimeAssemblyPlan plan;
    plan.Storage={root/"cache",root/"resources",root/"shadow",root/"state"};
    plan.Modules.push_back({manifest,false});
    plan.Worlds.push_back({"g2","G2",ValidationMode::Safe,{"tye.prototype.execution_location"},{},true});
    auto start=runtime.Start(plan);
    if (reject) {
        Require(!start, "embedded GUI unexpectedly accepted");
        std::cout << "embedded GUI rejection: " << start.GetError().Code() << '\n';
        Success(runtime.Stop(), "failed-start cleanup");
        worlds.UnbindSchedulerTopology(&scheduler); return;
    }
    Success(start,"runtime Start");
    struct Boundary { RuntimeControl* Runtime; bool Allowed=true; } boundary{&runtime};
    Success(scheduler.SetEpochBoundaryHandler({&boundary,
        [](void* p) noexcept { auto& b=*static_cast<Boundary*>(p); b.Allowed=b.Runtime->CommitReadyAtEpochBoundary().Ready; },
        [](void* p) noexcept { static_cast<Boundary*>(p)->Runtime->CompleteAtEpochBoundary(); }, {},
        [](void* p) noexcept { return static_cast<Boundary*>(p)->Allowed; }}),"boundary");
    const auto trace=root/"trace.txt";
    bool requested=false;
    std::jthread stopper([&](std::stop_token stop) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!stop.stop_requested() && std::chrono::steady_clock::now()<deadline) {
            for (const auto& row : Rows(trace)) if (row.Event=="cpu-start") {
                scheduler.RequestStop(); requested=true; return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    auto run=scheduler.Run(4,{&runtime,[](void* p) noexcept {
        return static_cast<RuntimeControl*>(p)->PrepareForEpoch().ErrorCode==0; }});
    stopper.request_stop(); stopper.join();
    Success(run,"scheduler Run");
    Require(requested && run.Value().Epochs==1 && !run.Value().Failed && !run.Value().CoreFatal,
        "cross-thread stop must finish current Epoch only");
    Success(runtime.Stop(),"quiesce and retirement");
    Success(scheduler.ClearEpochBoundaryHandler(&boundary),"clear boundary");
    worlds.UnbindSchedulerTopology(&scheduler);
}
void Verify(const std::filesystem::path& path, bool embedded, bool gui, bool reject) {
    const auto rows=Rows(path);
    if (reject) {
        Require(rows.size()==1 && rows[0].Event=="gui-owner-rejected" && !rows[0].Main,
            "GUI must reject before creating thread-affine objects"); return;
    }
    std::uint64_t owner=0, cpuStart=0, cpuEnd=0, after=0; unsigned create=0,destroy=0,prepare=0,commit=0,events=0,ticks=0,windows=0;
    std::vector<std::uint64_t> timerTimes;
    for (const auto& r:rows) {
        if (r.Event=="service-created") { owner=r.Thread; ++create; Require(r.Main==!embedded,"creation thread"); }
        else if (r.Event=="cpu-start") { cpuStart=r.Time; Require(r.Thread!=owner,"CPU unexpectedly owner thread"); }
        else if (r.Event=="cpu-end") cpuEnd=r.Time;
        else {
            Require(owner && r.Thread==owner && r.Main==!embedded,"thread-affine operation moved threads: "+r.Event);
            if (r.Event=="service-destroy") { ++destroy; Require(r.Value==1,"destroy owner"); }
            if (r.Event=="quiesce-prepare") { ++prepare; Require(r.Value==1,"prepare owner"); }
            if (r.Event=="quiesce-commit") { ++commit; Require(r.Value==1,"commit owner"); }
            if (r.Event=="pump-after") after=r.Time;
            if (r.Event=="application-event") ++events;
            if (r.Event=="timer-fired") { ++ticks; timerTimes.push_back(r.Time); }
            if (r.Event=="window-created" || r.Event=="window-destroyed") ++windows;
        }
    }
    Require(create==1 && destroy==1 && prepare==1 && commit==1 && cpuEnd>=cpuStart+190000 && after>=cpuEnd,"lifecycle or Epoch evidence");
    for (auto time:timerTimes) Require(time<=cpuStart || time>=cpuEnd,"unexpected in-Epoch timer progress");
    if (gui) Require(events && ticks && windows==2,"real AppKit event/window evidence missing");
    std::cout << "owner=" << owner << " embedded=" << embedded << " GUI=" << gui
        << " CPU Epoch us=" << cpuEnd-cpuStart << " timers=" << ticks
        << "; owner pump cannot progress during CPU Epoch; quiesce/destroy same thread\n";
}
}
int main(int argc,char** argv) {
    try {
        Require(argc==4,"manifest, evidence root, mode required");
        const std::string mode=argv[3]; const bool gui=mode=="gui" || mode=="embedded-gui";
        const bool embedded=mode=="embedded" || mode=="embedded-gui", reject=mode=="embedded-gui";
        auto root=std::filesystem::absolute(argv[2])/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        std::filesystem::create_directories(root);
        Require(setenv("TYE_G2_TRACE",(root/"trace.txt").c_str(),1)==0,"trace environment");
        if(gui) Require(setenv("TYE_G2_GUI","1",1)==0,"GUI environment"); else unsetenv("TYE_G2_GUI");
        std::exception_ptr failure;
        if(embedded) { std::thread worker([&] { try { Run(std::filesystem::absolute(argv[1]),root,reject); } catch(...) { failure=std::current_exception(); } }); worker.join(); if(failure) std::rethrow_exception(failure); }
        else Run(std::filesystem::absolute(argv[1]),root,reject);
        Verify(root/"trace.txt",embedded,gui,reject); return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}

#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "Bootstrapper/default/service/ProjectWorkspacePanelBridge.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace tye::service {
struct ProjectWorkspacePanelBridgeTestAccess {
    static void Apply(ProjectWorkspacePanelBridge& bridge, const project::abi::WorkspaceAction& action, ProjectSession& session) {
        bridge.HandleAction(action, session, nullptr);
    }
    static const ProjectProfileEditCandidate* Draft(const ProjectWorkspacePanelBridge& bridge) {
        return bridge._draft ? &*bridge._draft : nullptr;
    }
};
}

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> void Require(const tye::Result<T>& value) {
    if (!value) throw std::runtime_error(std::string(value.GetError().Code())+": "+std::string(value.GetError().Message()));
}
}
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        using namespace tye;
        const auto root = std::filesystem::temp_directory_path() /
            ("tye-workspace-draft-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root / ".tye");
        struct Cleanup { std::filesystem::path Root; ~Cleanup() { std::error_code e; std::filesystem::remove_all(Root,e); } } cleanup{root};
        std::filesystem::create_directories(root / "Modules");
        std::filesystem::create_directories(root / "Assets");
        const auto window = std::filesystem::absolute(argv[2]);
        const auto manifestName = window.filename().string()+".manifest.json";
        std::filesystem::copy_file(window, root/"Modules"/window.filename());
        std::filesystem::copy_file(window.string()+".manifest.json", root/"Modules"/manifestName);
        std::ofstream(root/".tye/project.json") << R"({"schemaVersion":1,"id":"test.draft","name":"Draft","defaultLaunchProfile":"profile.json"})";
        std::ofstream(root/"profile.json") << R"({"schemaVersion":3,"id":"default","resources":{"assetRoot":"Assets","updates":{"watch":false,"pollMilliseconds":250,"maxPendingMiB":8,"maxPendingMiBPerSource":4,"maxConcurrentPrepares":1,"dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},"modules":[{"manifest":"Modules/)" << manifestName << R"(","watch":false}],"staticInstall":[],"worlds":[]})";
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(made);
        std::shared_ptr<BudgetLedger> budget(std::move(made).Value());
        EventLog events; ResourceManager resources(events,budget.get());
        ModuleManager modules(events,budget.get(),TestHostInterfaceSupport());
        modules.BindResourceManager(resources); Require(modules.BindSourceBudgetOwner(budget));
        service::ProjectSession session;
        Require(session.Open({std::filesystem::absolute(argv[1]),std::filesystem::absolute(root),"profile.json",{},std::chrono::milliseconds(250)},modules));
        service::ProjectWorkspacePanelBridge bridge;
        using Access = service::ProjectWorkspacePanelBridgeTestAccess;
        project::abi::WorkspaceAction action{};
        action.Kind=project::abi::WorkspaceActionKind::SetModuleWatch;action.Enabled=1;
        std::snprintf(action.Value,sizeof(action.Value),"missing.module");
        Access::Apply(bridge,action,session);
        Check(!Access::Draft(bridge),"first invalid edit left an empty pending draft");
        std::snprintf(action.Value,sizeof(action.Value),"tye.window.sdl3");
        Access::Apply(bridge,action,session);
        Check(Access::Draft(bridge),"valid edit did not create a draft");
        const auto accepted=*Access::Draft(bridge);
        std::snprintf(action.Value,sizeof(action.Value),"missing.module");
        Access::Apply(bridge,action,session);
        const auto* retained=Access::Draft(bridge);
        Check(retained && retained->Handle.Value==accepted.Handle.Value && retained->Plan.Assembly==accepted.Plan.Assembly &&
            session.HasPendingProfileEdit(accepted.Handle),"invalid edit discarded the accepted draft");
        action={};action.Kind=project::abi::WorkspaceActionKind::CommitCandidate;
        Access::Apply(bridge,action,session);
        Check(!Access::Draft(bridge),"successful commit retained its consumed draft");
        auto saved=session.BeginProfileEdit();Require(saved);
        Check(saved.Value().Plan.Assembly==accepted.Plan.Assembly,"draft was not saved after rejected operation");
        session.CancelProfileEdit(saved.Value().Handle);
        action={};action.Kind=project::abi::WorkspaceActionKind::SetModuleWatch;action.Enabled=0;
        std::snprintf(action.Value,sizeof(action.Value),"tye.window.sdl3");Access::Apply(bridge,action,session);
        Check(Access::Draft(bridge),"create cancellation fixture");
        const auto cancelled=Access::Draft(bridge)->Handle;session.CancelProfileEdit(cancelled);
        action.Kind=project::abi::WorkspaceActionKind::CommitCandidate;Access::Apply(bridge,action,session);
        Check(!Access::Draft(bridge),"bridge retained a draft already cancelled by its Session owner");
        std::mutex mutex;bridge.Close(session,mutex);Require(session.Close());
        std::cout<<"workspace draft: rejection preserves accepted plan, retry/commit/invalidated owner=ok\n";
        return 0;
    } catch (const std::exception& error) { std::cerr<<error.what()<<'\n';return 1; }
}

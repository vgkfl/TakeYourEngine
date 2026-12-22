#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <iostream>
#include <stdexcept>

namespace {
struct LegacyWorkspacePanelV5 {
    std::uint32_t StructSize, Reserved;
    void* Context;
    tye::project::abi::WorkspaceText ProjectId;
    std::uint32_t (*Take)(void*,tye::project::abi::WorkspaceAction*) noexcept;
    std::uint32_t (*Publish)(void*,const tye::project::abi::WorkspaceSnapshot*) noexcept;
};
template<class T> void Require(const tye::Result<T>& result) {
    if (!result) throw std::runtime_error(std::string(result.GetError().Code())+": "+
                                         std::string(result.GetError().Message()));
}
}

// Run against a fixture created by CheckClonedWorkspace, using real definitions
// without constructing any World/SDL objects or writing the project profile.
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    try {
        using namespace tye;
        auto config=service::LoadRuntimeConfiguration(argv[1]);Require(config);
        auto created=BudgetLedger::Create(config.Value().Budget);Require(created);
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events,budget.get());
        WorldManager worlds(events);
        ModuleManager modules(events,budget.get(),TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Require(modules.BindSourceBudgetOwner(budget));
        service::ProjectSession project;
        Require(project.Open({config.Value().ProjectManager.Manifest,
            config.Value().ProjectManager.ProjectRoot,config.Value().ProjectManager.LaunchProfile,
            config.Value().Source,std::chrono::milliseconds(250)},modules));
        RuntimeStartupComposer composer(modules,worlds,events,budget.get());
        auto prepared=composer.Prepare(project.Current().Assembly);Require(prepared);
        RuntimeStartupState state;
        Require(composer.LoadDefinitions(prepared.Value(),state));
        {
            auto current=modules.AcquireCapability<project::abi::ProjectWorkspacePanelApi>();Require(current);
            const CapabilityRequirement legacy{
                project::abi::ProjectWorkspacePanelApi::TyeCapabilityId,5,sizeof(LegacyWorkspacePanelV5),
                MakeTypeId("tye.project.workspace_panel.v5;static-project;copied-world-execution;validated-order-intent;copied-control-instances")};
            auto old=modules.Capabilities().AcquireData(legacy);
            if(old || old.GetError().Code()!="module.capability_contract_mismatch")
                throw std::runtime_error("Legacy workspace v5 was not rejected");
        }
        Require(composer.Shutdown(state));
        Require(project.Close());
        std::cout<<"workspace_capability: v6_admitted v5_rejected definitions_retired=ok\n";
        return 0;
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
}

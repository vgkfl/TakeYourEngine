#pragma once

#include "ProjectSession.hpp"
#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <algorithm>
#include <deque>
#include <map>
#include <stdexcept>
#include <unordered_map>

namespace tye::service {

// A short-lived copied view of the existing diagnostic owner. No graph publication here.
struct ProjectExecutionSnapshot final {
    using Command = project::abi::WorkspaceExecutionCommand;
    using Edge = project::abi::WorkspaceExecutionEdge;
    using Port = project::abi::WorkspaceExecutionPort;
    using Control = project::abi::WorkspaceExecutionControl;
    std::deque<std::string> Strings;
    std::vector<Command> Commands;
    std::vector<Edge> Edges;
    std::vector<Port> Ports;
    std::vector<Control> Controls;
    std::uint64_t Revision = 0;
    bool Complete = false;

    project::abi::WorkspaceText Text(std::string_view value) {
        Strings.emplace_back(value);return {Strings.back().data(),Strings.back().size()};
    }
    static std::uint64_t Identity(WorldHandle world) {
        return world.IsValid() ? (std::uint64_t(world.Index)<<32)|world.Generation : 0;
    }
    static const SchedulerPlanUnitDiagnostic* Unit(const HostDiagnosticSnapshot& snapshot,
            WorldHandle world) {
        const auto found=std::find_if(snapshot.Worlds.Worlds.begin(),snapshot.Worlds.Worlds.end(),
            [&](const auto& item){return item.Handle==world;});
        if(found==snapshot.Worlds.Worlds.end())return nullptr;
        for(const auto& plan:snapshot.Scheduler.Plans)if(plan.State==DiagnosticGraphState::Active)
            for(const auto& unit:plan.Units)if(unit.SourceHost==found->RootSystemHost)return &unit;
        return nullptr;
    }
    static std::string Module(const HostDiagnosticSnapshot& snapshot,ModuleHandle handle) {
        for(const auto& item:snapshot.Modules.Modules)if(item.Handle==handle)return item.DescriptorId;
        return {};
    }
    static std::string PortModule(const HostDiagnosticSnapshot& snapshot,
            const SchedulerPlanUnitDiagnostic& unit,const CommandExport& port) {
        std::string id;
        for(const auto& node:port.Boundary.Entries) {
            const auto command=std::find_if(unit.Commands.begin(),unit.Commands.end(),[&](const auto& c){return c.Node==node;});
            if(command==unit.Commands.end())return {};
            const auto owner=Module(snapshot,command->Owner.Module);
            if(owner.empty() || (!id.empty() && id!=owner))return {};
            id=owner;
        }
        for(const auto& node:port.Boundary.Exits) {
            const auto command=std::find_if(unit.Commands.begin(),unit.Commands.end(),[&](const auto& c){return c.Node==node;});
            if(command==unit.Commands.end() || Module(snapshot,command->Owner.Module)!=id)return {};
        }
        return id;
    }
    static std::string StablePortName(const RuntimeWorldPlan& world,std::string_view module,
            const CommandExport& port) {
        if(!port.Name.empty() && MakeTypeId(port.Name)==port.Port)return port.Name;
        for(const auto& edge:world.CommandPortDependencies) {
            if(edge.FirstModule==module && MakeTypeId(edge.FirstPort)==port.Port)return edge.FirstPort;
            if(edge.SecondModule==module && MakeTypeId(edge.SecondPort)==port.Port)return edge.SecondPort;
        }
        return {}; // An opaque port stays visible but cannot be persisted by inventing a name.
    }
    void Capture(const HostDiagnosticSnapshot& snapshot,const ProjectOpenResult& project,
            RuntimeControl& runtime) {
        Commands.clear();Edges.clear();Ports.clear();Controls.clear();Strings.clear();
        Revision=snapshot.Scheduler.PublicationRevision;
        Complete=snapshot.Complete && snapshot.Scheduler.Complete && snapshot.Scheduler.Detailed;
        for(const auto& world:project.Assembly.Worlds) {
            const auto handle=runtime.FindWorldByKey(world.Key);
            if(!CaptureWorld(snapshot,world,handle))return;
        }
    }
    // Copies the actual World-local records, including Controls with no Host.
    // No manifest-derived instances and no Static records enter this projection.
    bool CaptureWorld(const HostDiagnosticSnapshot& snapshot,const RuntimeWorldPlan& world,WorldHandle handle) {
            if(!handle.IsValid())return true; // An inactive World has no instances.
            const auto record=std::find_if(snapshot.Worlds.Worlds.begin(),snapshot.Worlds.Worlds.end(),
                [&](const auto& item){return item.Handle==handle;});
            if(record==snapshot.Worlds.Worlds.end()){Complete=false;return true;}
            std::unordered_map<SystemHostId,TypeId> controlHosts;
            for(const auto& control:record->ControlInstances) {
                if(Controls.size()>=4096){Complete=false;return false;}
                Controls.push_back({Identity(handle),control.Type,Text(control.Name),
                    Text(Module(snapshot,control.Owner.Module)),control.Owner.CodeGeneration,control.Host});
                if(control.Host) {
                    const auto [it,inserted]=controlHosts.emplace(control.Host,control.Type);
                    if(!inserted){it->second=0;Complete=false;}
                }
            }
            const auto* unit=Unit(snapshot,handle);if(!unit)return true;
            std::unordered_map<SystemHostId,SystemHostId> parents;
            for(const auto& host:unit->SourceHosts)parents.emplace(host.Host,host.Parent);
            const auto containingControl=[&](SystemHostId host) {
                for(std::size_t depth=0;host && depth<=parents.size();++depth) {
                    if(const auto it=controlHosts.find(host);it!=controlHosts.end())return it->second;
                    const auto parent=parents.find(host);if(parent==parents.end())break;
                    host=parent->second;
                }
                return TypeId{0}; // Missing/cyclic source metadata is never guessed.
            };
            std::unordered_map<ExecutionNodeId,std::uint32_t,ExecutionNodeIdHash> rows;
            for(const auto& command:unit->Commands) {
                if(Commands.size()>=4096){Complete=false;return false;}
                std::string host;
                for(const auto& item:unit->SourceHosts)if(item.Host==command.Node.Origin.Host){host=item.Name;break;}
                rows.emplace(command.Node,static_cast<std::uint32_t>(Commands.size()));
                Commands.push_back({Identity(handle),Text(command.Name),Text(Module(snapshot,command.Owner.Module)),Text(host),
                    command.Node.Origin.Host,command.Node.Origin.Slot,command.Node.Origin.Generation,
                    command.Node.ExpansionIndex,static_cast<std::uint32_t>(command.Affinity),
                    containingControl(command.Node.Origin.Host),command.Owner.CodeGeneration});
            }
            for(const auto& edge:unit->Edges) {
                const auto a=rows.find(edge.Dependency),b=rows.find(edge.Command);
                if(a==rows.end() || b==rows.end()){Complete=false;continue;}
                if(Edges.size()>=16384){Complete=false;return false;}
                Edges.push_back({a->second,b->second,static_cast<std::uint32_t>(edge.Kind)});
            }
            for(const auto& port:unit->Exports) {
                const auto owner=PortModule(snapshot,*unit,port);if(owner.empty())continue;
                if(std::any_of(Ports.begin(),Ports.end(),[&](const auto& p){return p.WorldIdentity==Identity(handle) &&
                    p.Port==port.Port && std::string_view(p.ModuleId.Data,p.ModuleId.Size)==owner;}))continue;
                if(Ports.size()>=1024){Complete=false;return false;}
                Ports.push_back({Identity(handle),Text(owner),Text(StablePortName(world,owner,port)),Text(port.Name),port.Port});
            }
        return true;
    }

    // Validate candidate additions against current commands AND checkpoint placements.
    static Result<void> Validate(const HostDiagnosticSnapshot& snapshot,WorldHandle world,
            const RuntimeWorldPlan& candidate) {
        try {
        const auto* unit=Unit(snapshot,world);
        if(!unit || !snapshot.Complete || !snapshot.Scheduler.Complete || !snapshot.Scheduler.Detailed)
            return Result<void>::Failure("project.execution_unavailable","The current World graph is unavailable.");
        if(unit->Commands.size()>4096 || unit->Edges.size()>16384 || unit->CheckPoints.size()>4096 ||
           unit->Exports.size()>1024 || unit->Placements.size()>4096 || candidate.CommandPortDependencies.size()>1024)
            return Result<void>::Failure("project.execution_budget","World graph exceeds the editor validation budget.");
        std::unordered_map<ExecutionNodeId,std::size_t,ExecutionNodeIdHash> nodes;
        std::map<std::pair<SystemHostId,TypeId>,std::size_t> points;
        for(const auto& c:unit->Commands)nodes.emplace(c.Node,nodes.size());
        for(const auto& p:unit->CheckPoints)points.emplace(std::pair{p.Point.Host,p.Point.Point},nodes.size()+points.size());
        std::vector<std::vector<std::size_t>> edges(nodes.size()+points.size());
        const auto node=[&](ExecutionNodeId n){const auto it=nodes.find(n);if(it==nodes.end())throw std::invalid_argument("Missing command");return it->second;};
        const auto point=[&](ScopedCheckPoint p){const auto it=points.find({p.Host,p.Point});if(it==points.end())throw std::invalid_argument("Missing checkpoint");return it->second;};
        std::size_t edgeCount=0;
        const auto add=[&](std::size_t a,std::size_t b){
            if(++edgeCount>32768)throw std::length_error("World validation edge budget exceeded");
            edges.at(a).push_back(b);
        };
        for(const auto& e:unit->Edges)add(node(e.Dependency),node(e.Command));
        for(const auto& p:unit->CheckPoints){for(auto after:p.After)add(point(after),point(p.Point));for(auto before:p.Before)add(point(p.Point),point(before));}
        for(const auto& p:unit->Placements){for(auto after:p.After)for(auto entry:p.Boundary.Entries)add(point(after),node(entry));
            for(auto before:p.Before)for(auto exit:p.Boundary.Exits)add(node(exit),point(before));}
        const auto resolve=[&](std::string_view module,std::string_view name)->const CommandExport* {
            const CommandExport* result=nullptr;
            for(const auto& port:unit->Exports)if(port.Port==MakeTypeId(name) && PortModule(snapshot,*unit,port)==module) {
                if(result)return nullptr;result=&port;
            }
            return result;
        };
        for(const auto& relation:candidate.CommandPortDependencies) {
            // Optional module relations are inactive when their activation owner is absent.
            if(std::find(candidate.Install.begin(),candidate.Install.end(),relation.ActivationModule)==candidate.Install.end())continue;
            const auto* a=resolve(relation.FirstModule,relation.FirstPort);
            const auto* b=resolve(relation.SecondModule,relation.SecondPort);
            if(!a || !b)return Result<void>::Failure("project.execution_port_missing","A selected World command port is missing or ambiguous.");
            for(auto exit:a->Boundary.Exits)for(auto entry:b->Boundary.Entries)add(node(exit),node(entry));
        }
        std::vector<std::size_t> degree(edges.size());for(const auto& row:edges)for(auto b:row)++degree[b];
        std::deque<std::size_t> ready;for(std::size_t i=0;i<degree.size();++i)if(!degree[i])ready.push_back(i);
        std::size_t visited=0;while(!ready.empty()){auto a=ready.front();ready.pop_front();++visited;for(auto b:edges[a])if(!--degree[b])ready.push_back(b);}
        return visited==edges.size()?Result<void>::Success():Result<void>::Failure(
            "project.execution_cycle","The order conflicts with current dependencies or checkpoints; previous plan retained.");
        } catch(const std::length_error& error) {
            return Result<void>::Failure("project.execution_budget",error.what());
        } catch(const std::exception& error) {
            return Result<void>::Failure("project.execution_invalid",error.what());
        }
    }
};
} // namespace tye::service

#pragma once

#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <array>
#include <stdexcept>
#include <vector>

namespace script_lifecycle_test {
inline std::vector<unsigned> Events;
inline bool FailStart = false, FailUpdate = false;
struct Probe {
    struct Fields { std::uint64_t Count = 0; } Data;
    void Start(tye::ecs_script::ScriptContext&) {
        Events.push_back(1);
        if (FailStart) throw std::runtime_error("fixture Start failure");
    }
    void Update(tye::ecs_script::ScriptContext&) {
        Events.push_back(2);
        if (FailUpdate) throw std::runtime_error("fixture Update failure");
        ++Data.Count;
    }
    void Destroy() { Events.push_back(3); }
};
}

namespace tye::ecs_script {
template<> struct ScriptDefinition<script_lifecycle_test::Probe> {
    static constexpr auto Type = MakeTypeId("test.script.lifecycle");
    static constexpr std::uint64_t Hash = 0x1a3e51fe6b3378daull;
    static constexpr std::uint32_t Version = 1;
    static constexpr const char* Name = "Probe";
    static constexpr const char* Source = "Source/Probe.hpp";
    static constexpr std::array<TyeScriptFieldV1, 1> Fields{{{1, TYE_SCRIPT_UINT64, 1, "Count", 0}}};
    static bool Read(const script_lifecycle_test::Probe::Fields& data, std::uint64_t id,
                     TyeScriptValueV1& out) { return id == 1 && ReadScriptValue(data.Count, out); }
    static bool Write(script_lifecycle_test::Probe::Fields& data, std::uint64_t id,
                      const TyeScriptValueV1& value) { return id == 1 && WriteScriptValue(data.Count, value); }
};
}

namespace script_lifecycle_test {
inline void Test() {
    using namespace tye;
    const auto check=[](bool value,const char* message){if(!value)throw std::runtime_error(std::string(message));};
    unsigned pins=0;
    auto type=ecs_script::ScriptType<Probe>();
    type.OwnerModuleIndex=101;type.OwnerModuleGeneration=1;type.OwnerCodeGeneration=1;
    type.CodeContext=&pins;
    type.RetainCode=[](void* p)->std::uint32_t{++*static_cast<unsigned*>(p);return 1;};
    type.ReleaseCode=[](void* p){--*static_cast<unsigned*>(p);};
    ecs::World entities(12,2,{});
    TyeEcsEntityV1 entity{};
    check(entities.QueueCreate({},&entity)==0 && entities.Commit()==0,"Lifecycle entity creation");
    Events.clear();
    {
        ecs_script::World scripts(12,2);
        check(scripts.RegisterType(&type)==0,"Lifecycle type registration");
        TyeEcsScriptInstanceV1 instance{};
        const auto attach=[&]{return scripts.AttachReferenced(&ecs::ReadApi(),&ecs::EntityRefApi(),&entities,type.TypeId,entity,&instance);};
        const auto tick=[&]{return scripts.Tick(ecs::ReadApi(),ecs::WriteApi(),&entities,&ecs::EntityRefApi());};
        check(attach()==0 && scripts.SetEnabled(instance,0)==0 && tick()==0 && Events.empty(),
            "Disabled new scripts must not start");
        check(scripts.SetEnabled(instance,1)==0 && tick()==0 && tick()==0 && Events==std::vector<unsigned>{1,2,2},
            "Start once before the first Update");
        check(scripts.SetEnabled(instance,0)==0 && tick()==0 && scripts.SetEnabled(instance,1)==0 && tick()==0 &&
            Events==std::vector<unsigned>{1,2,2,2},"Enable cannot repeat Start");
        auto document=scripts.ExportDocument(),corrupt=document;corrupt.push_back(0);
        check(scripts.ImportDocument(&ecs::ReadApi(),&ecs::EntityRefApi(),&entities,corrupt.data(),corrupt.size())!=0 &&
            scripts.Alive(instance) && Events.size()==4 && scripts.ExportDocument()==document,
            "Failed candidate must not run lifecycle or retire old state");
        check(scripts.ImportDocument(&ecs::ReadApi(),&ecs::EntityRefApi(),&entities,document.data(),document.size())==0 &&
            Events==std::vector<unsigned>{1,2,2,2,3},"Successful restore destroys old started instance once");
        check(tick()==0 && Events==std::vector<unsigned>{1,2,2,2,3,1,2},"Restored runtime starts again");
        auto replacement=type;replacement.OwnerCodeGeneration=2;
        check(scripts.SynchronizeTypes(std::span(&replacement,1),&ecs::ReadApi(),&ecs::EntityRefApi(),&entities)==0 &&
            Events.back()==3 && pins==1,"Code migration cleans old lifecycle before releasing code");
        check(tick()==0 && Events.back()==2,"New code instance starts and updates");
        check(entities.QueueDestroy(entity)==0 && entities.Commit()==0 && tick()==0 && Events.back()==3 && scripts.Count()==0,
            "Entity deletion invokes Destroy once without a stale World borrow");
        check(entities.QueueCreate({},&entity)==0 && entities.Commit()==0,"Create replacement entity");
        Events.clear();FailStart=true;
        check(attach()==0 && tick()==TYE_ECS_SCRIPT_CALLBACK_V1 && tick()==TYE_ECS_SCRIPT_CALLBACK_V1 &&
            Events==std::vector<unsigned>{1},"Failed Start must not repeat or enter Update");
        check(scripts.Detach(instance)==0 && Events==std::vector<unsigned>{1,3},"Partial Start receives cleanup once");
        FailStart=false;FailUpdate=true;Events.clear();
        check(attach()==0 && tick()==TYE_ECS_SCRIPT_CALLBACK_V1 && tick()==TYE_ECS_SCRIPT_CALLBACK_V1 &&
            Events==std::vector<unsigned>{1,2},"Failed Update must not repeat side effects");
        check(scripts.Detach(instance)==0 && Events==std::vector<unsigned>{1,2,3},"Faulted instance receives cleanup");
        FailUpdate=false;Events.clear();
        check(attach()==0 && scripts.Detach(instance)==0 && Events.empty(),"Unstarted script removal has no business cleanup");
        check(attach()==0 && tick()==0,"Start script before World closure");
    }
    check(Events==std::vector<unsigned>{1,2,3} && pins==0,"World closure destroys before releasing code");
    std::puts("ecs_script_lifecycle: start_once enable restore candidate_rollback code_change entity_delete faults teardown=ok");
}
}

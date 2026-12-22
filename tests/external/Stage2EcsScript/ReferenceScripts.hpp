#pragma once
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <array>

namespace script_reference_test {
inline bool FailUpdate = false;
class HealthScript final {
public:
    struct Settings {
        int Mode = -2;
        bool Enabled = true;
        float Weights[2]{1,2};
        float Position[3]{};
        std::array<tye::ecs_script::EntityRef,2> Links{};
    };
    struct Sample {
        bool Valid = false;
        std::uint64_t Tick = 0;
        float PeerHealth = 0;
        struct Rotation {float X=0,Y=0,Z=0,W=1;} Orientation;
    };
    struct Fields {
        float Health = 100.0f;
        Settings Config;
        Sample Output;
        tye::ecs_script::ReadOnlyComponentHandle<HealthScript> Peer;
    };
    Fields Data{};
    void Start(tye::ecs_script::ScriptContext&) {}
    void Update(tye::ecs_script::ScriptContext&) {
        Data.Output.Valid=true;++Data.Output.Tick;Data.Config.Mode=42;
        if(const auto* peer=Data.Peer.TryGet())Data.Output.PeerHealth=peer->Health;
    }
    void Destroy() {}
};

class DamageScript final {
public:
    struct Fields {
        tye::ecs_script::ComponentHandle<HealthScript> Target;
        float Damage = 1.0f;
        std::uint64_t Hits = 0;
        bool TargetAlive = false;
    };
    Fields Data{};
    void Start(tye::ecs_script::ScriptContext& context) {
        TyeEcsEntityV1 entity{};
        if (context.Resolve(Data.Target.Reference(), entity))
            Data.Target = context.Entities().GetComponent<HealthScript>(entity);
    }
    void Update(tye::ecs_script::ScriptContext&) {
        Data.TargetAlive = bool(Data.Target);
        if (FailUpdate) throw std::runtime_error("Reference fixture Update failure");
        if (Data.TargetAlive) {
            // bool, ->, *, TryGet share one validation within this callback.
            Data.Target->Health -= Data.Damage;
            if (&*Data.Target != Data.Target.TryGet())
                throw std::runtime_error("Component handle cache mismatch");
            ++Data.Hits;
        }
    }
    void Destroy() {}
};
} // namespace script_reference_test

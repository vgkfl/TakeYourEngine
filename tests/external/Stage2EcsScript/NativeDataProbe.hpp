#pragma once
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <array>

namespace native_data_test {
class DataProbe final {
public:
    struct Configuration {
        float Gain=1;
        std::array<float,2> Weights{1,2};
        tye::ecs_script::EntityRef Target{};
    };
    struct Sample {
        bool Valid=false;
        std::uint64_t Tick=0;
        struct Rotation {float X=0,Y=0,Z=0,W=1;} Orientation;
    };
    struct Fields {Configuration Config;Sample Output;};
    Fields Data;
    void Start(tye::ecs_script::ScriptContext&) {}
    void Update(tye::ecs_script::ScriptContext&) {Data.Output.Valid=true;++Data.Output.Tick;}
    void Destroy() {}
};
}
TYE_ECS_SCRIPT(native_data_test::DataProbe,"test.native.recursive",1,"Data Probe")
TYE_ECS_SCRIPT_READONLY(native_data_test::DataProbe,"Output")
TYE_ECS_SCRIPT_TRANSIENT(native_data_test::DataProbe,"Output")

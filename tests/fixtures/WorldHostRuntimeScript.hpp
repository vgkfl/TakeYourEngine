#pragma once

#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace workspace {

struct RuntimeHostProbe final {
    struct Fields {
        tye::ecs_script::EntityRef Target{};
        std::uint32_t Count = 0;
    } Data;

    void Start(tye::ecs_script::ScriptContext&) {}
    void Update(tye::ecs_script::ScriptContext& context) {
        const auto source = context.Entity();
        TyeEcsEntityV1 target{};
        if (!context.Resolve(Data.Target, target) || target.WorldIndex != source.WorldIndex ||
            target.WorldGeneration != source.WorldGeneration || target.Slot == source.Slot)
            throw std::runtime_error("Prefab script target lost its instance-local identity.");
        if (Data.Count++ != 0) return;
        if (const auto* path = std::getenv("TYE_TEST_WORLD_HOST_TRACE")) {
            if (auto* file = std::fopen(path, "a")) {
                std::fprintf(file, "runtime world=%u:%u member=%u target=%u\n",
                    source.WorldIndex, source.WorldGeneration, source.Slot, target.Slot);
                std::fclose(file);
            }
        }
    }
    void Destroy() {}
};

} // namespace workspace

TYE_ECS_SCRIPT(workspace::RuntimeHostProbe, "tye.test.world_host.runtime", 1)

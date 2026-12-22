#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>

#include "../../../modules/core/Ecs/control/EcsWorld.hpp"
#include "../../../packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.hpp"

#include <cstring>
#include <new>

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

namespace {
struct Domain {
    tye::ecs::World Ecs;
    tye::ecs_script::World Scripts;
    Domain(uint32_t index, uint32_t generation)
        : Ecs(index, generation), Scripts(index, generation) {}
};
}

extern "C" TEST_EXPORT void* Stage2ScriptCreateWorld(uint32_t index,
                                                       uint32_t generation) {
    try { return new Domain(index, generation); }
    catch (...) { return nullptr; }
}

extern "C" TEST_EXPORT void Stage2ScriptDestroyWorld(void* world) {
    delete static_cast<Domain*>(world);
}

extern "C" TEST_EXPORT const TyeEcsReadApiV1* Stage2ScriptEcsReadApi() {
    return &tye::ecs::ReadApi();
}

extern "C" TEST_EXPORT const TyeEcsWriteApiV1* Stage2ScriptEcsWriteApi() {
    return &tye::ecs::WriteApi();
}

extern "C" TEST_EXPORT const TyeEcsEntityRefApiV1* Stage2ScriptEntityRefApi() {
    return &tye::ecs::EntityRefApi();
}

extern "C" TEST_EXPORT const TyeEcsScriptWorldApiV1* Stage2ScriptApi() {
    return &tye::ecs_script::Api();
}

extern "C" TEST_EXPORT void* Stage2ScriptEcsWorld(void* world) {
    return &static_cast<Domain*>(world)->Ecs;
}

extern "C" TEST_EXPORT void* Stage2ScriptScriptWorld(void* world) {
    return &static_cast<Domain*>(world)->Scripts;
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptCommit(void* world) {
    return static_cast<Domain*>(world)->Ecs.Commit();
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptTick(void* world) {
    auto* domain = static_cast<Domain*>(world);
    return domain->Scripts.Tick(tye::ecs::ReadApi(),
                                tye::ecs::WriteApi(), &domain->Ecs,
                                &tye::ecs::EntityRefApi());
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptCapture(void* world,
                                                       void* output,
                                                       uint32_t capacity) {
    auto bytes = static_cast<Domain*>(world)->Scripts.Capture();
    if (bytes.empty() || bytes.size() > capacity || !output) return 0;
    std::memcpy(output, bytes.data(), bytes.size());
    return static_cast<uint32_t>(bytes.size());
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptRestore(void* world,
                                                       const void* data,
                                                       uint32_t bytes) {
    return static_cast<Domain*>(world)->Scripts.Restore(data, bytes);
}

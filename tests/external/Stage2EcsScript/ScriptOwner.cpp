#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>

#include <atomic>
#include <new>

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

namespace {
struct ScriptState { TyeEcsEntityV1 Entity; };
std::atomic<uint32_t> Creates{0};
std::atomic<uint32_t> Destroys{0};
std::atomic<uint32_t> Ticks{0};
std::atomic<uint64_t> LastTick{0};

void* Create(TyeEcsEntityV1 entity) {
    auto* state = new (std::nothrow) ScriptState{entity};
    if (state) Creates.fetch_add(1, std::memory_order_relaxed);
    return state;
}
void Destroy(void* instance) {
    delete static_cast<ScriptState*>(instance);
    Destroys.fetch_add(1, std::memory_order_relaxed);
}
uint32_t Tick(void* instance, const TyeEcsScriptFrameV1* frame) {
    const auto* state = static_cast<ScriptState*>(instance);
    if (!state || !frame || frame->StructSize != sizeof(*frame) ||
        frame->Reserved || !frame->EcsRead || !frame->EcsWrite ||
        !frame->EcsWorld ||
        state->Entity.Slot != frame->Entity.Slot ||
        !frame->EcsRead->Alive(frame->EcsWorld, frame->Entity))
        return 0;
    LastTick.store(frame->TickIndex, std::memory_order_release);
    Ticks.fetch_add(1, std::memory_order_relaxed);
    return 1;
}
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptOwnerType(TyeEcsScriptTypeV1* output,
                                                        uint32_t bytes) {
    if (!output || bytes < sizeof(*output)) return 0;
    *output = TyeEcsScriptTypeV1{
        sizeof(TyeEcsScriptTypeV1), 0,
        0x7363726970743031ull, 0x83f794a2d04c1991ull,
        1, 17, 1, 0, 1, nullptr, nullptr, nullptr,
        &Create, &Destroy, &Tick, nullptr, nullptr, nullptr, 0};
    return 1;
}

extern "C" TEST_EXPORT uint32_t Stage2ScriptOwnerCreates() {
    return Creates.load(std::memory_order_acquire);
}
extern "C" TEST_EXPORT uint32_t Stage2ScriptOwnerDestroys() {
    return Destroys.load(std::memory_order_acquire);
}
extern "C" TEST_EXPORT uint32_t Stage2ScriptOwnerTicks() {
    return Ticks.load(std::memory_order_acquire);
}
extern "C" TEST_EXPORT uint64_t Stage2ScriptOwnerLastTick() {
    return LastTick.load(std::memory_order_acquire);
}

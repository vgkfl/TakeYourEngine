#include "../../../modules/core/Ecs/control/EcsWorld.hpp"

#if defined(_WIN32)
#define PROJECT_EXPORT __declspec(dllexport)
#else
#define PROJECT_EXPORT __attribute__((visibility("default")))
#endif

extern "C" PROJECT_EXPORT void* Stage2ProjectCreateWorld(
    std::uint32_t index, std::uint32_t generation) {
    try {
        return new tye::ecs::World(index, generation,
                                   tye::ecs::ProjectCatalog());
    } catch (...) {
        return nullptr;
    }
}

extern "C" PROJECT_EXPORT void Stage2ProjectDestroyWorld(void* world) {
    delete static_cast<tye::ecs::World*>(world);
}

extern "C" PROJECT_EXPORT const TyeEcsReadApiV1* Stage2ProjectReadApi() {
    return &tye::ecs::ReadApi();
}

extern "C" PROJECT_EXPORT const TyeEcsWriteApiV1* Stage2ProjectWriteApi() {
    return &tye::ecs::WriteApi();
}

extern "C" PROJECT_EXPORT std::uint32_t Stage2ProjectCommit(void* world) {
    return world ? static_cast<tye::ecs::World*>(world)->Commit()
                 : TYE_ECS_INVALID_V1;
}

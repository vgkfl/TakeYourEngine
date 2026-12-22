#include "TestComponents.hpp"

#include <dlfcn.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

template <typename T>
T Symbol(void* binary, const char* name) {
    auto* address = dlsym(binary, name);
    if (!address) {
        std::fprintf(stderr, "Missing ECS fixture symbol: %s\n", name);
        std::exit(1);
    }
    return reinterpret_cast<T>(address);
}

void Check(bool ok, const char* description) {
    if (!ok) {
        std::fprintf(stderr, "Project ECS catalog failed: %s\n", description);
        std::exit(1);
    }
}

std::uint32_t CountPosition(void* context, const TyeEcsEntityV1*,
                            const void* values, std::uint32_t count,
                            std::uint32_t stride) {
    auto* total = static_cast<std::int32_t*>(context);
    if (stride != sizeof(Position)) return 0;
    for (std::uint32_t row = 0; row < count; ++row) {
        const auto* position = reinterpret_cast<const Position*>(
            static_cast<const std::byte*>(values) + row * stride);
        *total += position->X;
    }
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    Check(argc == 2, "expected ECS runtime DSO path");
    void* binary = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    Check(binary != nullptr, "could not load ECS runtime DSO");
    const auto create = Symbol<void* (*)(std::uint32_t, std::uint32_t)>(
        binary, "Stage2ProjectCreateWorld");
    const auto destroy = Symbol<void (*)(void*)>(
        binary, "Stage2ProjectDestroyWorld");
    const auto read = Symbol<const TyeEcsReadApiV1* (*)()>(
        binary, "Stage2ProjectReadApi")();
    const auto write = Symbol<const TyeEcsWriteApiV1* (*)()>(
        binary, "Stage2ProjectWriteApi")();
    const auto commit = Symbol<std::uint32_t (*)(void*)>(
        binary, "Stage2ProjectCommit");
    void* world = create(7, 9);
    Check(world != nullptr, "could not create project ECS World");

    TyeEcsComponentContractV1 contract{};
    Check(read->ComponentContract(world, PositionType, &contract) == TYE_ECS_OK_V1 &&
          contract.LayoutHash == PositionLayout &&
          contract.ElementBytes == sizeof(Position),
          "project Position contract missing from ECS runtime");
    Check(read->ComponentContract(world, VelocityType, &contract) == TYE_ECS_INVALID_V1,
          "unlisted component was registered");

    TyeEcsEntityV1 entity{};
    Check(write->QueueCreate(world, {}, &entity) == TYE_ECS_OK_V1 &&
          commit(world) == TYE_ECS_OK_V1, "could not create entity");
    const Position position{42, 3};
    Check(write->QueueSetComponent(world, PositionType, entity,
                                   &position, sizeof(position)) == TYE_ECS_OK_V1 &&
          commit(world) == TYE_ECS_OK_V1, "could not store project component");
    std::int32_t sum = 0;
    Check(read->VisitPage(world, PositionType, 0, &CountPosition, &sum) == TYE_ECS_OK_V1 &&
          sum == 42, "project component was not readable in place");

    destroy(world);
    dlclose(binary);
    return 0;
}

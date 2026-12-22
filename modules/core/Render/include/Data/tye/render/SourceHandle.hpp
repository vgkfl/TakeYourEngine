#pragma once
#include <cstdint>
#include <cstddef>
namespace tye::render {
// Resident Render identity; ECS components belong to the adapter package.
struct SourceHandle final {
    std::uint64_t Value=0,CodeGeneration=0;
    std::uint32_t ModuleIndex=0,ModuleGeneration=0,WorldIndex=0,WorldGeneration=0;
    friend bool operator==(const SourceHandle&,const SourceHandle&)=default;
};
static_assert(sizeof(SourceHandle)==32);
static_assert(alignof(SourceHandle)==8 && offsetof(SourceHandle,CodeGeneration)==8 &&
    offsetof(SourceHandle,ModuleIndex)==16 && offsetof(SourceHandle,WorldGeneration)==28);
}

#pragma once

#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>

namespace tye::project::abi {

// The JSON value describes selected source owners, compilation scopes and rule
// files. It contains no domain type catalog. Borrowed only during Publish.
struct ProjectSourcePlanSink final {
    std::uint32_t StructSize = sizeof(ProjectSourcePlanSink);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Publish)(void*, StringView, ::tye::abi::ModuleError*) noexcept = nullptr;
};

struct ProjectSourcePlanApi final {
    static constexpr TypeId TyeCapabilityId = MakeTypeId("tye.project.source_plan");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.source_plan.v1;selected-owners-scopes-rule-files");
    std::uint32_t StructSize = sizeof(ProjectSourcePlanApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Collect)(void*, const ProjectOpenRequest*,
        ProjectSourcePlanSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
};

} // namespace tye::project::abi

#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

namespace tye::project::abi {
// Copied during Bind. The Host retains the original ProjectManager provider;
// clients acquire its exact generation's public file/asset capabilities.
struct ProjectAuthorContextV1 final {
    static constexpr const char* TyeStableTypeName="tye.project.author_context.v1";
    static constexpr std::uint64_t Contract=MakeTypeId("tye.project.author_context.v1;session;exact-manager-generation;bind-copy");
    std::uint32_t StructSize=sizeof(ProjectAuthorContextV1),Version=1;
    std::uint64_t ContractHash=Contract;
    ProjectSessionHandle Session;
    ModuleGenerationOwner Manager;
};
} // namespace tye::project::abi

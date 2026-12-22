#pragma once

#include <cstdint>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::project::abi {

// Host-owned, immutable for one ProjectSession. Commands copy the value during
// Bind; no ProjectSession, filesystem observer or borrowed string escapes.
// The versioned context name lets old/new command consumers fail closed.
struct ProjectContextV1 final {
    static constexpr const char* TyeStableTypeName = "tye.project.context.v1";
    static constexpr std::uint64_t Contract =
        MakeTypeId("tye.project.context.v1;canonical-root;project-id;bind-copy");
    std::uint32_t StructSize = sizeof(ProjectContextV1);
    std::uint32_t Version = 1;
    std::uint64_t ContractHash = Contract;
    char ProjectId[257]{};
    char ProjectRoot[4096]{};
};

} // namespace tye::project::abi

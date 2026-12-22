#ifndef TYE_PROJECT_LAUNCH_INTENT_API_HPP
#define TYE_PROJECT_LAUNCH_INTENT_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::project::abi {

inline constexpr std::uint32_t MaxProjectLaunchPathBytes = 1024;
inline constexpr std::uint32_t MaxProjectLaunchStatusBytes = 256;

struct ProjectLaunchIntent final {
    std::uint32_t StructSize = sizeof(ProjectLaunchIntent);
    std::uint32_t PathSize = 0;
    std::uint64_t RequestId = 0;
    char RuntimeConfiguration[MaxProjectLaunchPathBytes]{};
};

struct ProjectLaunchOutcome final {
    std::uint32_t StructSize = sizeof(ProjectLaunchOutcome);
    std::uint32_t MessageSize = 0;
    std::uint64_t RequestId = 0;
    bool Launched = false;
    char Message[MaxProjectLaunchStatusBytes]{};
};

// An optional project-owned capability. The Host consumes one intent at an
// Epoch boundary and reports the result; no module launches a process itself.
struct ProjectLaunchIntentApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.launch_intent");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash = MakeTypeId(
        "tye.project.launch_intent.v1;bounded-path;one-in-flight;host-outcome");

    std::uint32_t StructSize = sizeof(ProjectLaunchIntentApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Take)(void*, ProjectLaunchIntent*) noexcept = nullptr;
    std::uint32_t (*Publish)(void*, const ProjectLaunchOutcome*) noexcept = nullptr;
};

}  // namespace tye::project::abi

#endif

#ifndef TYE_CORE_SCHEDULER_CORE_PLAN_BOUNDARY_CONTRACT_HPP
#define TYE_CORE_SCHEDULER_CORE_PLAN_BOUNDARY_CONTRACT_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <cstdint>

namespace tye {

struct BoundaryContract final {
    std::uint8_t InheritScopes = 0;
    std::uint8_t AllowCrossHostDependencies = 0;
    std::uint16_t Reserved = 0;

    [[nodiscard]] static constexpr BoundaryContract ScopedServices() noexcept {
        return BoundaryContract{1, 1, 0};
    }

};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_PLAN_BOUNDARY_CONTRACT_HPP

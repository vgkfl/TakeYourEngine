#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_CHECK_POINT_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_CHECK_POINT_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <span>
#include <string_view>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

struct CheckPoint final {
    static constexpr CheckPoint Named(std::string_view name) noexcept {
        return CheckPoint{MakeTypeId(name), name};
    }

    [[nodiscard]] constexpr bool IsNone() const noexcept { return Id == 0; }

    friend constexpr bool operator==(
        const CheckPoint&,
        const CheckPoint&) = default;

    TypeId Id = 0;
    std::string_view StableName;
};

struct CheckPointSpec final {
    CheckPoint Point;
    std::span<const CheckPoint> Before;
    std::span<const CheckPoint> After;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_CHECK_POINT_HPP

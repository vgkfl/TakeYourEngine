#ifndef TYE_CORE_EXECUTOR_ONE_TBB_VERSION_CONTRACT_HPP
#define TYE_CORE_EXECUTOR_ONE_TBB_VERSION_CONTRACT_HPP

// Internal kernel contract. This header is never installed for modules.

#include <string>
#include <string_view>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::executor_detail {

inline constexpr std::string_view RequiredOneTbbProductVersion = "2023.1.0";
inline constexpr int RequiredOneTbbInterfaceVersion = 12190;

inline Result<void> ValidateOneTbbRuntimeVersion(
    std::string_view compiledProductVersion,
    int compiledInterfaceVersion,
    std::string_view runtimeProductVersion,
    int runtimeInterfaceVersion,
    std::string_view runtimeLibraryPath) {
    if (runtimeProductVersion == compiledProductVersion &&
        runtimeInterfaceVersion == compiledInterfaceVersion) {
        return Result<void>::Success();
    }
    const auto code = runtimeProductVersion != compiledProductVersion
                          ? "executor.onetbb_product_version_mismatch"
                          : "executor.onetbb_interface_mismatch";
    return Result<void>::Failure(
        code,
        "Executor oneTBB runtime mismatch: compiled product " +
            std::string(compiledProductVersion) + ", interface " +
            std::to_string(compiledInterfaceVersion) +
            "; loaded product " + std::string(runtimeProductVersion) +
            ", interface " + std::to_string(runtimeInterfaceVersion) +
            ", library " + std::string(runtimeLibraryPath) + ".");
}

}  // namespace tye::executor_detail

#endif  // TYE_CORE_EXECUTOR_ONE_TBB_VERSION_CONTRACT_HPP

#ifndef TYE_CORE_SCHEDULER_BASE_I_SYSTEM_HOST_PROVIDER_HPP
#define TYE_CORE_SCHEDULER_BASE_I_SYSTEM_HOST_PROVIDER_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

namespace tye {

class ISystemHost;

class ISystemHostProvider {
public:
    virtual ~ISystemHostProvider() = default;
    [[nodiscard]] virtual ISystemHost& GetSystemHost() noexcept = 0;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_BASE_I_SYSTEM_HOST_PROVIDER_HPP

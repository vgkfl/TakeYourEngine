#pragma once

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>

// Test-only allocation/release observation around the real default provider.
struct DefaultStartOptionsProbe final {
    tye::bootstrap::IStartMethod* Interface = nullptr;
    bool RejectNext = false;
    bool FailureConsumed = false;
    unsigned Releases = 0;
    const char* LifecyclePath = nullptr;
};

using ConfigureDefaultStartOptionsProbe = void (*)(DefaultStartOptionsProbe*) noexcept;

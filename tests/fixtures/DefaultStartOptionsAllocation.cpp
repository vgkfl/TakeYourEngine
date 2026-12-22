#include "DefaultStartOptionsProbe.hpp"

#include <cstdio>
#include <cstring>

namespace {
// Keep only a value in the DSO: dyld may postpone unloading until process exit.
char LifecyclePath[4096]{};
}  // namespace

extern "C" __attribute__((visibility("default")))
void TYE_TestConfigureDefaultStartOptionsProbe(DefaultStartOptionsProbe* probe) noexcept {
    if (probe != nullptr && probe->LifecyclePath != nullptr &&
        std::strlen(probe->LifecyclePath) < sizeof(LifecyclePath)) {
        std::strcpy(LifecyclePath, probe->LifecyclePath);
    }
}

__attribute__((destructor)) static void ObserveUnload() {
    if (auto* file = std::fopen(LifecyclePath, "a")) {
        std::fputs("unload\n", file);
        std::fclose(file);
    }
}

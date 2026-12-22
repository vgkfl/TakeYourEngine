#pragma once

// Host-only build policy. No module ABI or runtime configuration can enable
// implementation that was excluded from this kernel build.
#ifndef TYE_KERNEL_EXECUTION_DIAGNOSTICS
#define TYE_KERNEL_EXECUTION_DIAGNOSTICS 1
#endif
#ifndef TYE_KERNEL_PROFILE_SHA256
#define TYE_KERNEL_PROFILE_SHA256 "unconfigured"
#endif

namespace tye::kernel {
inline constexpr bool ExecutionDiagnostics = TYE_KERNEL_EXECUTION_DIAGNOSTICS != 0;
inline constexpr char FeaturesJson[] =
    "{\"schemaVersion\":1,\"kind\":\"tye.kernel-features\",\"profileSha256\":\""
    TYE_KERNEL_PROFILE_SHA256 "\",\"features\":{\"executionDiagnostics\":"
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    "true"
#else
    "false"
#endif
    "}}";
} // namespace tye::kernel

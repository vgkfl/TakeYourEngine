#pragma once

#include "SharedEngineRelease.hpp"
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessTypes.hpp>

namespace tye::service {

// Restart replays the original arguments, but startup has already consumed
// their descriptor. Always hand off the lease held by this process.
inline void AttachEngineLease(bootstrap::ProcessLaunchRequest& child,
                              const SharedEngineRelease& release) {
    auto& args = child.Arguments;
    auto option = std::find(args.begin(), args.end(), "--engine-lease-fd");
    if (option != args.end())
        args.erase(option, option + std::min<std::ptrdiff_t>(2, args.end() - option));
    child.InheritedDescriptor = release.Descriptor();
    args.emplace_back("--engine-lease-fd");
    args.emplace_back(std::to_string(child.InheritedDescriptor));
}

}  // namespace tye::service

#ifndef TYE_MODULE_SDK_HOST_SYNCHRONIZATION_HPP
#define TYE_MODULE_SDK_HOST_SYNCHRONIZATION_HPP

#include <mutex>

namespace tye::detail {
// SDK implementation boundary shared by SystemHost and its C object/resource
// lifetime adapters. Preserve each caller's original mutex and acquisition
// order; only acquisition's std::system_error is fatal, before ABI/OOM recovery.
[[nodiscard]] std::unique_lock<std::mutex> LockSystemHostMutex(
    std::mutex& mutex, bool tryOnly = false);
[[nodiscard]] std::scoped_lock<std::mutex, std::mutex> LockSystemHostMutexes(
    std::mutex& first, std::mutex& second);
}

#endif

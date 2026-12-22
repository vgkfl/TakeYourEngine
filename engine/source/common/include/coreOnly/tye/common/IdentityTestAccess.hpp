#ifndef TYE_CORE_COMMON_IDENTITY_TEST_ACCESS_HPP
#define TYE_CORE_COMMON_IDENTITY_TEST_ACCESS_HPP
#include <cstdint>
namespace tye {
class AsyncExecutionRuntime;
class AsyncTaskGroupRuntime;
class Scheduler;
namespace identity_test {
// Internal boundary injection, never installed. Only use on idle test owners.
struct Access {
    static void Seed(AsyncExecutionRuntime&, std::uint32_t generation, std::uint64_t next);
    static void Seed(AsyncTaskGroupRuntime&, std::uint32_t generation);
    static void Seed(Scheduler&, std::uint64_t next);
};
}
}
#endif

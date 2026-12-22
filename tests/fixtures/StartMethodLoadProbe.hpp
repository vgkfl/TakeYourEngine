#ifndef TYE_TEST_START_METHOD_LOAD_PROBE_HPP
#define TYE_TEST_START_METHOD_LOAD_PROBE_HPP

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>

namespace tye::bootstrap {

inline constexpr char LoadProbeMethodId[] =
    "tye.start.fixture.description-copy-with-an-owned-interface-and-library";
inline constexpr char LoadProbeBuildId[] =
    "fixture-build-description-copy-must-release-before-its-library-owner-retires";

// Test fixture state; never part of the production StartMethod contract.
struct StartMethodLoadProbe {
    void (*BeforeDescriptionCopy)() noexcept = nullptr;
    IStartMethod* Live = nullptr;
    std::uint32_t Releases = 0;
    std::uint32_t Unloads = 0;
};

using ConfigureStartMethodLoadProbe = void (*)(StartMethodLoadProbe*) noexcept;

}  // namespace tye::bootstrap

#endif

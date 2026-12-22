#include <Bootstrapper/service/StartMethodLibrary.hpp>
#include "../fixtures/StartMethodLoadProbe.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>

// One bounded failure, armed by Describe only after the real interface exists.
static thread_local int RejectAfter = -1;
static thread_local int DescriptionFailure = -1;
static thread_local bool FailureConsumed = false;

void* operator new(std::size_t size) {
    if (RejectAfter == 0) {
        RejectAfter = -1;
        FailureConsumed = true;
        throw std::bad_alloc{};
    }
    if (RejectAfter > 0) --RejectAfter;
    if (void* value = std::malloc(std::max<std::size_t>(size, 1))) return value;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

namespace {
using namespace tye::bootstrap;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void ArmDescriptionFailure() noexcept {
    RejectAfter = DescriptionFailure;
}

void Scenario(const std::filesystem::path& path, int failAfter) {
    StartMethodLoadProbe probe;
    auto close = [](void* handle) { if (handle != nullptr) ::dlclose(handle); };
    std::unique_ptr<void, decltype(close)> fixture(
        ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL), close);
    Require(fixture != nullptr, "open the existing valid StartMethod fixture");
    void* symbol = ::dlsym(fixture.get(), "TYE_TestConfigureStartMethodLoadProbe");
    Require(symbol != nullptr, "find the fixture-only load probe");
    ConfigureStartMethodLoadProbe configure = nullptr;
    static_assert(sizeof(configure) == sizeof(symbol));
    std::memcpy(&configure, &symbol, sizeof(configure));
    probe.BeforeDescriptionCopy = &ArmDescriptionFailure;
    configure(&probe);
    DescriptionFailure = failAfter;
    FailureConsumed = false;
    bool threw = false;
    bool copied = false;
    bool moved = false;
    try {
        auto loaded = StartMethodLibrary::Load(path);
        RejectAfter = -1;
        if (loaded) {
            copied = loaded.Value().MethodId() == LoadProbeMethodId &&
                     loaded.Value().BuildId() == LoadProbeBuildId;
            auto owned = std::move(loaded).Value();
            moved = probe.Live != nullptr && probe.Releases == 0 &&
                    owned.MethodId() == LoadProbeMethodId &&
                    owned.BuildId() == LoadProbeBuildId;
        }
    } catch (const std::bad_alloc&) {
        RejectAfter = -1;
        threw = true;
    }
    RejectAfter = -1;
    const bool returned = probe.Live == nullptr && probe.Releases == 1;
    const bool stillPinned = probe.Unloads == 0;
    // The old implementation leaves this valid object live. Clean it before
    // reporting failure, while the explicit fixture pin still protects its code.
    if (probe.Live != nullptr) probe.Live->Release();
    fixture.reset();
    const bool unloadedOnce = probe.Unloads == 1;
    std::cout << "description_fail_after=" << failAfter
              << " threw=" << threw << " consumed=" << FailureConsumed
              << " released_before_cleanup=" << returned
              << " unloaded_once=" << unloadedOnce << '\n';
    Require(returned, "Load did not release the acquired interface before returning/unwinding");
    Require(stillPinned && unloadedOnce, "release and final library close order");
    Require(failAfter < 0 ? (!threw && copied && moved && !FailureConsumed)
                          : (threw && FailureConsumed),
            "exact descriptor copy failure or successful ownership transfer");
}
}  // namespace

int main(int argc, char* argv[]) {
    try {
        Require(argc == 2, "usage: start_method_load_ownership_tests FIXTURE");
        const std::filesystem::path path(argv[1]);
        Scenario(path, 0);
        Scenario(path, 1);
        Scenario(path, -1);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        RejectAfter = -1;
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}

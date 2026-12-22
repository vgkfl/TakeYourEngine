#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include "../fixtures/DefaultStartOptionsProbe.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define TYE_OPTIONS_SANITIZER_ALLOCATOR 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define TYE_OPTIONS_SANITIZER_ALLOCATOR 1
#endif
#endif
#if defined(TYE_OPTIONS_SANITIZER_ALLOCATOR)
#include <sanitizer/allocator_interface.h>
#endif

// Executable-level replacement also observes libc++ allocations made for the
// real DSO. Reject only the calling thread's next allocation, then recover.
static thread_local DefaultStartOptionsProbe* ActiveProbe = nullptr;
static void ObserveInterfaceRelease(const volatile void* value) noexcept {
    if (ActiveProbe != nullptr && value == ActiveProbe->Interface) {
        ++ActiveProbe->Releases;
        if (auto* file = std::fopen(ActiveProbe->LifecyclePath, "a")) {
            std::fputs("release\n", file);
            std::fclose(file);
        }
    }
}
void* operator new(std::size_t size) {
    if (ActiveProbe != nullptr && ActiveProbe->RejectNext) {
        ActiveProbe->RejectNext = false;
        ActiveProbe->FailureConsumed = true;
        throw std::bad_alloc{};
    }
    if (void* value = std::malloc(std::max<std::size_t>(size, 1))) return value;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept {
#if !defined(TYE_OPTIONS_SANITIZER_ALLOCATOR)
    ObserveInterfaceRelease(value);
#endif
    std::free(value);
}
void operator delete[](void* value) noexcept { ::operator delete(value); }
void operator delete(void* value, std::size_t) noexcept { ::operator delete(value); }
void operator delete[](void* value, std::size_t) noexcept { ::operator delete(value); }

namespace {
using namespace tye::bootstrap;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
Function Symbol(void* library, const char* name) {
    void* symbol = ::dlsym(library, name);
    Require(symbol != nullptr, "Find the actual default entry and test-only allocator probe");
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(symbol));
    std::memcpy(&function, &symbol, sizeof(function));
    return function;
}

struct RootCalls final {
    unsigned Reservations = 0;
    unsigned Other = 0;
};

HostRetainedRootServices StopBeforeHost(RootCalls& calls) {
    return HostRetainedRootServices{
        &calls,
        [](void* context, HostRetainedRootToken*, StartMethodError* error) noexcept {
            ++static_cast<RootCalls*>(context)->Reservations;
            if (error != nullptr) std::strcpy(error->Code, "test.options_parsed");
            return std::uint32_t{0};
        },
        [](void* context, HostRetainedRootToken, std::shared_ptr<void>,
           ReapHostRetainedRootFunction, FinalizeHostRetainedRootFunction,
           std::shared_ptr<const void>, StartMethodError*) noexcept {
            ++static_cast<RootCalls*>(context)->Other;
            return std::uint32_t{0};
        },
        [](void* context, HostRetainedRootToken) noexcept {
            ++static_cast<RootCalls*>(context)->Other;
        },
        [](void* context) noexcept { ++static_cast<RootCalls*>(context)->Other; }};
}

void Scenario(const char* libraryPath, const char* configuration,
              bool reject, bool errorSlot, const char* lifecyclePath) {
    DefaultStartOptionsProbe probe;
    probe.LifecyclePath = lifecyclePath;
    struct ProbeScope final {
        explicit ProbeScope(DefaultStartOptionsProbe& value) { ActiveProbe = &value; }
        ~ProbeScope() { ActiveProbe = nullptr; }
    } probeScope(probe);
    auto close = [](void* handle) { if (handle != nullptr) ::dlclose(handle); };
    std::unique_ptr<void, decltype(close)> library(::dlopen(libraryPath, RTLD_NOW | RTLD_LOCAL), close);
    Require(library != nullptr, "Open the DSO built from the actual default provider source");
    auto configure = Symbol<ConfigureDefaultStartOptionsProbe>(
        library.get(), "TYE_TestConfigureDefaultStartOptionsProbe");
    auto entry = Symbol<GetStartMethodInterfaceFunction>(library.get(), StartMethodEntryPoint);
    configure(&probe);
    StartMethodError error;
    IStartMethod* interface = nullptr;
    Require(entry(&interface, &error) != 0 && interface != nullptr, "Create the real default interface");
    auto release = [](IStartMethod* value) { if (value != nullptr) value->Release(); };
    std::unique_ptr<IStartMethod, decltype(release)> method(interface, release);
    probe.Interface = interface;
    Bootstrapper bootstrapper;
    const char* arguments[] = {"default-options-test", "--runtime-config", configuration};
    RootCalls calls;
    StartMethodRequest request;
    request.Bootstrap = &bootstrapper;
    request.ExecutablePath = arguments[0];
    request.ArgumentCount = 3;
    request.Arguments = arguments;
    request.CodeLifetime = std::make_shared<int>(1);
    request.RetainedRoots = StopBeforeHost(calls);
    // No allocating operation precedes ParseOptions' path copy in this request.
    probe.RejectNext = reject;
    const auto started = method->Start(request, errorSlot ? &error : nullptr);
    const bool consumed = probe.FailureConsumed;
    probe.RejectNext = false;
    const bool originalError = !errorSlot ||
        std::string_view(error.Code) == (reject ? "bootstrap.default.exception" : "test.options_parsed");
    const bool boundedMessage = !reject || !errorSlot || error.Message[0] != '\0';
    method.reset();
    const bool released = probe.Releases == 1;
    library.reset();
    std::cout << "path_copy_failure=" << reject << " error_slot=" << errorSlot
              << " consumed=" << consumed << " root_reservations=" << calls.Reservations
              << " released=" << probe.Releases << '\n';
    Require(started == 0 && consumed == reject && originalError && boundedMessage,
        "Return the original bounded error after exactly one path-copy allocation failure");
    Require(calls.Reservations == (reject ? 0u : 1u) && calls.Other == 0,
        "Failed parsing must not start or retain a Host root; normal parsing reaches its original reservation");
    Require(released, "The actual default interface must Release exactly once before closing the library");
    // The parent verifies release -> unload exactly once after normal process
    // exit too, accommodating dyld retaining this real provider's mapping.
}
}  // namespace

int main(int argc, char* argv[]) {
    try {
#if defined(TYE_OPTIONS_SANITIZER_ALLOCATOR)
        // Sanitizers intercept DSO delete before executable interposition.
        // Observe their real allocator entry, retaining the same count/order.
        Require(__sanitizer_install_malloc_and_free_hooks(
            [](const volatile void*, std::size_t) {}, &ObserveInterfaceRelease) != 0,
            "Install the actual sanitizer deallocation observer before creating the interface");
#endif
        Require(argc == 5, "usage: default_start_options_allocation_tests DSO CONFIG CASE TRACE");
        Require(std::filesystem::is_regular_file(argv[2]) && std::strlen(argv[2]) > 64,
            "Use an existing valid long runtime-configuration path");
        const std::string_view mode(argv[3]);
        Require(mode == "allocation" || mode == "null-error" || mode == "normal", "Known finite test case");
        Scenario(argv[1], argv[2], mode != "normal", mode != "null-error", argv[4]);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}

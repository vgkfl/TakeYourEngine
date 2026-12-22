#include "StartMethodLibrary.hpp"
#include "HostLocationAssembly.hpp"
#include "RetainedHostRootRegistry.hpp"
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/RetainedHostRootTestHooks.hpp>
#include <common/include/coreOnly/tye/common/KernelBuildFeatures.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace tye::bootstrap {
namespace {
std::atomic<StartMethodCodeLifetimeHook> CodeLifetimeHookForTesting{nullptr};

Result<void> InterfaceFailure(
    const StartMethodError& error,
    const char* fallbackCode,
    const char* fallbackMessage) {
    return Result<void>::Failure(
        error.Code[0] == '\0' ? fallbackCode : error.Code,
        error.Message[0] == '\0' ? fallbackMessage : error.Message);
}

}  // namespace

void SetStartMethodCodeLifetimeHookForTesting(StartMethodCodeLifetimeHook hook) noexcept {
    CodeLifetimeHookForTesting.store(hook, std::memory_order_release);
}

StartMethodLibrary::~StartMethodLibrary() {
    Reset();
}

StartMethodLibrary::StartMethodLibrary(
    StartMethodLibrary&& other) noexcept
    : _library(std::move(other._library)),
      _interface(std::exchange(other._interface, nullptr)),
      _methodId(std::move(other._methodId)),
      _buildId(std::move(other._buildId)),
      _retirementSessions(std::move(other._retirementSessions)) {}

StartMethodLibrary& StartMethodLibrary::operator=(
    StartMethodLibrary&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    Reset();
    _library = std::move(other._library);
    _interface = std::exchange(other._interface, nullptr);
    _methodId = std::move(other._methodId);
    _buildId = std::move(other._buildId);
    _retirementSessions = std::move(other._retirementSessions);
    return *this;
}

Result<StartMethodLibrary> StartMethodLibrary::Load(
    const std::filesystem::path& path) {
    if (path.empty()) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_path_empty",
            "The start-method dynamic-library path is empty.");
    }

    auto opened = DynamicLibrary::Open(path);
    if (!opened) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_library_open_failed",
            opened.GetError().Message());
    }
    auto library = std::move(opened).Value();
    auto symbol = library.FindSymbol(StartMethodEntryPoint);
    if (!symbol) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_entry_missing",
            symbol.GetError().Message());
    }

    auto* rawSymbol = symbol.Value();
    GetStartMethodInterfaceFunction getInterface = nullptr;
    static_assert(sizeof(getInterface) == sizeof(rawSymbol));
    std::memcpy(&getInterface, &rawSymbol, sizeof(getInterface));
    if (getInterface == nullptr) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_entry_invalid",
            "The start-method entry point resolved to a null function.");
    }

    IStartMethod* interface = nullptr;
    StartMethodError error;
    if (getInterface(&interface, &error) == 0) {
        if (interface != nullptr) {
            interface->Release();
        }
        auto failure = InterfaceFailure(
            error,
            "bootstrap.start_method_interface_failed",
            "The start-method library failed to create its interface.");
        return Result<StartMethodLibrary>::Failure(failure.GetError());
    }
    if (interface == nullptr) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_interface_invalid",
            "The start-method entry point returned a null interface.");
    }

    // Adopt before any description copy can allocate. On failure the existing
    // owner releases the interface while its library is still alive.
    StartMethodLibrary method(std::move(library), interface);
    const auto description = method._interface->Describe();
    if (description.StructSize < sizeof(StartMethodView) ||
        description.MethodId == nullptr || description.MethodId[0] == '\0' ||
        description.BuildId == nullptr || description.BuildId[0] == '\0') {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.start_method_description_invalid",
            "The start-method interface returned an invalid description.");
    }

    method._methodId = description.MethodId;
    method._buildId = description.BuildId;
#if TYE_KERNEL_PACKAGE_BUILD
    if (method._methodId == "tye.start.default" &&
        method._buildId != "kernel-" TYE_KERNEL_PROFILE_SHA256) {
        return Result<StartMethodLibrary>::Failure(
            "bootstrap.kernel_profile_mismatch",
            "The default StartMethod was built for a different kernel package configuration.");
    }
#endif
    return Result<StartMethodLibrary>::Success(std::move(method));
}

Result<void> StartMethodLibrary::Execute(
    const StartMethodRequest& request) {
    return ExecuteWithLocationAssemblyForTesting(
        request, LocationAssemblyServicesForProcess());
}

Result<void> StartMethodLibrary::ExecuteWithLocationAssemblyForTesting(
    const StartMethodRequest& request,
    HostLocationAssemblyServices assembly) {
    if (_interface == nullptr) {
        return Result<void>::Failure(
            "bootstrap.start_method_interface_invalid",
            "The start-method interface is not available.");
    }
    StartMethodError error;
    if (!HasSupportedStartMethodContract(request)) {
        return Result<void>::Failure(
            "bootstrap.start_method_request_unsupported",
            "StartMethod v4 requires an exact request and complete embedded location input.");
    }
    _retirementSessions.erase(std::remove_if(_retirementSessions.begin(),
        _retirementSessions.end(), RetainedHostRootSessionIdle),
        _retirementSessions.end());
    try {
        _retirementSessions.reserve(_retirementSessions.size() + 1);
    } catch (...) {
        return Result<void>::Failure("bootstrap.retained_session_capacity",
            "The Host could not retain this StartMethod execution's retirement session.");
    }
    auto session = OpenRetainedHostRootSession();
    if (!session) {
        return Result<void>::Failure("bootstrap.retained_session_unavailable",
            "The Host could not create a retained-root execution session.");
    }
    _retirementSessions.push_back(session);
    auto invocation = request;
    invocation.StructSize = sizeof(StartMethodRequest);
    invocation.CodeLifetime = _library.CodeLifetime();
    invocation.RetainedRoots = RetainedHostRootServicesForSession(session);
    invocation.LocationAssembly = assembly;
    if (const auto hook = CodeLifetimeHookForTesting.load(std::memory_order_acquire)) hook(invocation.CodeLifetime);
    const auto started = _interface->Start(invocation, &error);
    SealRetainedHostRootSession(session);
    if (started == 0) {
        return InterfaceFailure(
            error,
            "bootstrap.start_method_failed",
            "The selected start method failed without a diagnostic.");
    }
    return Result<void>::Success();
}

Result<void> StartMethodLibrary::JoinRetainedRoots(
    std::chrono::steady_clock::time_point deadline) noexcept {
    for (const auto& session : _retirementSessions) {
        auto joined = JoinRetainedHostRootSession(session, deadline);
        if (!joined) return joined;
    }
    _retirementSessions.clear();
    return Result<void>::Success();
}

void StartMethodLibrary::RetainCodeUntilProcessExit() noexcept {
    _library.RetainUntilProcessExit();
}

void StartMethodLibrary::Reset() noexcept {
    if (_interface == nullptr) {
        return;
    }
    _interface->Release();
    _interface = nullptr;
}

}  // namespace tye::bootstrap

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>

#ifndef TYE_START_METHOD_FIXTURE_KIND
#define TYE_START_METHOD_FIXTURE_KIND 0
#endif

#if TYE_START_METHOD_FIXTURE_KIND == 0
#include "StartMethodLoadProbe.hpp"
#endif

#if TYE_START_METHOD_FIXTURE_KIND == 0
#define TYE_START_METHOD_FIXTURE_CLASS LifecycleFixtureStartMethod
#elif TYE_START_METHOD_FIXTURE_KIND == 1
#define TYE_START_METHOD_FIXTURE_CLASS NullFixtureStartMethod
#elif TYE_START_METHOD_FIXTURE_KIND == 2
#define TYE_START_METHOD_FIXTURE_CLASS InvalidDescriptionFixtureStartMethod
#elif TYE_START_METHOD_FIXTURE_KIND == 3
#define TYE_START_METHOD_FIXTURE_CLASS EntryFailureFixtureStartMethod
#else
#define TYE_START_METHOD_FIXTURE_CLASS LegacyFixtureStartMethod
#endif

namespace tye::bootstrap {
namespace {

char LifecyclePath[1024]{};

#if TYE_START_METHOD_FIXTURE_KIND == 0
StartMethodLoadProbe* LoadProbe = nullptr;
#endif

void CopyText(char* target, std::size_t capacity, std::string_view value) {
    if (target == nullptr || capacity == 0) {
        return;
    }
    const auto count = std::min(capacity - 1, value.size());
    std::memcpy(target, value.data(), count);
    target[count] = '\0';
}

void SetError(
    StartMethodError* error,
    std::string_view code,
    std::string_view message) noexcept {
    if (error == nullptr) {
        return;
    }
    CopyText(error->Code, sizeof(error->Code), code);
    CopyText(error->Message, sizeof(error->Message), message);
}

void AppendLifecycle(const char* event) noexcept {
    if (LifecyclePath[0] == '\0') {
        return;
    }
    auto* file = std::fopen(LifecyclePath, "a");
    if (file == nullptr) {
        return;
    }
    std::fputs(event, file);
    std::fputc('\n', file);
    std::fclose(file);
}

bool HasArgument(
    const StartMethodRequest& request,
    std::string_view expected) noexcept {
    for (std::int32_t index = 1; index < request.ArgumentCount; ++index) {
        if (request.Arguments[index] != nullptr &&
            std::string_view(request.Arguments[index]) == expected) {
            return true;
        }
    }
    return false;
}

void CaptureLifecyclePath(const StartMethodRequest& request) noexcept {
    for (std::int32_t index = 1; index + 1 < request.ArgumentCount; ++index) {
        if (request.Arguments[index] != nullptr &&
            std::string_view(request.Arguments[index]) ==
                "--lifecycle-file" &&
            request.Arguments[index + 1] != nullptr) {
            CopyText(
                LifecyclePath,
                sizeof(LifecyclePath),
                request.Arguments[index + 1]);
            return;
        }
    }
}

bool KeepFixtureRoot(const std::shared_ptr<void>&) noexcept {
    return false;
}

class TYE_START_METHOD_FIXTURE_CLASS final : public IStartMethod {
public:
    [[nodiscard]] StartMethodView Describe() const noexcept override {
#if TYE_START_METHOD_FIXTURE_KIND == 0
        if (LoadProbe != nullptr) {
            if (LoadProbe->BeforeDescriptionCopy != nullptr) {
                LoadProbe->BeforeDescriptionCopy();
            }
            return StartMethodView{sizeof(StartMethodView),
                                   LoadProbeMethodId, LoadProbeBuildId};
        }
#endif
#if TYE_START_METHOD_FIXTURE_KIND == 2
        return StartMethodView{sizeof(StartMethodView), "", nullptr};
#else
        return StartMethodView{
            sizeof(StartMethodView),
            "tye.start.fixture",
            "fixture-validation",
        };
#endif
    }

    std::uint32_t Start(
        const StartMethodRequest& request,
        StartMethodError* error) noexcept override {
        if (!HasSupportedStartMethodContract(request) || !request.LocationAssembly.IsValid() ||
            request.Bootstrap == nullptr || request.ArgumentCount <= 0 ||
            request.Arguments == nullptr) {
            SetError(
                error,
                "fixture.request_invalid",
                "The fixture received an invalid request.");
            return 0;
        }
        CaptureLifecyclePath(request);
        AppendLifecycle("start");
        if (HasArgument(request, "--fixture-retirement-blocked")) {
            AppendLifecycle("blocked");
            SetError(
                error,
                "async.retirement_blocked",
                "The fixture retained a non-cooperative callback.");
            return 0;
        }
        if (HasArgument(request, "--fixture-root-retained")) {
            if (!request.RetainedRoots.IsValid() ||
                request.CodeLifetime == nullptr) {
                SetError(
                    error,
                    "fixture.retained_root_services_missing",
                    "The fixture did not receive Host retained-root services.");
                return 0;
            }
            HostRetainedRootToken token;
            if (request.RetainedRoots.Reserve(
                    request.RetainedRoots.Context, &token, error) == 0) {
                return 0;
            }
            std::shared_ptr<void> root;
            try {
                root = std::make_shared<std::uint8_t>(1);
            } catch (...) {
                request.RetainedRoots.Release(
                    request.RetainedRoots.Context, token);
                SetError(
                    error,
                    "fixture.retained_root_allocation_failed",
                    "The fixture could not allocate its retained root.");
                return 0;
            }
            if (request.RetainedRoots.Retain(
                    request.RetainedRoots.Context,
                    token,
                    std::move(root),
                    &KeepFixtureRoot,
                    nullptr,
                    request.CodeLifetime,
                    error) == 0) {
                request.RetainedRoots.Release(
                    request.RetainedRoots.Context, token);
                return 0;
            }
            AppendLifecycle("root-retained");
            SetError(
                error,
                "runtime.host_root_retained",
                "The fixture retained a blocked Host dependency root.");
            return 0;
        }
        if (HasArgument(request, "--fixture-fail")) {
            AppendLifecycle("fail");
            SetError(
                error,
                "fixture.start_failed",
                "The fixture was asked to fail during Start.");
            return 0;
        }
        return 1;
    }

    void Release() noexcept override {
#if TYE_START_METHOD_FIXTURE_KIND == 0
        if (LoadProbe != nullptr) {
            ++LoadProbe->Releases;
            if (LoadProbe->Live == this) LoadProbe->Live = nullptr;
        }
#endif
        AppendLifecycle("release");
        delete this;
    }
};

#if TYE_START_METHOD_FIXTURE_KIND == 0 && \
    (defined(__GNUC__) || defined(__clang__))
__attribute__((destructor)) void RecordUnload() {
    if (LoadProbe != nullptr) ++LoadProbe->Unloads;
    AppendLifecycle("unload");
}
#endif

}  // namespace
}  // namespace tye::bootstrap

#if TYE_START_METHOD_FIXTURE_KIND == 0
TYE_START_METHOD_EXPORT void TYE_START_METHOD_CALL
TYE_TestConfigureStartMethodLoadProbe(
    tye::bootstrap::StartMethodLoadProbe* probe) noexcept {
    tye::bootstrap::LoadProbe = probe;
}
#endif

#if TYE_START_METHOD_FIXTURE_KIND == 4
TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodApi() noexcept {
    return 1;
}
#elif TYE_START_METHOD_FIXTURE_KIND == 5
// The retired unversioned entry must never be called as the v3 interface.
TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodInterface() noexcept { return 0; }
#elif TYE_START_METHOD_FIXTURE_KIND == 6
TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodInterface_v2() noexcept { return 0; }
#else
TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodInterface_v4(
    tye::bootstrap::IStartMethod** output,
    tye::bootstrap::StartMethodError* error) noexcept {
#if TYE_START_METHOD_FIXTURE_KIND == 3
    if (output != nullptr) {
        *output = nullptr;
    }
    tye::bootstrap::SetError(
        error,
        "fixture.entry_failed",
        "The fixture entry point was asked to fail.");
    return 0;
#elif TYE_START_METHOD_FIXTURE_KIND == 1
    static_cast<void>(error);
    if (output != nullptr) {
        *output = nullptr;
    }
    return 1;
#else
    if (output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "fixture.output_missing",
            "The fixture output pointer is null.");
        return 0;
    }
    *output = new (std::nothrow)
        tye::bootstrap::TYE_START_METHOD_FIXTURE_CLASS();
    if (*output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "fixture.allocation_failed",
            "The fixture interface could not be allocated.");
        return 0;
    }
#if TYE_START_METHOD_FIXTURE_KIND == 0
    if (tye::bootstrap::LoadProbe != nullptr) {
        tye::bootstrap::LoadProbe->Live = *output;
    }
#endif
    return 1;
#endif
}
#endif

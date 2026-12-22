#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string_view>

#ifndef TYE_START_METHOD_BUILD_ID
#define TYE_START_METHOD_BUILD_ID "development"
#endif

namespace tye::bootstrap {
namespace {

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

class VerificationStartMethod final : public IStartMethod {
public:
    [[nodiscard]] StartMethodView Describe() const noexcept override {
        return StartMethodView{
            sizeof(StartMethodView),
            "tye.start.verification",
            TYE_START_METHOD_BUILD_ID,
        };
    }

    std::uint32_t Start(
        const StartMethodRequest& request,
        StartMethodError* error) noexcept override {
        if (!HasSupportedStartMethodContract(request) ||
            request.Bootstrap == nullptr || request.ExecutablePath == nullptr ||
            request.ArgumentCount <= 0 || request.Arguments == nullptr ||
            request.Arguments[0] == nullptr ||
            std::string_view(request.ExecutablePath) != request.Arguments[0]) {
            SetError(
                error,
                "verification.request_invalid",
                "Verification received an invalid start-method request.");
            return 0;
        }
        for (std::int32_t index = 1; index < request.ArgumentCount; ++index) {
            if (request.Arguments[index] == nullptr) {
                SetError(
                    error,
                    "verification.argument_invalid",
                    "Verification received a null argument.");
                return 0;
            }
            if (std::string_view(request.Arguments[index]) ==
                "--start-method") {
                SetError(
                    error,
                    "verification.host_argument_leaked",
                    "Bootstrapper forwarded its --start-method option.");
                return 0;
            }
        }
        return 1;
    }

    void Release() noexcept override {
        delete this;
    }
};

}  // namespace
}  // namespace tye::bootstrap

TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodInterface_v4(
    tye::bootstrap::IStartMethod** output,
    tye::bootstrap::StartMethodError* error) noexcept {
    if (output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "verification.output_missing",
            "Verification output pointer is null.");
        return 0;
    }
    *output = new (std::nothrow) tye::bootstrap::VerificationStartMethod();
    if (*output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "verification.allocation_failed",
            "Verification interface allocation failed.");
        return 0;
    }
    return 1;
}

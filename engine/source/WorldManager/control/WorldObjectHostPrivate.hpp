#pragma once

#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <common/include/coreOnly/tye/common/DiagnosticBridge.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>
#include <common/include/coreOnly/tye/common/HostBorrowIdentity.hpp>
#include <optional>

#include <algorithm>
#include <cstring>
#include <memory>
#include <limits>
#include <string>

namespace tye {

class CAbiObjectHostServices;

std::shared_ptr<CAbiObjectHostServices> CreateCAbiObjectHostServices(
    ModuleGenerationOwner owner, WorldHandle world, abi::ResourceHostApi resources,
    abi::ControlAccessHostApi controls, abi::HostPortHostApi ports,
    const abi::LauncherBindingContext* launcherBinding, DiagnosticBridge* diagnostics,
    CapabilityContext* capabilities, std::shared_ptr<AccessProviderSession> accessSession = {},
    bool locationCandidate = false);

const TyeAbiObjectHostContext& ObjectHostContext(const CAbiObjectHostServices& services) noexcept;
void BeginObjectHostRetire(CAbiObjectHostServices& services) noexcept;
std::shared_ptr<AccessProviderSession> ObjectHostAccessSession(
    const CAbiObjectHostServices& services) noexcept;
std::size_t ObjectHostActiveLeaseUsesForTesting(const CAbiObjectHostServices& services) noexcept;

class ObjectHostBindWindow final {
public:
    explicit ObjectHostBindWindow(const TyeAbiObjectHostContext* host) noexcept;
    ~ObjectHostBindWindow();
    ObjectHostBindWindow(const ObjectHostBindWindow&) = delete;
    ObjectHostBindWindow& operator=(const ObjectHostBindWindow&) = delete;

private:
    CAbiObjectHostServices* _services = nullptr;
    void* _previousContext = nullptr;
    std::optional<HostCallbackContext<CAbiObjectHostServices>> _callback;
};

bool CurrentControlBindWindowPlaced() noexcept;
bool MatchesCurrentControlBindWindow(const abi::ControlAccessHostApi& host,
    ModuleGenerationOwner owner, WorldHandle world) noexcept;
bool NormalizeControlBindRequest(const TyeAbiControlAccessRequest& request,
    abi::ControlAccessRequest& output, TyeAbiModuleError* error) noexcept;

inline std::string ReadModuleText(const char* text, std::size_t capacity) {
    std::size_t length = 0;
    while (length < capacity && text[length] != '\0') ++length;
    return std::string(text, length);
}

inline void SetCAbiModuleError(TyeAbiModuleError* error, const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* target, std::size_t capacity, const char* value) {
        if (capacity == 0 || value == nullptr) return;
        const auto length = std::min(std::strlen(value), capacity - 1);
        std::memcpy(target, value, length);
        target[length] = '\0';
    };
    copy(error->Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY, code);
    copy(error->Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY, message);
}

template <typename T, std::size_t Size>
bool AllZero(const T (&values)[Size]) noexcept {
    return std::all_of(std::begin(values), std::end(values),
        [](const auto value) { return value == 0; });
}

inline TyeAbiGenerationOwner ToCAbi(ModuleGenerationOwner owner) noexcept {
    return TyeAbiGenerationOwner{
        {owner.Module.Index, owner.Module.Generation}, owner.CodeGeneration};
}

inline TyeAbiHandle ToCAbi(WorldHandle world) noexcept {
    return TyeAbiHandle{world.Index, world.Generation};
}

inline TyeAbiOpaqueHandle EncodeControlToken(abi::ControlAccessToken token) noexcept {
    if (!token.Id || token.Id > std::numeric_limits<std::uint32_t>::max()) return {};
    return {static_cast<std::uint32_t>(token.Id),
        static_cast<std::uint32_t>(token.Generation), token.Generation};
}

inline TyeAbiDiagnosticHostApi MakeCAbiObjectDiagnosticHost(
    DiagnosticBridge* diagnostics) noexcept {
    return MakeCAbiDiagnosticHostApi(diagnostics);
}

} // namespace tye

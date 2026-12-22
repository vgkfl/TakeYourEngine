#ifndef TYE_COMMON_DIAGNOSTIC_BRIDGE_HPP
#define TYE_COMMON_DIAGNOSTIC_BRIDGE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include <ModuleSdk/include/Interface/tye/diagnostic/DiagnosticHostApi.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace tye {

enum class DiagnosticBridgeState : std::uint8_t {
    Open,
    Quiescing,
    Closed,
};

class DiagnosticBridge final {
public:
    DiagnosticBridge(
        EventLog& events,
        ModuleGenerationOwner owner,
        WorldHandle world,
        TypeId component,
        DiagnosticPhase phase) noexcept;

    DiagnosticBridge(const DiagnosticBridge&) = delete;
    DiagnosticBridge& operator=(const DiagnosticBridge&) = delete;

    [[nodiscard]] abi::DiagnosticHostApi Api() noexcept;
    void SetPhase(DiagnosticPhase phase) noexcept;
    void BeginQuiesce() noexcept;
    void AbortQuiesce() noexcept;
    void CloseCallbacksAndWait() noexcept;
    [[nodiscard]] DiagnosticBridgeState State() const noexcept;
    [[nodiscard]] ModuleGenerationOwner ModuleOwner() const noexcept {
        return _producer.Module;
    }

private:
    static std::uint32_t Emit(
        void* context,
        const abi::ModuleDiagnosticEventView* event,
        abi::ModuleError* outError) noexcept;
    std::uint32_t Emit(
        const abi::ModuleDiagnosticEventView& event,
        abi::ModuleError* outError) noexcept;
    [[nodiscard]] bool ClaimCallback() noexcept;
    void ReleaseCallback() noexcept;

    EventLog* _events = nullptr;
    DiagnosticProducer _producer;
    std::atomic<DiagnosticPhase> _phase{DiagnosticPhase::Runtime};
    mutable std::mutex _mutex;
    std::condition_variable _condition;
    DiagnosticBridgeState _state = DiagnosticBridgeState::Open;
    std::size_t _callbackBodiesInFlight = 0;
};

}  // namespace tye

#endif  // TYE_COMMON_DIAGNOSTIC_BRIDGE_HPP

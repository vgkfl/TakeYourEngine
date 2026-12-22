#ifndef TYE_EDITOR_SIMULATION_API_HPP
#define TYE_EDITOR_SIMULATION_API_HPP

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

#include <cstdint>

namespace tye::editor {

inline constexpr TypeId SimulationControlType =
    MakeTypeId("tye.editor.simulation.control");

enum class SimulationMode : std::uint32_t { Running, Paused, Stopped };

struct SimulationTickGate final {
    std::uint32_t StructSize = sizeof(SimulationTickGate);
    SimulationMode Mode = SimulationMode::Running;
    std::uint32_t Advance = 1;
    std::uint64_t TransitionRevision = 1;
};

struct EditorSimulationControlApi final {
    static constexpr TypeId TyeControlType = SimulationControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0x5b86514edc9a0f21ull;

    // One call per project simulation Epoch. A Paused single-step is consumed
    // atomically here; presentation and editor camera work are not gated.
    std::uint32_t (*ReadTickGate)(void*, SimulationTickGate*) noexcept = nullptr;
};

// Non-consuming observation and intents for process-external automation.
// This is separate from the v1 gate: only the simulation consumes that gate.
enum class SimulationIntent : std::uint32_t { Play, Pause, Stop, Step };

struct SimulationState final {
    std::uint32_t StructSize = sizeof(SimulationState);
    SimulationMode Mode = SimulationMode::Running;
    std::uint64_t TransitionRevision = 0;
    std::uint32_t StepPending = 0;
    std::uint32_t Selected = 0;
    std::uint32_t AuthoringBlocked = 0,Reserved = 0;
};

struct EditorSimulationStateApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.editor.simulation.state");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId(
        "tye.editor.simulation.state.v1;WorldLocal;NonConsumingState;read-only");

    std::uint32_t (*ReadState)(const void*, SimulationState*) noexcept = nullptr;
};

struct EditorSimulationRequestApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.editor.simulation.request");
    static constexpr std::uint32_t TyeInterfaceVersion = 2;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId(
        "tye.editor.simulation.request.v2;WorldLocal;NonConsumingState;SelectedWorld;ExpectedTransitionRevision;RejectPendingStep;explicit-authoring-block;pending-host-playback");

    std::uint32_t (*ReadState)(void*, SimulationState*) noexcept = nullptr;
    // Acceptance is an intent receipt, not simulation completion. A Step
    // requires Paused and rejects an already-pending Step rather than merging.
    std::uint32_t (*Request)(void*, SimulationIntent,
                            std::uint64_t expectedTransitionRevision) noexcept = nullptr;
};

}  // namespace tye::editor

#endif

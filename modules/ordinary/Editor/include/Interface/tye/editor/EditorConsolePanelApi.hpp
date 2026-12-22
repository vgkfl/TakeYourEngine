#ifndef TYE_EDITOR_CONSOLE_PANEL_API_HPP
#define TYE_EDITOR_CONSOLE_PANEL_API_HPP

#include <cstddef>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Severity.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::editor {

inline constexpr std::uint32_t MaxConsoleBatchEvents = 128;
inline constexpr std::uint32_t MaxConsoleRetainedEvents = 1024;
inline constexpr std::size_t MaxConsoleCodeBytes = 64;
inline constexpr std::size_t MaxConsoleMessageBytes = 384;

struct ConsolePanelText final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

struct ConsolePanelEventInput final {
    std::uint64_t Revision = 0;
    Severity Level = Severity::Info;
    WorldHandle World;
    ConsolePanelText Code;
    ConsolePanelText Message;
};

struct ConsolePanelRequest final {
    std::uint32_t StructSize = sizeof(ConsolePanelRequest);
    std::uint32_t MaximumEvents = MaxConsoleBatchEvents;
    std::uint64_t FromRevision = 1;
};

struct ConsolePanelBatchInput final {
    std::uint32_t StructSize = sizeof(ConsolePanelBatchInput);
    std::uint32_t EventCount = 0;
    const ConsolePanelEventInput* Events = nullptr;
    std::uint64_t FromRevision = 1;
    std::uint64_t OldestRevision = 1;
    std::uint64_t NextRevision = 1;
    std::uint64_t ContinuationRevision = 1;
    std::uint64_t DroppedCount = 0;
    std::uint64_t FailedEmitCount = 0;
    std::uint64_t BudgetRejectedCount = 0;
    std::uint32_t RevisionGap = 0;
    std::uint32_t HasMore = 0;
    std::uint32_t Complete = 1;
};

// Host reads from its bounded diagnostic reader and publishes borrowed text.
// Editor copies all events before Publish returns. The request cursor belongs
// to the Editor generation and advances only after a complete publication.
struct EditorConsolePanelApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.editor.console_panel");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.editor.console_panel.v1");

    std::uint32_t StructSize = sizeof(EditorConsolePanelApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*ReadRequest)(void*, ConsolePanelRequest*) noexcept = nullptr;
    std::uint32_t (*Publish)(void*, const ConsolePanelBatchInput*) noexcept = nullptr;
};

}  // namespace tye::editor

#endif

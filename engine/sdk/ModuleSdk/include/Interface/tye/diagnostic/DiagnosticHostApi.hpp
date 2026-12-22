#ifndef TYE_DIAGNOSTIC_DIAGNOSTIC_HOST_API_HPP
#define TYE_DIAGNOSTIC_DIAGNOSTIC_HOST_API_HPP

#include <cstddef>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Severity.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleError.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>

namespace tye::abi {

inline constexpr std::uint32_t DiagnosticHostApiVersion = 1;
inline constexpr std::size_t DiagnosticMaximumSubjects = 8;
inline constexpr std::size_t DiagnosticCodeNameCapacity = 64;
inline constexpr std::size_t DiagnosticMessageCapacity = 384;
inline constexpr TypeId WorldModuleBindingType =
    MakeTypeId("tye.binding.world_module");
inline constexpr std::uint64_t DiagnosticHostApiContractHash =
    MakeTypeId("tye.diagnostic.host_api.v1");

enum class DiagnosticSubjectKind : std::uint32_t {
    Module = 1,
    World = 2,
    Command = 3,
    Ticket = 4,
    Binding = 5,
};

struct DiagnosticStringView final {
    const char* Data = nullptr;
    std::uint32_t Size = 0;
    std::uint32_t Reserved = 0;
};

struct DiagnosticSubjectView final {
    std::uint32_t StructSize = 0;
    DiagnosticSubjectKind Kind = DiagnosticSubjectKind::Module;
    std::uint32_t Reserved0 = 0;
    std::uint32_t Reserved1 = 0;
    std::uint64_t Values[4]{};
};

struct ModuleDiagnosticEventView final {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved0 = 0;
    Severity Level = Severity::Info;
    std::uint8_t Reserved1 = 0;
    std::uint16_t Reserved2 = 0;
    TypeId Code = 0;
    DiagnosticStringView CodeName;
    DiagnosticStringView Message;
    const DiagnosticSubjectView* Subjects = nullptr;
    std::uint32_t SubjectCount = 0;
    std::uint32_t Reserved3 = 0;
};

using EmitDiagnosticFunction = std::uint32_t (*)(
    void* context,
    const ModuleDiagnosticEventView* event,
    ModuleError* outError) noexcept;

struct DiagnosticHostApi final {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    void* Context = nullptr;
    EmitDiagnosticFunction Emit = nullptr;
    std::uint64_t Reserved[4]{};
};

template <typename HandleType>
[[nodiscard]] constexpr std::uint64_t EncodeDiagnosticHandle(
    HandleType handle) noexcept {
    return handle.IsValid()
               ? (static_cast<std::uint64_t>(handle.Generation) << 32u) |
                     handle.Index
               : 0;
}

template <typename HandleType>
[[nodiscard]] constexpr HandleType DecodeDiagnosticHandle(
    std::uint64_t encoded) noexcept {
    if (encoded == 0) return {};
    return HandleType{
        static_cast<std::uint32_t>(encoded),
        static_cast<std::uint32_t>(encoded >> 32u),
    };
}

[[nodiscard]] constexpr DiagnosticSubjectView MakeModuleSubject(
    ModuleGenerationOwner owner) noexcept {
    DiagnosticSubjectView subject;
    subject.StructSize = sizeof(DiagnosticSubjectView);
    subject.Kind = DiagnosticSubjectKind::Module;
    subject.Values[0] = EncodeDiagnosticHandle(owner.Module);
    subject.Values[1] = owner.CodeGeneration;
    return subject;
}

[[nodiscard]] constexpr DiagnosticSubjectView MakeWorldSubject(
    WorldHandle world) noexcept {
    DiagnosticSubjectView subject;
    subject.StructSize = sizeof(DiagnosticSubjectView);
    subject.Kind = DiagnosticSubjectKind::World;
    subject.Values[0] = EncodeDiagnosticHandle(world);
    return subject;
}

[[nodiscard]] constexpr DiagnosticSubjectView MakeCommandSubject(
    ExecutionNodeId node) noexcept {
    DiagnosticSubjectView subject;
    subject.StructSize = sizeof(DiagnosticSubjectView);
    subject.Kind = DiagnosticSubjectKind::Command;
    subject.Values[0] = node.Origin.Host;
    subject.Values[1] =
        (static_cast<std::uint64_t>(node.Origin.Generation) << 32u) |
        node.Origin.Slot;
    subject.Values[2] = node.ExpansionIndex;
    return subject;
}

[[nodiscard]] constexpr DiagnosticSubjectView MakeTicketSubject(
    ModuleHandle module,
    std::uint64_t requestGeneration) noexcept {
    DiagnosticSubjectView subject;
    subject.StructSize = sizeof(DiagnosticSubjectView);
    subject.Kind = DiagnosticSubjectKind::Ticket;
    subject.Values[0] = EncodeDiagnosticHandle(module);
    subject.Values[1] = requestGeneration;
    return subject;
}

[[nodiscard]] constexpr DiagnosticSubjectView MakeWorldModuleBindingSubject(
    WorldHandle world,
    ModuleHandle module,
    std::uint64_t bindingRevision) noexcept {
    DiagnosticSubjectView subject;
    subject.StructSize = sizeof(DiagnosticSubjectView);
    subject.Kind = DiagnosticSubjectKind::Binding;
    subject.Values[0] = WorldModuleBindingType;
    subject.Values[1] = EncodeDiagnosticHandle(world);
    subject.Values[2] = EncodeDiagnosticHandle(module);
    subject.Values[3] = bindingRevision;
    return subject;
}

}  // namespace tye::abi

#endif  // TYE_DIAGNOSTIC_DIAGNOSTIC_HOST_API_HPP

#ifndef TYE_CORE_MODULE_DETAIL_MODULE_RECORD_HPP
#define TYE_CORE_MODULE_DETAIL_MODULE_RECORD_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleState.hpp>

namespace tye {

enum class CodeOwnerKind : std::uint8_t {
    RuntimeModule,
    Host,
    ProjectRuntime,
};

struct CodeGenerationLifetime final {
    std::atomic_size_t ExternalLeases = 0;
};

struct Module {
    std::string Name;
    CodeOwnerKind OwnerKind = CodeOwnerKind::RuntimeModule;
    ModuleState State = ModuleState::Active;
    std::uint64_t CodeGeneration = 1;
    std::optional<ModuleDescriptorSnapshot> Descriptor;
    std::shared_ptr<CodeGenerationLifetime> Lifetime;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_DETAIL_MODULE_RECORD_HPP

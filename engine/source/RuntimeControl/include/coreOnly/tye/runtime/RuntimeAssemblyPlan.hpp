#ifndef TYE_RUNTIME_BASE_RUNTIME_ASSEMBLY_PLAN_HPP
#define TYE_RUNTIME_BASE_RUNTIME_ASSEMBLY_PLAN_HPP

// Internal kernel contract. This header is never installed for modules.

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>
#include <WorldManager/include/coreOnly/tye/world/ValidationMode.hpp>

namespace tye {

struct ProjectPlan final {
    std::string ProjectId;
    std::string ProjectName;
    std::filesystem::path ProjectRoot;
    std::filesystem::path CacheRoot;
    std::vector<std::filesystem::path> InputDependencies;
};

struct RuntimeStoragePlan final {
    std::filesystem::path CacheRoot;
    std::filesystem::path ResourceCacheRoot;
    std::filesystem::path ModuleShadowRoot;
    std::filesystem::path RuntimeStateRoot;

    friend bool operator==(
        const RuntimeStoragePlan&,
        const RuntimeStoragePlan&) = default;
};

struct RuntimeModulePlan final {
    std::filesystem::path Manifest;
    bool Watch = false;
    std::shared_ptr<const void> ImmutableSourceLease;

    friend bool operator==(
        const RuntimeModulePlan&,
        const RuntimeModulePlan&) = default;
};

struct RuntimeCommandPortDependencyPlan final {
    std::string FirstModule;
    std::string FirstPort;
    std::string SecondModule;
    std::string SecondPort;
    std::string ActivationModule;

    friend bool operator==(
        const RuntimeCommandPortDependencyPlan&,
        const RuntimeCommandPortDependencyPlan&) = default;
};

struct RuntimeWorldPlan final {
    std::string Key;
    std::string Name;
    ValidationMode Validation = ValidationMode::Debug;
    std::vector<std::string> Install;
    std::vector<RuntimeCommandPortDependencyPlan> CommandPortDependencies;
    bool StartActive = false;
    std::vector<std::string> SelectedOptionalCommands;

    friend bool operator==(
        const RuntimeWorldPlan&,
        const RuntimeWorldPlan&) = default;
};

struct RuntimeAssemblyPlan final {
    RuntimeStoragePlan Storage;
    std::optional<ResourceManagerConfig> Resources;
    std::vector<RuntimeModulePlan> Modules;
    std::vector<std::string> StaticInstall;
    std::vector<RuntimeWorldPlan> Worlds;

    [[nodiscard]] static RuntimeAssemblyPlan CoreOnly() {
        return {};
    }

    friend bool operator==(
        const RuntimeAssemblyPlan&,
        const RuntimeAssemblyPlan&) = default;
};

struct ProjectOpenResult final {
    ProjectPlan Project;
    RuntimeAssemblyPlan Assembly;

    [[nodiscard]] static ProjectOpenResult CoreOnly() {
        return {};
    }
};

}  // namespace tye

#endif  // TYE_RUNTIME_BASE_RUNTIME_ASSEMBLY_PLAN_HPP

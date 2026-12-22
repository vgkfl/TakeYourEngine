#pragma once

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include "../ProjectJson.hpp"
#include <ProjectManager/include/Support/tye/project/ProjectLayout.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <set>

// Private package format helpers shared by the package service and the project
// plan reader. The latter supplies its original candidate input observer.
namespace tye::package::format {
using namespace tye::project::json;
using InputTracker = std::function<void(const std::filesystem::path&)>;

inline bool ResolveExisting(
    const std::filesystem::path& root,
    std::string_view logicalPath,
    std::filesystem::path& output,
    tye::abi::ModuleError* error,
    std::string_view code) {
    auto resolved = tye::project::ResolveExistingPathWithinRoot(
        root, logicalPath);
    if (!resolved) {
        tye::abi::SetModuleError(error, code, resolved.GetError().Message());
        return false;
    }
    output = std::move(resolved).Value();
    return true;
}

inline bool ResolveCreatable(
    const std::filesystem::path& root,
    std::string_view logicalPath,
    std::filesystem::path& output,
    tye::abi::ModuleError* error,
    std::string_view code) {
    auto resolved = tye::project::ResolveCreatablePathWithinRoot(
        root, logicalPath);
    if (!resolved) {
        tye::abi::SetModuleError(error, code, resolved.GetError().Message());
        return false;
    }
    output = std::move(resolved).Value();
    return true;
}


inline bool ResolvePlanInput(const std::filesystem::path& root,
    std::string_view logicalPath, std::filesystem::path& output,
    tye::abi::ModuleError* error, std::string_view code,
    const InputTracker& trackInput) {
    if (!ResolveExisting(root, logicalPath, output, error, code)) {
        if (trackInput) {
            auto missing = tye::project::ResolveCreatablePathWithinRoot(root, logicalPath);
            if (missing) trackInput(missing.Value());
        }
        return false;
    }
    if (trackInput) trackInput(output);
    return true;
}

struct PluginRequirement final {
    std::string ModuleId;
    std::string Version;
    bool Static = false;
};

struct PluginPackage final {
    std::string Id;
    std::string Version;
    std::string Manifest;
    std::filesystem::path ManifestPath;
    std::vector<PluginRequirement> Requirements;
    std::map<std::string, std::string> Dependencies;
    std::string SourceRoot;
    Json::Object ProjectConfiguration;
};

inline bool IsSharedPackage(std::string_view manifest) noexcept {
    return manifest.starts_with("shared:");
}

inline bool ValidPluginId(std::string_view id) noexcept {
    const auto asciiAlnum = [](unsigned char character) noexcept {
        return (character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9');
    };
    if (id.empty() || id.size() > 128 ||
        !asciiAlnum(static_cast<unsigned char>(id.front()))) return false;
    return std::all_of(id.begin(), id.end(), [&](unsigned char character) {
        return asciiAlnum(character) || character == '.' ||
               character == '_' || character == '-';
    });
}

inline bool ParsePluginPackage(const Json::Object& descriptor,
                        PluginPackage& package,
                        tye::abi::ModuleError* error) {
    const auto* requirementsValue = Find(descriptor, "requiredModules");
    const auto* requirements = requirementsValue == nullptr ? nullptr
        : requirementsValue->AsArray();
    const bool contentPackage = Schema(descriptor, 2.0);
    if ((!Schema(descriptor, 1.0) && !contentPackage) ||
        !(contentPackage
            ? Only(descriptor, {"schemaVersion", "id", "version", "requiredModules", "requiredPackages", "sourceRoot", "projectConfiguration"})
            : Only(descriptor, {"schemaVersion", "id", "version", "requiredModules"})) ||
        !RequiredString(descriptor, "id", package.Id) ||
        !ValidPluginId(package.Id) ||
        !RequiredString(descriptor, "version", package.Version) ||
        requirements == nullptr) {
        tye::abi::SetModuleError(error, "project.plugin_manifest_invalid",
            "A package needs schema 1/2, a path-safe id, version and requiredModules array.");
        return false;
    }
    if (contentPackage) {
        const auto* configuration = Find(descriptor, "projectConfiguration");
        if (!RequiredString(descriptor, "sourceRoot", package.SourceRoot) ||
            !tye::project::ValidateLogicalPath(package.SourceRoot) ||
            !configuration || !configuration->AsObject()) {
            tye::abi::SetModuleError(error, "project.plugin_content_invalid",
                "A schema 2 package needs a relative sourceRoot and original projectConfiguration object.");
            return false;
        }
        package.ProjectConfiguration = *configuration->AsObject();
        if (const auto* value = Find(descriptor, "requiredPackages")) {
            const auto* dependencies = value->AsArray();
            if (!dependencies || dependencies->size() > 128) {
                tye::abi::SetModuleError(error, "project.package_dependencies_invalid", "requiredPackages must be a bounded array.");
                return false;
            }
            for (const auto& value : *dependencies) {
                const auto* dependency = value.AsObject();
                std::string id, version;
                if (!dependency || !Only(*dependency, {"id", "version"}) ||
                    !RequiredString(*dependency, "id", id) || !ValidPluginId(id) ||
                    !RequiredString(*dependency, "version", version) ||
                    !package.Dependencies.emplace(id, version).second) {
                    tye::abi::SetModuleError(error, "project.package_dependencies_invalid", "Package dependencies require unique ids and exact versions.");
                    return false;
                }
            }
        }
    }
    std::unordered_set<std::string> uniqueRequirements;
    for (const auto& requirementValue : *requirements) {
        const auto* requirement = requirementValue.AsObject();
        std::string moduleId, requiredVersion, scope;
        if (requirement == nullptr ||
            !Only(*requirement, {"id", "version", "scope"}) ||
            !RequiredString(*requirement, "id", moduleId) ||
            !RequiredString(*requirement, "version", requiredVersion) ||
            !RequiredString(*requirement, "scope", scope) ||
            (scope != "static" && scope != "world") ||
            !uniqueRequirements.insert(scope + ":" + moduleId).second) {
            tye::abi::SetModuleError(error, "project.plugin_requirement_invalid",
                "Plugin module requirements need unique id, exact version and scope.");
            return false;
        }
        package.Requirements.push_back({moduleId, requiredVersion,
                                        scope == "static"});
    }
    return true;
}

struct PackageSelection final {
    std::string Id;
    std::set<std::string> Worlds;
};

// One dependency closure for validation and source discovery. Dependencies
// inherit each root's selected Worlds; shared dependencies are emitted once.
inline bool ResolveSelections(const Json::Object& profile,
    const std::unordered_map<std::string, PluginPackage>& packages,
    std::vector<PackageSelection>& output, tye::abi::ModuleError* error) {
    const auto reject = [&](std::string_view code, std::string_view message) {
        tye::abi::SetModuleError(error, code, message); return false;
    };
    const auto* enabledValue = Find(profile, "enabledPlugins");
    const auto* enabled = enabledValue ? enabledValue->AsArray() : nullptr;
    const auto* worldsValue = Find(profile, "worlds");
    const auto* worlds = worldsValue ? worldsValue->AsArray() : nullptr;
    if (!enabled || !worlds || enabled->size() > 1024 || packages.size() > 1024)
        return reject("project.plugin_selection_invalid", "Package selection requires bounded package and World lists.");
    std::set<std::string> worldKeys, explicitIds;
    for (const auto& value : *worlds) {
        std::string key;
        if (!value.AsObject() || !RequiredString(*value.AsObject(), "key", key) || !worldKeys.insert(key).second)
            return reject("project.plugin_world_invalid", "Package selection needs unique World keys.");
    }
    std::vector<PackageSelection> candidate;
    std::map<std::string, std::size_t> positions;
    std::set<std::string> visiting;
    std::function<bool(const std::string&, const std::set<std::string>&)> visit;
    visit = [&](const std::string& id, const std::set<std::string>& keys) {
        const auto found = packages.find(id);
        if (found == packages.end()) return reject("project.package_dependency_unavailable", "A selected package or dependency is not installed.");
        if (const auto old = positions.find(id); old != positions.end() &&
            std::includes(candidate[old->second].Worlds.begin(), candidate[old->second].Worlds.end(), keys.begin(), keys.end())) return true;
        if (visiting.size() >= 128) return reject("project.package_dependency_depth", "Package dependency depth exceeds 128.");
        if (!visiting.insert(id).second) return reject("project.package_dependency_cycle", "Package dependencies contain a cycle.");
        for (const auto& [dependency, version] : found->second.Dependencies) {
            const auto target = packages.find(dependency);
            if (target == packages.end() || target->second.Version != version)
                return reject("project.package_dependency_unavailable", "A package dependency is unavailable at its exact required version.");
            if (!visit(dependency, keys)) return false;
        }
        visiting.erase(id);
        auto [position, added] = positions.emplace(id, candidate.size());
        if (added) candidate.push_back({id, keys});
        else candidate[position->second].Worlds.insert(keys.begin(), keys.end());
        return true;
    };
    for (const auto& value : *enabled) {
        const auto* entry = value.AsObject(); std::string id;
        const auto* selected = entry ? Find(*entry, "worlds") : nullptr;
        const auto* selectedWorlds = selected ? selected->AsArray() : nullptr;
        if (!entry || !Only(*entry, {"id", "worlds"}) || !RequiredString(*entry, "id", id) ||
            !selectedWorlds || !explicitIds.insert(id).second || !packages.contains(id))
            return reject("project.plugin_selection_invalid", "An enabled package requires a unique installed id and World list.");
        std::set<std::string> keys;
        for (const auto& world : *selectedWorlds) {
            const auto* key = world.AsString();
            if (!key || !worldKeys.contains(*key) || !keys.insert(*key).second)
                return reject("project.plugin_world_invalid", "A package selects an unknown or repeated World.");
        }
        if (!visit(id, keys)) return false;
    }
    output = std::move(candidate);
    return true;
}

inline bool ResolvePluginCatalogPath(const std::filesystem::path& root,
                              std::filesystem::path& output,
                              tye::abi::ModuleError* error) {
    std::error_code ioError;
    const bool exists = std::filesystem::exists(
        root / tye::project::layout::PackageCatalog, ioError);
    if (ioError) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
            "The installed plugin catalog could not be inspected.");
        return false;
    }
    if (std::filesystem::exists(root/"Plugins/installed.json")) {
        tye::abi::SetModuleError(error,exists?"project.package_layout_conflict":"project.package_layout_migration_required",
            exists?"Both package catalogs exist; resolve the layout conflict before package management.":"Migrate the legacy Plugins catalog explicitly before using package management.");return false;
    }
    if (exists) return ResolveExisting(root, tye::project::layout::PackageCatalog, output,
                                       error, "project.plugin_catalog_path_invalid");
    return ResolveCreatable(root, tye::project::layout::PackageCatalog, output,
                            error, "project.plugin_catalog_path_invalid");
}

inline bool ReadCatalog(
    const std::filesystem::path& root, bool allowMissing,
    Json::Object& catalog,
    std::unordered_map<std::string, PluginPackage>& packages,
    tye::abi::ModuleError* error,
    const InputTracker& trackInput = {},
    const std::filesystem::path& releaseModules = {}) {
    std::filesystem::path catalogPath;
    if (allowMissing) {
        if (!ResolvePluginCatalogPath(root, catalogPath, error)) return false;
        std::error_code existsError;
        if (!std::filesystem::exists(catalogPath, existsError) && !existsError) {
            catalog.emplace("schemaVersion", Json(Json::Number{2.0, "2"}));
            catalog.emplace("plugins", Json(Json::Array{}));
            return true;
        }
        if (existsError) {
            tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
                "The installed plugin catalog could not be inspected.");
            return false;
        }
    } else if (!ResolvePlanInput(root, tye::project::layout::PackageCatalog, catalogPath,
                                error, "project.plugin_catalog_missing",
                                trackInput)) {
        return false;
    }
    std::string failure, code;
    if (!LoadObject(catalogPath, catalog, failure, code) ||
        !Schema(catalog, 2.0) || !Only(catalog, {"schemaVersion", "plugins"})) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
            failure.empty() ? "The installed plugin catalog is invalid." : failure);
        return false;
    }
    const auto* installedValue = Find(catalog, "plugins");
    const auto* installed = installedValue == nullptr ? nullptr
        : installedValue->AsArray();
    if (installed == nullptr) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
            "The installed plugin catalog requires a plugins array.");
        return false;
    }
    const auto pluginRoot = root / tye::project::layout::Packages;
    for (const auto& installedValue : *installed) {
        const auto* item = installedValue.AsObject();
        std::string manifest;
        if (item == nullptr || !Only(*item, {"manifest", "descriptor"}) ||
            !RequiredString(*item, "manifest", manifest)) {
            tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
                "An installed plugin requires one manifest path.");
            return false;
        }
        std::filesystem::path manifestPath;
        Json::Object descriptor;
        const auto* saved = Find(*item, "descriptor");
        if (IsSharedPackage(manifest)) {
            const auto logical = std::string_view(manifest).substr(7);
            const auto relative = std::filesystem::path(logical);
            if (!tye::project::ValidateLogicalPath(logical) || *relative.begin() != "Packages" ||
                relative.filename() != "plugin.json" ||
                std::distance(relative.begin(), relative.end()) != 3 ||
                !saved || !saved->AsObject()) {
                tye::abi::SetModuleError(error, "project.shared_package_invalid",
                    "A shared entry needs one published package directory and its descriptor.");
                return false;
            }
            descriptor = *saved->AsObject();
            if (!releaseModules.empty()) {
                if (!ResolvePlanInput(releaseModules, logical, manifestPath, error,
                        "project.shared_package_unavailable", trackInput)) return false;
                Json::Object published;
                std::string expected, observed;
                failure.clear();
                code.clear();
                if (!LoadObject(manifestPath, published, failure, code)) {
                    tye::abi::SetModuleError(error, "project.shared_package_invalid", failure);
                    return false;
                }
                AppendJson(expected, Json(descriptor));
                AppendJson(observed, Json(published));
                if (expected != observed) {
                    tye::abi::SetModuleError(error, "project.shared_package_version_changed",
                        "The Hub release has a different package descriptor. Reconnect the project to the required package version.");
                    return false;
                }
            }
        } else {
            if (saved || !ResolvePlanInput(pluginRoot, manifest, manifestPath,
                    error, "project.plugin_manifest_path_invalid", trackInput)) return false;
            failure.clear();
            code.clear();
            if (!LoadObject(manifestPath, descriptor, failure, code)) {
                tye::abi::SetModuleError(error, "project.plugin_manifest_invalid",
                    failure.empty() ? "A plugin manifest is invalid." : failure);
                return false;
            }
        }
        PluginPackage package;
        if (!ParsePluginPackage(descriptor, package, error) ||
            packages.contains(package.Id)) {
            if (error != nullptr && error->Code[0] == '\0')
                tye::abi::SetModuleError(error, "project.plugin_manifest_invalid",
                    "Installed plugins need unique ids.");
            return false;
        }
        package.Manifest = manifest;
        package.ManifestPath = std::move(manifestPath);
        packages.emplace(package.Id, std::move(package));
    }
    return true;
}


} // namespace tye::package::format

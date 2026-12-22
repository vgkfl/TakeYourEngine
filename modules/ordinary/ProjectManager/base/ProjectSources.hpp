#pragma once

#include "package/PackageCatalog.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace tye::project::sources {
using namespace tye::project::json;

inline Json Collect(const std::filesystem::path& root, const Json::Object& project,
                    const Json::Object& profile, const std::filesystem::path& releaseModules = {}) {
    const auto fail = [](std::string_view message) { throw std::runtime_error(std::string(message)); };
    Json::Array owners, files, rules;
    std::set<std::string> paths;
    std::size_t entries = 0;
    const auto append = [&](std::string_view id, const std::filesystem::path& ownerRoot,
                            std::string_view source, const Json::Object& configuration,
                            bool optional) {
        auto resolved = tye::project::ResolveExistingPathWithinRoot(ownerRoot, source);
        if (!resolved) {
            if (optional && !std::filesystem::exists(ownerRoot / source)) return;
            fail("A selected source root is missing or escapes its owner.");
        }
        if (!std::filesystem::is_directory(resolved.Value())) fail("sourceRoot must be a directory.");
        Json::Object owner{{"id", Json(std::string(id))}, {"root", Json(ownerRoot.string())},
            {"sourceRoot", Json(resolved.Value().string())}, {"projectConfiguration", Json(configuration)}};
        owners.emplace_back(std::move(owner));
        std::vector<std::filesystem::path> selected;
        for (std::filesystem::recursive_directory_iterator it(resolved.Value()), end; it != end; ++it) {
            if (++entries > 32768) fail("Project discovery source entry capacity exceeded.");
            const auto status = it->symlink_status();
            if (std::filesystem::is_symlink(status)) fail("Discovery source trees cannot contain symlinks.");
            const auto name = it->path().filename().string();
            if (std::filesystem::is_directory(status)) {
                if (name == "Packages" || name == "Plugins" || name == "Engine" || name == "__pycache__" || name.starts_with('.'))
                    it.disable_recursion_pending();
                continue;
            }
            if (!std::filesystem::is_regular_file(status)) fail("Unsupported discovery source entry.");
            if (!name.starts_with('.')) selected.push_back(it->path());
        }
        std::sort(selected.begin(), selected.end());
        for (const auto& path : selected) {
            const auto text = path.string();
            if (!paths.insert(text).second) fail("Selected package source trees overlap.");
            if (text.find_first_of(";\n\r") != std::string::npos) fail("Source paths contain unsupported build delimiters.");
            std::string scope = "runtime";
            for (const auto& part : path.lexically_relative(resolved.Value()).parent_path()) {
                if (part == "Editor") scope = "editor";
                if (part == "Tests" || part == "Test") { scope = "test"; break; }
            }
            const auto extension = path.extension().string();
            const std::string kind = text.ends_with(".tyerule.json") ? "rule" :
                (extension == ".h" || extension == ".hpp" ? "header" :
                (extension == ".c" || extension == ".cc" || extension == ".cpp" || extension == ".cxx" ||
                 extension == ".m" || extension == ".mm" ? "source" : "support"));
            files.emplace_back(Json::Object{{"owner", Json(std::string(id))}, {"path", Json(text)},
                {"scope", Json(scope)}, {"kind", Json(kind)}});
            if (kind == "rule") rules.emplace_back(text);
        }
    };
    std::string projectId, source = "Source";
    if (!RequiredString(project, "id", projectId) || !OptionalString(project, "sourceRoot", source))
        fail("Project discovery requires an id and valid sourceRoot.");
    append(projectId, root, source, project, Find(project, "sourceRoot") == nullptr);
    if (const auto* enabledValue = Find(profile, "enabledPlugins")) {
        const auto* enabled = enabledValue->AsArray();
        if (!enabled) fail("enabledPlugins must be an array.");
        if (!enabled->empty()) {
            Json::Object catalog;
            std::unordered_map<std::string, tye::package::format::PluginPackage> packages;
            tye::abi::ModuleError error{};
            if (!tye::package::format::ReadCatalog(root, false, catalog, packages, &error, {}, releaseModules))
                fail(error.Message);
            std::vector<tye::package::format::PackageSelection> selections;
            if (!tye::package::format::ResolveSelections(profile, packages, selections, &error)) fail(error.Message);
            for (const auto& selection : selections) {
                const auto& id = selection.Id;
                const auto& package = packages.at(id);
                if (package.SourceRoot.empty()) continue;
                if (package.ManifestPath.empty()) fail("Shared source discovery requires the Hub release.");
                append(id, package.ManifestPath.parent_path(), package.SourceRoot, package.ProjectConfiguration, false);
            }
        }
    }
    Json::Object result{{"schemaVersion", Json(Json::Number{1, "1"})},
        {"projectRoot", Json(root.string())}, {"owners", Json(std::move(owners))},
        {"files", Json(std::move(files))}, {"rules", Json(std::move(rules))}};
    if (!releaseModules.empty()) result.emplace("sharedModules", Json(releaseModules.string()));
    if(const auto* value=Find(profile,"discovery")) {
        const auto* logical=value->AsString();if(!logical)fail("discovery must be a project-relative path");
        auto output=std::filesystem::exists(root/ *logical)
            ?tye::project::ResolveExistingPathWithinRoot(root,*logical)
            :tye::project::ResolveCreatablePathWithinRoot(root,*logical);
        if(!output)fail(output.GetError().Message());
        result.emplace("discoveryOutput",Json(output.Value().parent_path().string()));
    }
    return Json(std::move(result));
}
} // namespace tye::project::sources

#pragma once

#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::service {

struct WorldBuildPolicy final {
    bool OnFocus = true;
    bool Reload = true;
    bool ReloadWhilePlaying = false;
};

struct ProjectWorldBuild final {
    std::string Description;
    std::string Module;
    std::filesystem::path PublishedLibrary;
    std::filesystem::path SourceRoot;
    std::filesystem::path ProjectRoot;
    bool UsesCMake = false;
    std::map<std::string, WorldBuildPolicy, std::less<>> Worlds;

    WorldBuildPolicy Policy(std::string_view world) const {
        const auto found = Worlds.find(world);
        return found == Worlds.end() ? WorldBuildPolicy{} : found->second;
    }

    static Result<std::optional<ProjectWorldBuild>> Read(const std::filesystem::path& root) {
        using Output = Result<std::optional<ProjectWorldBuild>>;
        using namespace tye::json;
        const auto invalid = [] {
            return Output::Failure("project.world_build_config_invalid",
                "Check .tye/Settings/WorldBuild.json and its project-local build description.");
        };
        const auto path = root / ".tye/Settings/WorldBuild.json";
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error) return Output::Success(std::nullopt);
        if (error || !project::ValidateExistingPathWithinRoot(root, path)) return invalid();
        Json::Object config;
        std::string detail, code;
        ProjectWorldBuild result;
        std::string sources;
        if (!LoadObject(path, config, detail, code) || !Schema(config, 1) ||
            !Only(config, {"schemaVersion", "description", "module", "sourceRoot", "worlds"}) ||
            !RequiredString(config, "description", result.Description) ||
            !RequiredString(config, "module", result.Module) ||
            !RequiredString(config, "sourceRoot", sources) ||
            !project::ValidateLogicalPath(result.Description) ||
            !project::ValidateLogicalPath(sources)) return invalid();
        auto sourceRoot = project::ValidateExistingPathWithinRoot(root, root / sources);
        auto build = project::ValidateExistingPathWithinRoot(root, root / result.Description);
        if (!sourceRoot || !build || !std::filesystem::is_directory(sourceRoot.Value(), error) || error)
            return invalid();
        result.SourceRoot = std::move(sourceRoot).Value();
        result.ProjectRoot = root;
        Json::Object buildDescription;
        std::string published;
        if (!LoadObject(build.Value(), buildDescription, detail, code) ||
            !RequiredString(buildDescription, "publishTo", published) ||
            !project::ValidateLogicalPath(published)) return invalid();
        const auto* target = Find(buildDescription, "target");
        result.UsesCMake = target && target->AsString() && *target->AsString() == "cmake_library";
        auto library = project::ValidateExistingPathWithinRoot(root, root / published);
        if (!library) return invalid();
        result.PublishedLibrary = std::move(library).Value();
        if (const auto* field = Find(config, "worlds")) {
            const auto* worlds = field->AsObject();
            if (!worlds) return invalid();
            for (const auto& [key, value] : *worlds) {
                const auto* object = value.AsObject();
                if (key.empty() || !object || !Only(*object, {"onFocus", "reload", "reloadWhen"}))
                    return invalid();
                WorldBuildPolicy policy;
                for (const auto& [name, setting] : *object) {
                    if (name == "reloadWhen") {
                        const auto* value = setting.AsString();
                        if (!value || (*value != "stopped" && *value != "immediate")) return invalid();
                        policy.ReloadWhilePlaying = *value == "immediate";
                        continue;
                    }
                    const auto* boolean = setting.AsBool();
                    if (!boolean) return invalid();
                    if (name == "onFocus") policy.OnFocus = *boolean;
                    if (name == "reload") policy.Reload = *boolean;
                }
                result.Worlds.emplace(key, policy);
            }
        }
        return Output::Success(std::move(result));
    }
};

struct WorldBuildInputs final {
    std::uint64_t Digest = 14695981039346656037ull;
    bool NewerThanLibrary = false;
};

// The project publishes one library shared by its author Worlds. Only the
// initial observation and successful publications establish a baseline.
struct WorldBuildHistory final {
    enum class Action { Skip, Build, Adopt };
    std::filesystem::path Library;
    std::filesystem::file_time_type LibraryTime{};
    std::uint64_t Digest = 0;
    bool Published = false;

    Action OnFocus(const std::filesystem::path& library,
                   std::filesystem::file_time_type stamp, WorldBuildInputs inputs) {
        if (Library != library) {
            if (inputs.NewerThanLibrary) return Action::Build;
            *this = {library, stamp, inputs.Digest, false};
            return Action::Skip;
        }
        if (Digest != inputs.Digest || LibraryTime != stamp) return Action::Build;
        return Published ? Action::Adopt : Action::Skip;
    }
};

// Called on a World focus or command, never by the artifact watcher.
inline Result<WorldBuildInputs> ObserveWorldBuildInputs(const ProjectWorldBuild& config) {
    namespace fs = std::filesystem;
    const auto failure = [] {
        return Result<WorldBuildInputs>::Failure("project.world_build_inputs_unavailable",
            "Could not read the project's build inputs. Focus the World again or run build.");
    };
    std::error_code error;
    const auto libraryTime = fs::last_write_time(config.PublishedLibrary, error);
    if (error) return failure();
    std::vector<fs::path> files;
    constexpr std::size_t maxEntries = 65536;
    std::size_t entries = 0;
    auto description = project::ValidateExistingPathWithinRoot(
        config.ProjectRoot, config.ProjectRoot / config.Description);
    if (!description || !fs::is_regular_file(description.Value(), error) || error) return failure();
    files.push_back(description.Value());
    const auto scan = [&](const fs::path& directory, bool cmakeOnly) {
        for (fs::recursive_directory_iterator item(directory, error), end;
                !error && item != end; item.increment(error)) {
            if (++entries > maxEntries) return false;
            const auto status = item->symlink_status(error);
            if (error) return false;
            if (fs::is_directory(status) && item->path().filename().string().starts_with(".")) {
                item.disable_recursion_pending();
                continue;
            }
            if (!fs::is_regular_file(status)) continue;
            const auto ext = item->path().extension();
            if (ext == ".cmake" || item->path().filename() == "CMakeLists.txt" ||
                (!cmakeOnly && (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".hpp" ||
                    ext == ".h" || ext == ".c" || ext == ".mm" || ext == ".inl" || ext == ".inc")))
                files.push_back(item->path());
        }
        return !error;
    };
    if (!scan(config.SourceRoot, false)) return failure();
    // Project CMake inputs normally live beside Source. Avoid walking the
    // build tree, whose generated files change on each compilation.
    if (config.UsesCMake) {
        for (const auto* name : {"CMakeLists.txt", "cmake"}) {
            const auto path = config.ProjectRoot / name;
            if (!fs::exists(path, error) && !error) continue;
            auto input = project::ValidateExistingPathWithinRoot(config.ProjectRoot, path);
            if (error || !input) return failure();
            if (path.filename() == "cmake") {
                if (!scan(input.Value(), true)) return failure();
            } else {
                if (!fs::is_regular_file(input.Value(), error) || error) return failure();
                files.push_back(input.Value());
            }
        }
    }
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    WorldBuildInputs result;
    const auto mix = [&](std::string_view bytes) {
        for (unsigned char byte : bytes) result.Digest = (result.Digest ^ byte) * 1099511628211ull;
    };
    std::array<char, 8192> buffer{};
    std::size_t scanned = 0;
    for (const auto& file : files) {
        const auto modified = fs::last_write_time(file, error);
        if (error) return failure();
        result.NewerThanLibrary |= modified > libraryTime;
        mix(file.lexically_relative(config.ProjectRoot).generic_string());
        mix({"\0", 1});
        std::ifstream input(file, std::ios::binary);
        if (!input) return failure();
        while (input) {
            input.read(buffer.data(), buffer.size());
            const auto count = static_cast<std::size_t>(input.gcount());
            if (count > 128 * 1024 * 1024 - scanned) return failure();
            scanned += count;
            mix({buffer.data(), count});
        }
        if (input.bad() || !input.eof() || fs::last_write_time(file, error) != modified || error)
            return failure();
        mix({"\0", 1});
    }
    return Result<WorldBuildInputs>::Success(result);
}

}  // namespace tye::service

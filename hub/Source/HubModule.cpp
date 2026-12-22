#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectLaunchIntentApi.hpp>
#include <ProjectManager/include/Interface/tye/package/PackageManagerApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#include "HubProjectData.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <cctype>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <optional>
#include <stdio.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {
using namespace tye;
namespace fs = std::filesystem;
namespace launch = tye::project::abi;
namespace layout = tye::project::layout;

void HubModuleAnchor() {}

fs::path HubProjectRootFromImage(const fs::path& image) {
    auto directory = fs::canonical(image).parent_path();
    for (;;) {
        std::error_code error;
        if (fs::is_regular_file(directory / layout::Manifest, error))
            return directory;
        if (directory == directory.root_path()) break;
        directory = directory.parent_path();
    }
    throw std::runtime_error("Hub cannot locate its project workspace.");
}

fs::path HubProjectRoot() {
    Dl_info image{};
    if (dladdr(reinterpret_cast<const void*>(&HubModuleAnchor), &image) == 0 ||
        image.dli_fname == nullptr)
        throw std::runtime_error("Hub cannot locate its project workspace.");
    return HubProjectRootFromImage(image.dli_fname);
}

struct ProjectTarget final {
    std::string Root;
    std::string Id;
    bool operator==(const ProjectTarget&) const = default;
};

struct ProjectEntry final {
    std::string Id;
    std::string Name;
    std::string Root;
    std::string RuntimeConfiguration;
    std::string Preview;
    bool Available = false;
    bool IsTemplate = false;
    ProjectTarget Target() const { return {Root, Id}; }
};

// The copied widget contract has a byte limit. Only display strings are
// shortened; filesystem paths and operation targets keep their original value.
std::string DisplayText(std::string_view text) {
    if (text.size() <= editor::MaxTextBytes) return std::string(text);
    std::size_t end = editor::MaxTextBytes - 3;
    while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    return std::string(text.substr(0, end)) + "...";
}

std::string_view PreviewPath(std::string_view path) noexcept {
    return path.size() <= editor::MaxTextBytes ? path : std::string_view{};
}

bool FitsLaunchPath(std::string_view path) noexcept {
    return !path.empty() && path.size() < launch::MaxProjectLaunchPathBytes;
}

bool MatchesProject(const ProjectEntry& project, std::string_view query) {
    const auto contains = [query](std::string_view value) {
        return std::search(value.begin(), value.end(), query.begin(), query.end(),
            [](unsigned char left, unsigned char right) {
                return std::tolower(left) == std::tolower(right);
            }) != value.end();
    };
    return !project.IsTemplate && (query.empty() || contains(project.Name) ||
        contains(project.Id) || contains(project.Root));
}

struct ModuleOption final {
    hub::ModuleMetadata Metadata;
    fs::path ArtifactRoot;
    std::string Category;
    bool Available = false;
    bool Selected = false;
    bool Automatic = false;
};

enum class CreateScreen { Projects, Templates, Custom };

bool PathOccupied(const fs::path& path, std::error_code& error) {
    const auto status = fs::symlink_status(path, error);
    if (error == std::errc::no_such_file_or_directory) error.clear();
    return fs::exists(status);
}

void PublishNoReplace(const fs::path& source, const fs::path& target) {
    if (renameatx_np(AT_FDCWD, source.c_str(), AT_FDCWD,
                     target.c_str(), RENAME_EXCL) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "Could not publish " + target.string());
}

bool GeneratedTemplateEntry(const fs::path& relative) {
    const auto filename = relative.filename().string();
    if (filename.ends_with(".tyescript.lock") || filename.starts_with(".tye-script-"))
        return true;
    static constexpr std::array generatedAnywhere{
        ".git", ".cache", ".pytest_cache", "__pycache__",
        "node_modules", "DerivedData", "CMakeFiles", "CMakeCache.txt",
        "compile_commands.json", ".DS_Store", ".Scripts.create.lock"};
    if (std::find(generatedAnywhere.begin(), generatedAnywhere.end(),
                  filename) != generatedAnywhere.end()) return true;
    if (relative == "Source/Engine/Data" || relative == ".tye/last-preview.png")
        return true;
    if (relative.parent_path() == ".tye") {
        static constexpr std::array generatedState{
            "Index", "Cache", "Build", "Logs", "User", "ModuleShadow",
            "ModuleShadow.immutable", "Resources", "build-candidates"};
        return std::find(generatedState.begin(), generatedState.end(), filename) != generatedState.end();
    }
    if (relative.has_parent_path()) return false;
    static constexpr std::array generatedRoot{
        ".tye_hot_reload", ".build", ".project-build", ".editor", "Modules", "dist", "out"};
    return std::find(generatedRoot.begin(), generatedRoot.end(), filename) !=
               generatedRoot.end() || filename == "build" ||
           filename.starts_with("build-");
}

bool CopyTemplateTree(const fs::path& source, const fs::path& target,
                      std::string& error) {
    std::error_code failure;
    for (fs::recursive_directory_iterator item(source, failure), end;
         !failure && item != end; item.increment(failure)) {
        const auto relative = item->path().lexically_relative(source);
        if (GeneratedTemplateEntry(relative)) {
            if (item->is_directory(failure)) item.disable_recursion_pending();
            continue;
        }
        if (item->is_symlink(failure)) {
            error = "Template contains a symbolic link: " + relative.string();
            return false;
        }
        const auto destination = target / relative;
        if (item->is_directory(failure)) fs::create_directory(destination, failure);
        else if (item->is_regular_file(failure))
            fs::copy_file(item->path(), destination, fs::copy_options::none, failure);
        else {
            error = "Template contains an unsupported file: " + relative.string();
            return false;
        }
        if (failure) break;
    }
    if (failure) error = "Template copy failed: " + failure.message();
    return !failure;
}

std::string ProjectSlug(std::string_view name) {
    std::string slug;
    bool hasNonAscii = false;
    for (unsigned char character : name) {
        if (character >= 128) hasNonAscii = true;
        else if (std::isalnum(character))
            slug.push_back(static_cast<char>(std::tolower(character)));
        else if ((character == ' ' || character == '-' || character == '_') &&
                 !slug.empty() && slug.back() != '-') slug.push_back('-');
    }
    while (!slug.empty() && slug.back() == '-') slug.pop_back();
    if (slug.empty() || hasNonAscii) {
        std::uint64_t hash = 14695981039346656037ull;
        for (unsigned char byte : name) {
            hash ^= byte;
            hash *= 1099511628211ull;
        }
        constexpr char digits[] = "0123456789abcdef";
        slug = "u-";
        for (int shift = 60; shift >= 0; shift -= 4)
            slug.push_back(digits[(hash >> shift) & 15]);
    }
    return slug;
}

bool ProjectIdInUse(const fs::path& parent, std::string_view id) {
    std::error_code error;
    for (fs::directory_iterator item(parent, error), end;
         !error && item != end; item.increment(error)) {
        std::error_code entryError;
        if (item->is_symlink(entryError) || entryError ||
            !item->is_directory(entryError) || entryError) continue;
        hub::ProjectMetadata metadata;
        if (hub::ReadProjectMetadata(item->path() / layout::Manifest, metadata) &&
            metadata.Id == id) return true;
    }
    return !!error;
}

bool ValidProjectName(std::string_view name) noexcept {
    if (name.empty() || name.size() > 80 || name == "." || name == ".." ||
        name.front() == '.' || name.front() == ' ' ||
        name.back() == ' ' || name.back() == '.' ||
        name.find('/') != std::string_view::npos ||
        name.find('\\') != std::string_view::npos) return false;
    return std::none_of(name.begin(), name.end(), [](unsigned char byte) {
        return byte < 32 || byte == 127;
    });
}

// Bundled checkouts have the engine at the workspace root. Older
// Older workspaces may place the engine beside the Hub.
fs::path EngineRoot(const fs::path& hubRoot) {
    const auto workspace = hubRoot.parent_path();
    std::error_code error;
    if (fs::is_directory(workspace / "templates/EmptyProject", error))
        return workspace;
    return workspace;
}

std::vector<ModuleOption> DiscoverModules(const fs::path& hubRoot) {
    std::vector<ModuleOption> modules;
    const auto engine = EngineRoot(hubRoot);
    for (const char* group : {"modules/core", "modules/launcher",
                              "modules/ordinary"}) {
        std::error_code error;
        const auto parent = engine / group;
        for (fs::directory_iterator item(parent, error), end;
             !error && item != end; item.increment(error)) {
            std::error_code entryError;
            if (!item->is_directory(entryError) || entryError) continue;
            hub::ModuleMetadata metadata;
            if (!hub::ReadModuleMetadata(item->path() / "module.json", metadata))
                continue;
            if (metadata.Id == "tye.project.default" ||
                metadata.Id == "tye.project.workspace" ||
                metadata.Id == "tye.window.sdl3" ||
                metadata.Id == "tye.editor") continue;
            ModuleOption option{std::move(metadata)};
            option.Category = group;
            for (const auto& artifacts : {
                     hubRoot / layout::Modules,
                     hubRoot / ".build/bin"}) {
                const auto binary = artifacts / option.Metadata.Binary;
                const auto manifest = artifacts /
                    (option.Metadata.Binary + ".manifest.json");
                entryError.clear();
                if (fs::is_regular_file(binary, entryError) && !entryError &&
                    fs::is_regular_file(manifest, entryError) && !entryError &&
                    !fs::is_symlink(binary, entryError) && !entryError &&
                    !fs::is_symlink(manifest, entryError) && !entryError) {
                    hub::ModuleMetadata staged;
                    if (!hub::ReadModuleMetadata(manifest, staged) ||
                        staged.Id != option.Metadata.Id ||
                        staged.Binary != option.Metadata.Binary) continue;
                    option.Metadata.Dependencies = std::move(staged.Dependencies);
                    option.ArtifactRoot = artifacts;
                    option.Available = true;
                    break;
                }
            }
            modules.push_back(std::move(option));
        }
    }
    std::sort(modules.begin(), modules.end(), [](const auto& left,
                                                  const auto& right) {
        return left.Metadata.Name < right.Metadata.Name;
    });
    return modules;
}

class HubState final {
public:
    static constexpr std::size_t PageSize = 64;
    HubState() : HubState(HubProjectRoot()) {}

    explicit HubState(fs::path root,const package::abi::PackageManagerApi* packages=nullptr)
        : _root(fs::canonical(std::move(root))),_packages(packages) {
        Refresh();
    }
    void SetPackageService(CapabilityLease<package::abi::PackageManagerApi> packages)noexcept{
        _packageLease=std::move(packages);_packages=_packageLease.Get();
    }

    void Refresh() {
        std::vector<ProjectEntry> found;
        auto modules = DiscoverModules(_root);
        std::error_code error;
        const auto siblings = _root.parent_path();
        const auto addProject = [&](const fs::path& candidate) {
            std::error_code candidateError;
            if (fs::is_symlink(candidate, candidateError) || candidateError ||
                !fs::is_directory(candidate, candidateError) || candidateError) return;
            if (candidate.filename().string().starts_with(".tye-creating-")) return;
            const auto root = fs::canonical(candidate, candidateError);
            if (candidateError || root == _root ||
                !fs::is_regular_file(root / layout::Manifest, candidateError))
                return;
            if (std::any_of(found.begin(), found.end(), [&](const auto& project) {
                    return project.Root == root.string();
                })) return;
            hub::ProjectMetadata metadata;
            if (!hub::ReadProjectMetadata(root / layout::Manifest, metadata))
                return;
            if (metadata.Id == "tye.hub.preview") return;
            const auto runtime = root / layout::Runtime;
            candidateError.clear();
            const bool available = fs::is_regular_file(runtime, candidateError) &&
                !candidateError;
            const auto preview = root / ".tye" / "last-preview.png";
            candidateError.clear();
            found.push_back({metadata.Id, metadata.Name, root.string(),
                runtime.string(),
                fs::is_regular_file(preview, candidateError) && !candidateError
                    ? preview.string() : std::string{}, available,
                    metadata.IsTemplate});
        };
        for (fs::directory_iterator item(siblings, error), end;
             !error && item != end;
             item.increment(error)) {
            addProject(item->path());
        }
        // Discover locally supplied template projects alongside the empty skeleton.
        error.clear();
        for (fs::directory_iterator item(EngineRoot(_root) / "templates", error), end;
             !error && item != end; item.increment(error)) {
            addProject(item->path());
        }
        std::string importError;
        try {
            for (const auto& candidate : hub::ReadImportedProjectRoots(_root)) addProject(candidate);
        } catch (const std::exception& failure) {
            importError = failure.what();
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
            return a.Name == b.Name ? a.Root < b.Root : a.Name < b.Name;
        });
        std::lock_guard lock(_mutex);
        _lastClick.reset();
        const auto selectedRoot = _selected < _projects.size()
            ? _projects[_selected].Root : std::string{};
        const auto selectedTemplate = _templateChosen && _selectedTemplate < _projects.size()
            ? _projects[_selectedTemplate].Target() : ProjectTarget{};
        for (auto& module : modules) {
            const auto old = std::find_if(_modules.begin(), _modules.end(),
                [&](const auto& prior) {
                    return prior.Metadata.Id == module.Metadata.Id;
                });
            if (old != _modules.end()) module.Selected = old->Selected;
        }
        _projects = std::move(found);
        _modules = std::move(modules);
        const auto templateRow = std::find_if(_projects.begin(), _projects.end(),
            [&](const auto& project) {
                return project.Root == selectedTemplate.Root && project.Id == selectedTemplate.Id && project.IsTemplate;
            });
        _selectedTemplate = static_cast<std::size_t>(templateRow - _projects.begin());
        _templateChosen = templateRow != _projects.end();
        const auto selected = std::find_if(_projects.begin(), _projects.end(),
            [&](const auto& project) { return project.Root == selectedRoot; });
        _selected = selected == _projects.end() ? 0 :
            static_cast<std::size_t>(selected - _projects.begin());
        if (_selected >= _projects.size() ||
            !MatchesProject(_projects[_selected], _search)) {
            const auto visible = std::find_if(_projects.begin(), _projects.end(),
                [&](const auto& project) {
                    return MatchesProject(project, _search);
                });
            _selected = visible == _projects.end() ? _projects.size() :
                static_cast<std::size_t>(visible - _projects.begin());
        }
        if (_projects.empty()) _status = "No sibling projects found.";
        if (!importError.empty()) _status = std::move(importError);
        const auto visible = std::count_if(_projects.begin(), _projects.end(),
            [&](const auto& project) { return MatchesProject(project, _search); });
        const auto templates = std::count_if(_projects.begin(), _projects.end(),
            [](const auto& project) { return project.IsTemplate; });
        _projectPage = std::min(_projectPage, visible ? (visible - 1) / PageSize : 0);
        _templatePage = std::min(_templatePage, templates ? (templates - 1) / PageSize : 0);
    }

    struct Snapshot final {
        std::vector<ProjectEntry> Projects;
        std::vector<ModuleOption> Modules;
        std::string Status;
        std::string Search;
        std::string DraftName;
        std::string DraftPath;
        std::size_t Selected = 0;
        std::size_t SelectedTemplate = 0;
        bool TemplateChosen = false;
        CreateScreen Screen = CreateScreen::Projects;
        bool Busy = false;
        std::size_t ProjectPage = 0;
        std::size_t TemplatePage = 0;
        std::string ImportPath;
    };

    Snapshot Read() const {
        std::lock_guard lock(_mutex);
        auto modules = _modules;
        SelectDependencies(modules);
        return {_projects, std::move(modules), _status, _search, _draftName,
                _draftPath.empty() ? (_root.parent_path() / _draftName).string()
                                   : _draftPath,
                _selected, _selectedTemplate, _templateChosen, _screen,
                _pending || _inFlight, _projectPage, _templatePage, _importPath};
    }

    void SetImportPath(std::string_view path) {
        std::lock_guard lock(_mutex);
        if (!_retired && _screen == CreateScreen::Projects &&
            path.size() <= editor::MaxTextBytes && path.find('\0') == std::string_view::npos)
            _importPath.assign(path);
    }

    bool ImportExisting() {
        std::lock_guard operation(_creationMutex);
        std::string input;
        {
            std::lock_guard lock(_mutex);
            if (_retired || _screen != CreateScreen::Projects || _importPath.empty())
                return false;
            input = _importPath;
        }
        std::error_code io;
        const auto project = fs::canonical(fs::path(input), io);
        hub::ProjectMetadata metadata;
        if (io || project == _root || !hub::ReadProjectMetadata(project / layout::Manifest, metadata) ||
            !fs::is_regular_file(project / layout::Runtime, io)) {
            SetStatus("请选择包含项目配置和运行配置的 TYE 项目目录。");
            return false;
        }
        std::string failure;
        if (!hub::ReconnectSharedPackages(project, _root / ".tye/Build/EngineStore", failure) ||
            !hub::RegisterImportedProject(_root, project, failure)) {
            SetStatus(std::move(failure));
            return false;
        }
        Refresh();
        {
            std::lock_guard lock(_mutex);
            _importPath.clear();
            _search.clear();
            const auto found = std::find_if(_projects.begin(), _projects.end(), [&](const auto& entry) {
                return entry.Root == project.string();
            });
            if (found != _projects.end()) {
                _selected = static_cast<std::size_t>(found - _projects.begin());
                _projectPage = _selected / PageSize;
            }
            _status = "已导入 " + metadata.Name;
        }
        return true;
    }

    void ClickProject(const ProjectTarget& target,
                      std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
        std::lock_guard lock(_mutex);
        if (_screen != CreateScreen::Projects) return;
        const auto index = ResolveTarget(target);
        if (!index || !MatchesProject(_projects[*index], _search)) {
            _lastClick.reset();
            return;
        }
        _selected = *index;
        constexpr auto interval = std::chrono::milliseconds(300);
        if (_lastClick && _lastClick->first == target &&
            now - _lastClick->second <= interval) {
            _lastClick.reset();
            QueueLaunch(_projects[*index]);
        } else {
            _lastClick.emplace(target, now);
        }
    }

    void SetSearch(std::string_view query) {
        std::lock_guard lock(_mutex);
        if (_retired || query.size() > editor::MaxTextBytes) return;
        _lastClick.reset();
        _search.assign(query);
        _projectPage = 0;
        if (_selected < _projects.size() &&
            MatchesProject(_projects[_selected], _search)) return;
        const auto found = std::find_if(_projects.begin(), _projects.end(),
            [&](const auto& project) { return MatchesProject(project, _search); });
        _selected = found == _projects.end() ? _projects.size() :
            static_cast<std::size_t>(found - _projects.begin());
    }

    void ChangePage(bool templates, bool next) {
        std::lock_guard lock(_mutex);
        if (_retired) return;
        _lastClick.reset();
        const auto count = std::count_if(_projects.begin(), _projects.end(),
            [&](const auto& project) {
                return templates ? project.IsTemplate : MatchesProject(project, _search);
            });
        auto& page = templates ? _templatePage : _projectPage;
        if (next) {
            if ((page + 1) * PageSize < static_cast<std::size_t>(count)) ++page;
        } else if (page) --page;
    }

    void BeginCreate(bool onlyFromProjects = false) {
        std::lock_guard lock(_mutex);
        if (_retired || (onlyFromProjects && _screen != CreateScreen::Projects)) return;
        _lastClick.reset();
        _screen = CreateScreen::Templates;
        _draftName.clear();
        _draftPath.clear();
        _selectedTemplate = 0;
        _templateChosen = false;
        _templatePage = 0;
        for (auto& module : _modules) module.Selected = false;
        _status.clear();
    }

    void CancelCreate() {
        std::lock_guard lock(_mutex);
        if (_screen == CreateScreen::Projects) return;
        _screen = CreateScreen::Projects;
        _status.clear();
    }

    void BackToTemplates() {
        std::lock_guard lock(_mutex);
        if (_screen == CreateScreen::Custom) _screen = CreateScreen::Templates;
    }

    void UseCustomModules(bool custom) {
        std::lock_guard lock(_mutex);
        if (_screen != CreateScreen::Projects && !_retired)
            _screen = custom ? CreateScreen::Custom : CreateScreen::Templates;
    }

    void SelectTemplate(const ProjectTarget& target) {
        std::lock_guard lock(_mutex);
        const auto index = ResolveTarget(target);
        if (_screen == CreateScreen::Templates && index && _projects[*index].IsTemplate) {
            _selectedTemplate = *index;
            _templateChosen = true;
        }
    }

    void SetDraftName(std::string_view name) {
        std::lock_guard lock(_mutex);
        if (_screen != CreateScreen::Projects && !_retired && name.size() <= 80)
            _draftName.assign(name);
    }

    void SetDraftPath(std::string_view path) {
        std::lock_guard lock(_mutex);
        if (_screen != CreateScreen::Projects && !_retired &&
            path.size() <= editor::MaxTextBytes)
            _draftPath.assign(path);
    }

    void ToggleModule(std::size_t index) {
        std::lock_guard lock(_mutex);
        if (_screen == CreateScreen::Custom && !_retired &&
            index < _modules.size() &&
            _modules[index].Available)
            _modules[index].Selected = !_modules[index].Selected;
    }

    void SetTemplate(const ProjectTarget& target, bool enabled) {
        fs::path path;
        {
            std::lock_guard lock(_mutex);
            const auto index = ResolveTarget(target);
            if (!index) return;
            const auto& project = _projects[*index];
            if (project.IsTemplate == enabled ||
                (enabled && _screen != CreateScreen::Projects) ||
                (!enabled && (_screen != CreateScreen::Templates ||
                              !_templateChosen || _selectedTemplate != *index)))
                return;
            path = fs::path(project.Root) / layout::Manifest;
        }
        if (!LiveTarget(target)) {
            SetStatus("项目已移动或发生变更，请刷新后重试。");
            return;
        }
        std::string failure;
        if (!hub::SetProjectTemplate(path, enabled, failure)) {
            SetStatus("Template setting failed: " + failure);
            return;
        }
        Refresh();
        SetStatus(enabled ? "已移到新建项目的模板列表。" : "已移回当前项目。");
    }

    bool Create() {
        std::unique_lock creation(_creationMutex, std::try_to_lock);
        if (!creation.owns_lock()) return false;
        std::string name;
        std::string requestedPath;
        std::vector<ModuleOption> options;
        std::optional<ProjectEntry> templateProject;
        {
            std::lock_guard lock(_mutex);
            if (_retired || _screen == CreateScreen::Projects ||
                _pending || _inFlight) return false;
            name = _draftName;
            requestedPath = _draftPath;
            if (_screen == CreateScreen::Custom) options = _modules;
            else if (_templateChosen && _selectedTemplate < _projects.size() &&
                     _projects[_selectedTemplate].IsTemplate &&
                     _projects[_selectedTemplate].Available)
                templateProject = _projects[_selectedTemplate];
            else {
                _status = "Select an available project template.";
                return false;
            }
        }
        if (!ValidProjectName(name)) {
            SetStatus("Enter a project name without path separators.");
            return false;
        }
        const auto slug = ProjectSlug(name);
        const auto id = "tye.project." + slug;
        auto target = (requestedPath.empty() ? _root.parent_path() / name
                                                   : fs::path(requestedPath))
                                .lexically_normal();
        std::error_code error;
        if (!target.is_absolute() || target.filename().empty() ||
            target.filename() == "." || target.filename() == ".." ||
            fs::weakly_canonical(target.parent_path(), error) !=
                _root.parent_path() || error ||
            !ValidProjectName(target.filename().string())) {
            SetStatus("Create path must be a direct child of the Hub workspace.");
            return false;
        }
        // Discovery and UI targets use canonical roots. Publish through that
        // same parent even when the typed path uses /tmp or another alias.
        target = _root.parent_path() / target.filename();
        if (PathOccupied(target, error) || error) {
            SetStatus("The project directory already exists.");
            return false;
        }
        if (ProjectIdInUse(_root.parent_path(), id)) {
            SetStatus("A project already uses this generated ID. Choose another name.");
            return false;
        }
        if (templateProject) {
            hub::ProjectMetadata current;
            if (!LiveTarget(templateProject->Target()) || !hub::ReadProjectMetadata(
                    fs::path(templateProject->Root) / layout::Manifest, current) ||
                !current.IsTemplate || current.Id != templateProject->Id) {
                SetStatus("The selected project is no longer a valid template.");
                return false;
            }
        }
        if (!SelectDependencies(options)) {
            SetStatus("Selected modules have an unavailable or cyclic dependency.");
            return false;
        }
        const auto temporary = _root.parent_path() /
            (".tye-creating-" + slug + "-" + std::to_string(getpid()));
        if (PathOccupied(temporary, error) || error ||
            !fs::create_directory(temporary, error)) {
            SetStatus("Could not reserve a temporary project directory.");
            return false;
        }
        std::string failure;
        bool creationFailed = false;
        try {
            if (templateProject) {
                if (!CopyTemplateTree(templateProject->Root, temporary, failure) ||
                    !hub::RewriteTemplateProject(templateProject->Root, temporary,
                        id, name, failure))
                    throw std::runtime_error(failure);
            } else {
                const auto starter = EngineRoot(_root) / "templates/EmptyProject";
                if (!CopyTemplateTree(starter, temporary, failure) ||
                    !hub::InitializeProjectDirectories(temporary, failure))
                    throw std::runtime_error(failure);
                auto engineStore = _root / ".tye/Build/EngineStore";
                if (!fs::is_regular_file(engineStore / "current") ||
                    fs::is_symlink(engineStore / "current"))
                    engineStore.clear();
                const auto copy = [&](const fs::path& source) {
                    if (!fs::is_regular_file(source) || fs::is_symlink(source))
                        throw std::runtime_error("A local module package is unavailable.");
                    fs::copy_file(source, temporary / layout::Modules / source.filename());
                };
                for (const char* binary : {"tye_default_project_manager.dylib",
                                           "tye_window_sdl3.dylib",
                                           "tye_editor.dylib",
                                           "tye_project_workspace.dylib",
                                           "tye_project_workspace_editor.dylib",
                                           "tye_project_default_world.dylib", "tye_ecs.dylib",
                                           "tye_transform.dylib", "tye_render.dylib", "tye_ui.dylib"}) {
                    if (!engineStore.empty() && hub::IsSharedEngineModule(binary)) continue;
                    copy(_root / layout::Modules / binary);
                    copy(_root / layout::Modules /
                         (std::string(binary) + ".manifest.json"));
                }
                std::vector<hub::ModuleMetadata> modules{
                    {"tye.window.sdl3", "Window SDL3", "tye_window_sdl3.dylib", {}},
                    {"tye.editor", "Editor", "tye_editor.dylib", {}},
                    {"tye.project.workspace", "Project workspace", "tye_project_workspace.dylib", {}},
                    {"tye.project.workspace.editor", "Project workspace editor", "tye_project_workspace_editor.dylib", {"tye.editor"}},
                    {"tye.project.default_world", "Default World", "tye_project_default_world.dylib", {"tye.ecs","tye.transform","tye.render","tye.window.sdl3","tye.ui"}},
                    {"tye.ui", "Game UI", "tye_ui.dylib", {}},
                    {"tye.ecs", "ECS", "tye_ecs.dylib", {}},
                    {"tye.transform", "Transform", "tye_transform.dylib", {}},
                    {"tye.render", "Render", "tye_render.dylib", {}}};
                for (const auto& option : options) {
                    if (!option.Selected && !option.Automatic) continue;
                    if (std::any_of(modules.begin(),modules.end(),[&](const auto& m){return m.Id==option.Metadata.Id;})) continue;
                    copy(option.ArtifactRoot / option.Metadata.Binary);
                    copy(option.ArtifactRoot /
                        (option.Metadata.Binary + ".manifest.json"));
                    modules.push_back(option.Metadata);
                }
                if (!hub::WriteProjectFiles(temporary, id, name, modules, failure, engineStore))
                    throw std::runtime_error(failure);
                const auto releaseModules = hub::SharedPackageModules(engineStore);
                if (!releaseModules.empty()) {
                    if (!hub::ConnectDefaultPackages(temporary, releaseModules, failure))
                        throw std::runtime_error(failure);
                } else {
                if(!_packages || !_packages->InstallLocal)throw std::runtime_error("Project package service is unavailable.");
                const auto rootText=temporary.string();
                for (const char* name : tye::hub::DefaultPackages) {
                    const auto source=(_root/".tye/Build/PackageBundles"/name).string();abi::ModuleError packageError{};
                    if(!_packages->InstallLocal(_packages->Context,{rootText.data(),rootText.size()},
                        {source.data(),source.size()},&packageError))throw std::runtime_error(std::string(packageError.Code)+": "+packageError.Message);
                }
                std::string transformPackage;
                package::abi::PackageSink packageSink{};packageSink.Context=&transformPackage;
                packageSink.AddPlugin=[](void* context,const package::abi::PackageInfoView* info,abi::ModuleError*)noexcept->std::uint32_t{
                    try {
                        if(!info || info->StructSize<sizeof(*info))return 0;
                        if(std::string_view(info->Id.Data,info->Id.Size)=="tye.package.transform_ecs")
                            static_cast<std::string*>(context)->assign(info->Manifest.Data,info->Manifest.Size);
                        return 1;
                    }catch(...){return 0;}};
                abi::ModuleError packageError{};
                if(!_packages->ListInstalled(_packages->Context,{rootText.data(),rootText.size()},&packageSink,&packageError) || transformPackage.empty())
                    throw std::runtime_error("The default Transform adapter package is unavailable.");
                const auto adapterManifest=fs::path(layout::Packages)/fs::path(transformPackage).parent_path()/"Binaries/tye_transform_ecs.dylib.manifest.json";
                if(!hub::CompleteDefaultPackages(temporary,adapterManifest,failure))throw std::runtime_error(failure);
                }
            }
            PublishNoReplace(temporary, target);
        } catch (const std::exception& exception) {
            creationFailed = true;
            try {
                failure = exception.what();
            } catch (...) {
                failure.clear();
            }
        } catch (...) {
            creationFailed = true;
            failure.clear();
        }
        if (creationFailed) {
            fs::remove_all(temporary, error);
            SetStatus("Project creation failed: " + failure);
            return false;
        }
        Refresh();
        {
            std::lock_guard lock(_mutex);
            _screen = CreateScreen::Projects;
            _search.clear();
            const auto found = std::find_if(_projects.begin(), _projects.end(),
                [&](const auto& project) { return project.Root == target.string(); });
            if (found != _projects.end()) {
                _selected = static_cast<std::size_t>(found - _projects.begin());
                _projectPage = _selected / PageSize;
            }
            _status = "Created " + name + ".";
        }
        return true;
    }

private:
    // Called with the state mutex held by the project row action.
    void QueueLaunch(const ProjectEntry& project) {
        if (_pending || _inFlight) return;
        std::error_code error;
        if (!fs::is_regular_file(project.RuntimeConfiguration, error) || error) {
            _status = "This project has no runtime configuration.";
            return;
        }
        if (!FitsLaunchPath(project.RuntimeConfiguration)) {
            _status = "The project runtime path exceeds the launch limit (1023 bytes).";
            return;
        }
        std::string failure;
        if (!hub::ReconnectSharedPackages(project.Root, _root / ".tye/Build/EngineStore", failure)) {
            _status = std::move(failure);
            return;
        }
        _pendingPath = project.RuntimeConfiguration;
        _pendingTarget = project.Target();
        _pending = true;
        _status = "Opening " + project.Name + "...";
        ++_nextRequest;
    }

public:
    std::uint32_t Take(launch::ProjectLaunchIntent* output) noexcept {
        if (!output || output->StructSize < sizeof(*output)) return 0;
        std::lock_guard lock(_mutex);
        if (_retired || !_pending) return 0;
        _pending = false;
        if (!LiveTarget(_pendingTarget)) {
            try { _status = "The project changed or disappeared. Refresh and select it again."; }
            catch (...) { _status.clear(); }
            return 0;
        }
        launch::ProjectLaunchIntent result;
        result.PathSize = static_cast<std::uint32_t>(_pendingPath.size());
        result.RequestId = _nextRequest;
        std::memcpy(result.RuntimeConfiguration, _pendingPath.data(), result.PathSize);
        *output = result;
        _inFlight = true;
        return 1;
    }

    std::uint32_t Publish(const launch::ProjectLaunchOutcome* outcome) noexcept {
        if (!outcome || outcome->StructSize < sizeof(*outcome) ||
            outcome->MessageSize >= launch::MaxProjectLaunchStatusBytes) return 0;
        std::lock_guard lock(_mutex);
        if (_retired || !_inFlight || outcome->RequestId != _nextRequest) return 0;
        try {
            _status.assign(outcome->Message, outcome->MessageSize);
        } catch (...) {
            try {
                _status = outcome->Launched
                    ? "Project process started; readiness unverified."
                    : "Open failed.";
            } catch (...) {
                _status.clear();
            }
        }
        _inFlight = false;
        return 1;
    }

    void Retire() noexcept {
        std::lock_guard lock(_mutex);
        _retired = true;
        _pending = false;
    }

private:
    static bool LiveTarget(const ProjectTarget& target) noexcept {
        try {
            std::error_code error;
            const fs::path root(target.Root);
            if (fs::canonical(root, error) != root || error) return false;
            hub::ProjectMetadata metadata;
            return hub::ReadProjectMetadata(root / layout::Manifest, metadata) && metadata.Id == target.Id;
        } catch (...) { return false; }
    }

    // Called under _mutex. A stale UI callback may only affect its original
    // root and identity, regardless of search filters, sorting or refresh.
    std::optional<std::size_t> ResolveTarget(const ProjectTarget& target) {
        if (_retired) return {};
        const auto found = std::find_if(_projects.begin(), _projects.end(), [&](const auto& project) {
            return project.Root == target.Root && project.Id == target.Id;
        });
        if (found == _projects.end() || !LiveTarget(target)) {
            _status = "The project changed or disappeared. Refresh and select it again.";
            return {};
        }
        return static_cast<std::size_t>(found - _projects.begin());
    }

    static bool SelectDependencies(std::vector<ModuleOption>& options) {
        for (auto& option : options) option.Automatic = false;
        if (std::none_of(options.begin(), options.end(), [](const auto& option) { return option.Selected; })) return true;
        std::vector<std::uint8_t> marks(options.size(), 0);
        std::vector<bool> automatic(options.size(), false);
        const auto visit = [&](const auto& self, std::size_t index) -> bool {
            if (marks[index] == 2) return true;
            if (marks[index] == 1 || !options[index].Available) return false;
            marks[index] = 1;
            for (const auto& dependency : options[index].Metadata.Dependencies) {
                if (dependency == "tye.window.sdl3" || dependency == "tye.editor") continue;
                const auto found = std::find_if(options.begin(), options.end(),
                    [&](const auto& option) { return option.Metadata.Id == dependency; });
                if (found == options.end()) return false;
                const auto next = static_cast<std::size_t>(found - options.begin());
                automatic[next] = true;
                if (!self(self, next)) return false;
            }
            marks[index] = 2;
            return true;
        };
        for (std::size_t i = 0; i < options.size(); ++i)
            if (options[i].Selected && !visit(visit, i)) return false;
        for (std::size_t i = 0; i < options.size(); ++i) options[i].Automatic = automatic[i];
        return true;
    }

    void SetStatus(std::string status) {
        std::lock_guard lock(_mutex);
        _status = std::move(status);
    }

    fs::path _root;
    CapabilityLease<package::abi::PackageManagerApi> _packageLease;
    const package::abi::PackageManagerApi* _packages=nullptr;
    mutable std::mutex _mutex;
    std::mutex _creationMutex;
    std::vector<ProjectEntry> _projects;
    std::vector<ModuleOption> _modules;
    std::string _search;
    std::string _draftName;
    std::string _draftPath;
    std::string _importPath;
    std::size_t _selected = 0;
    std::size_t _projectPage = 0;
    std::size_t _templatePage = 0;
    std::size_t _selectedTemplate = 0;
    bool _templateChosen = false;
    CreateScreen _screen = CreateScreen::Projects;
    std::optional<std::pair<ProjectTarget, std::chrono::steady_clock::time_point>> _lastClick;
    std::string _pendingPath;
    ProjectTarget _pendingTarget;
    std::string _status;
    std::uint64_t _nextRequest = 0;
    bool _pending = false;
    bool _inFlight = false;
    bool _retired = false;
};

std::mutex ActiveMutex;
std::weak_ptr<HubState> ActiveHub;

const launch::ProjectLaunchIntentApi LaunchProvider{
    sizeof(launch::ProjectLaunchIntentApi), 0, &ActiveMutex,
    [](void* context, launch::ProjectLaunchIntent* output) noexcept {
        if (context != &ActiveMutex) return 0u;
        std::shared_ptr<HubState> state;
        {
            std::lock_guard lock(ActiveMutex);
            state = ActiveHub.lock();
        }
        return state ? state->Take(output) : 0u;
    },
    [](void* context, const launch::ProjectLaunchOutcome* outcome) noexcept {
        if (context != &ActiveMutex) return 0u;
        std::shared_ptr<HubState> state;
        {
            std::lock_guard lock(ActiveMutex);
            state = ActiveHub.lock();
        }
        return state ? state->Publish(outcome) : 0u;
    },
};

struct HubStaticApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.hub.static");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash =
        MakeTypeId("tye.hub.static.v1");
};

class HubStaticControl final {
public:
    explicit HubStaticControl(const TyeAbiObjectHostContext& context)
        : HubStaticControl(abi::ObjectHostContext{
            .StructSize=sizeof(abi::ObjectHostContext),
            .Owner={context.Owner.Module.Index,context.Owner.Module.Generation},
            .CodeGeneration=context.Owner.CodeGeneration,
            .World={context.World.Index,context.World.Generation}}) {
        // The object Host explicitly grants this project-authoring service.
        // Keep its original C handle until the shared Hub state retires.
        abi::CAbiCapabilityBridge capabilities(context.Capabilities);
        if(!capabilities.Context())throw std::runtime_error("Hub package service context is unavailable.");
        auto packages=capabilities.Context()->Acquire<package::abi::PackageManagerApi>();
        if(!packages)throw std::runtime_error(std::string(packages.GetError().Message()));
        const auto* api=packages.Value().Get();
        if(api->StructSize<sizeof(*api) || api->Reserved || !api->Context || !api->InstallLocal || !api->ListInstalled)
            throw std::runtime_error("Hub package service is incomplete.");
        _state->SetPackageService(std::move(packages).Value());
    }
    explicit HubStaticControl(const abi::ObjectHostContext& context)
        : _state(std::make_shared<HubState>()) {
        if (context.World.IsValid())
            throw std::invalid_argument("Hub entry belongs to Static scope.");
        std::lock_guard lock(ActiveMutex);
        if (!ActiveHub.expired())
            throw std::runtime_error("A Hub Static entry is already active.");
        ActiveHub = _state;
    }

    ~HubStaticControl() {
        _state->Retire();
        std::lock_guard lock(ActiveMutex);
        if (ActiveHub.lock() == _state) ActiveHub.reset();
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::Static &&
            !context.World.IsValid();
    }

private:
    std::shared_ptr<HubState> _state;
};

struct HubCommand final {
    explicit HubCommand(std::shared_ptr<HubState> state)
        : State(std::move(state)) {}

    static void Pagination(editor::EditorUi& ui, const std::shared_ptr<HubState>& state,
                           bool templates, std::size_t page, std::size_t total) {
        if (total <= HubState::PageSize) return;
        const std::string prefix = templates ? "templates" : "projects";
        const auto first = page * HubState::PageSize;
        ui.Add(prefix + ".page", {.Kind = editor::Text,
            .Content = std::to_string(first + 1) + "-" +
                std::to_string(std::min(total, first + HubState::PageSize)) +
                " of " + std::to_string(total) + (templates ? " templates" : " projects")});
        ui.Click(prefix + ".previous", {.Kind = editor::Button,
            .Content = templates ? "Previous templates" : "Previous projects", .Enabled = page != 0},
            [state, templates] { state->ChangePage(templates, false); });
        ui.Click(prefix + ".next", {.Kind = editor::Button,
            .Content = templates ? "Next templates" : "Next projects", .Enabled = first + HubState::PageSize < total},
            [state, templates] { state->ChangePage(templates, true); });
    }

    struct ProjectsWindow final : editor::DeclarativeEditorWindow {
        static constexpr editor::EditorWindowMetadata TyeEditorWindow{
            0x485542, "TYE Hub", {}, "Window/Hub", false,
            editor::WindowDockHint::Center};
        explicit ProjectsWindow(HubCommand& owner) : Owner(owner) {}

        void OnGUI(editor::EditorUi& ui) override {
            const auto state = Owner.State;
            const auto snapshot = Owner.State->Read();
            const bool projects = snapshot.Screen == CreateScreen::Projects;
            ui.Tab("hub.projects", "当前项目", projects, [state] { state->CancelCreate(); });
            ui.Tab("hub.create", "新建项目", !projects, [state] { state->BeginCreate(true); });
            if (snapshot.Screen == CreateScreen::Templates) {
                ui.Add("templates.heading", {.Kind = editor::Heading,
                    .Content = "选择项目模板"});
                bool any = false;
                std::size_t visible = 0;
                const auto first = snapshot.TemplatePage * HubState::PageSize;
                Pagination(ui, state, true, snapshot.TemplatePage,
                    std::count_if(snapshot.Projects.begin(), snapshot.Projects.end(),
                        [](const auto& project) { return project.IsTemplate; }));
                for (std::size_t i = 0; i < snapshot.Projects.size(); ++i) {
                    const auto& project = snapshot.Projects[i];
                    if (!project.IsTemplate) continue;
                    any = true;
                    const auto row = visible++;
                    if (row < first || row >= first + HubState::PageSize) continue;
                    ui.Click("template/" + project.Root,
                        {.Kind = editor::Preview, .Content = DisplayText(project.Name),
                         .Value = PreviewPath(project.Preview),
                         .Selected = snapshot.TemplateChosen &&
                                     snapshot.SelectedTemplate == i},
                        [state, target = project.Target()] { state->SelectTemplate(target); });
                }
                if (!any) ui.Add("templates.empty", {.Kind = editor::Text,
                    .Content = "暂无模板。可在项目详情中将现有项目设为模板。"});
                ui.Click("templates.custom", {.Kind = editor::Choice,
                    .Content = "模块组装",
                    .Value = "从标准项目起步，自选模块"},
                    [state] { state->UseCustomModules(true); });
            } else if (snapshot.Screen == CreateScreen::Custom) {
                ui.Add("custom.heading", {.Kind = editor::Heading,
                    .Content = "模块组装"});
                ui.Click("custom.back", {.Kind = editor::ToolbarButton,
                    .Content = "返回项目来源"},
                    [state] { state->BackToTemplates(); });
                for (const auto& category : {
                    std::pair{"modules/core", "核心模块"},
                    std::pair{"modules/launcher", "启动模块"},
                    std::pair{"modules/ordinary", "普通模块"}}) {
                    ui.Add(std::string("custom.category/") + category.first,
                        {.Kind = editor::Heading, .Content = category.second});
                    for (std::size_t i = 0; i < snapshot.Modules.size(); ++i) {
                        const auto& module = snapshot.Modules[i];
                        if (module.Category != category.first) continue;
                        std::string detail = module.Metadata.Id;
                        if (module.Automatic && !module.Selected)
                            detail = "自动依赖";
                        else if (!module.Available)
                            detail = "未构建";
                        else if (!module.Metadata.Dependencies.empty()) {
                            detail = "依赖";
                            for (const auto& dependency : module.Metadata.Dependencies) {
                                if (detail.size() + dependency.size() + 2 >
                                    editor::MaxTextBytes) break;
                                detail += " " + dependency;
                            }
                        }
                        ui.Click("module/" + module.Metadata.Id,
                            {.Kind = editor::Option,
                             .Content = DisplayText(module.Metadata.Name),
                             .Enabled = module.Available && !module.Automatic,
                             .Value = DisplayText(detail),
                             .Selected = module.Selected || module.Automatic},
                            [state, id = module.Metadata.Id] {
                                const auto current = state->Read();
                                for (std::size_t index = 0;
                                     index < current.Modules.size(); ++index)
                                    if (current.Modules[index].Metadata.Id == id) {
                                        state->ToggleModule(index);
                                        break;
                                    }
                            });
                    }
                }
            } else {
                ui.Click("projects.refresh", {.Kind = editor::ToolbarButton,
                    .Content = "刷新项目"}, [state] { state->Refresh(); });
                ui.Edit("projects.search", {.Kind = editor::TextField,
                    .Content = "搜索项目", .Value = snapshot.Search},
                    [state](std::string_view value) { state->SetSearch(value); });
            }
            if (!snapshot.Status.empty())
                ui.Add("projects.status", {.Kind = editor::Text,
                    .Content = DisplayText(snapshot.Status)});
            if (snapshot.Screen != CreateScreen::Projects) return;
            ui.Label("projects.hint", "单击查看详情，双击打开");
            Pagination(ui, state, false, snapshot.ProjectPage,
                std::count_if(snapshot.Projects.begin(), snapshot.Projects.end(),
                    [&](const auto& project) { return MatchesProject(project, snapshot.Search); }));
            bool any = false;
            std::size_t visible = 0;
            const auto first = snapshot.ProjectPage * HubState::PageSize;
            for (std::size_t index = 0; index < snapshot.Projects.size(); ++index) {
                const auto& project = snapshot.Projects[index];
                if (!MatchesProject(project, snapshot.Search)) {
                    continue;
                }
                any = true;
                const auto row = visible++;
                if (row < first || row >= first + HubState::PageSize) continue;
                ui.Click("project/" + project.Root,
                    {.Kind = editor::Preview, .Content = DisplayText(project.Name),
                     .Value = PreviewPath(project.Preview),
                     .Selected = snapshot.Selected == index},
                    [state, target = project.Target()] { state->ClickProject(target); });
            }
            if (!any) ui.Add("projects.empty", {.Kind = editor::Text,
                .Content = snapshot.Search.empty() ? "暂无当前项目。" :
                    "没有匹配的项目。"});
        }

        HubCommand& Owner;
    };

    struct DetailsWindow final : editor::DeclarativeEditorWindow {
        static constexpr editor::EditorWindowMetadata TyeEditorWindow{
            0x485544, "项目详情", {}, "Window/Project Details", false,
            editor::WindowDockHint::Right};
        explicit DetailsWindow(HubCommand& owner) : Owner(owner) {}

        void OnGUI(editor::EditorUi& ui) override {
            const auto state = Owner.State;
            const auto snapshot = Owner.State->Read();
            if (snapshot.Screen != CreateScreen::Projects) {
                ui.Add("create.heading", {.Kind = editor::Heading,
                    .Content = "创建预览"});
                ui.Edit("create.name", {.Kind = editor::TextField,
                    .Content = "项目名称", .Value = snapshot.DraftName},
                    [state](std::string_view value) { state->SetDraftName(value); });
                ui.Edit("create.path", {.Kind = editor::TextField,
                    .Content = "项目目录", .Value = DisplayText(snapshot.DraftPath)},
                    [state](std::string_view value) { state->SetDraftPath(value); });
                const ProjectEntry* source = nullptr;
                if (snapshot.Screen == CreateScreen::Templates &&
                    snapshot.TemplateChosen &&
                    snapshot.SelectedTemplate < snapshot.Projects.size() &&
                    snapshot.Projects[snapshot.SelectedTemplate].IsTemplate)
                    source = &snapshot.Projects[snapshot.SelectedTemplate];
                ui.Add("create.preview", {.Kind = editor::Image,
                    .Content = DisplayText(source ? source->Name :
                        snapshot.DraftName.empty() ? "新建项目" :
                            snapshot.DraftName),
                    .Value = source ? PreviewPath(source->Preview) :
                        std::string_view{}});
                ui.Add("create.source", {.Kind = editor::Property,
                    .Content = "来源",
                    .Value = DisplayText(snapshot.Screen == CreateScreen::Custom ?
                        "模块组装" : source ? source->Name :
                            "请选择模板")});
                if (source && !source->Preview.empty() && PreviewPath(source->Preview).empty())
                    ui.Add("create.preview_unavailable", {.Kind = editor::Text,
                        .Content = "Preview unavailable: the image path exceeds the display limit."});
                if (snapshot.Screen == CreateScreen::Custom) {
                    std::size_t manual = 0, automatic = 0;
                    for (const auto& module : snapshot.Modules) {
                        manual += module.Selected;
                        automatic += module.Automatic && !module.Selected;
                    }
                    const auto summary = "手动 " + std::to_string(manual) + " · 自动 " +
                        std::to_string(automatic);
                    ui.Add("create.modules", {.Kind = editor::Property,
                        .Content = "模块", .Value = summary});
                }
                if (source) ui.Button("create.unmark", "取消模板标记",
                    [state, target = source->Target()] { state->SetTemplate(target, false); });
                ui.Click("create.submit", {.Kind = editor::Button,
                    .Content = "创建项目",
                    .Enabled = !snapshot.DraftName.empty() && !snapshot.Busy &&
                        (snapshot.Screen == CreateScreen::Custom ||
                         (source && source->Available))},
                    [state] { state->Create(); });
                if (!snapshot.Status.empty())
                    ui.Add("create.status", {.Kind = editor::Text,
                        .Content = DisplayText(snapshot.Status)});
                return;
            }
            ui.Edit("details.import_path", {.Kind = editor::TextField,
                .Content = "已有项目路径", .Value = snapshot.ImportPath},
                [state](std::string_view value) { state->SetImportPath(value); });
            ui.Click("details.import", {.Kind = editor::Button, .Content = "导入项目",
                .Enabled = !snapshot.ImportPath.empty() && !snapshot.Busy},
                [state] { state->ImportExisting(); });
            if (snapshot.Projects.empty() ||
                snapshot.Selected >= snapshot.Projects.size() ||
                !MatchesProject(snapshot.Projects[snapshot.Selected],
                                snapshot.Search)) {
                ui.Add("details.empty", {.Kind = editor::Text,
                    .Content = "请选择项目。"});
                return;
            }
            const auto& project = snapshot.Projects[snapshot.Selected];
            ui.Add("details.heading", {.Kind = editor::Heading,
                .Content = DisplayText(project.Name)});
            ui.Add("details.preview", {.Kind = editor::Image,
                .Content = DisplayText(project.Name), .Value = PreviewPath(project.Preview)});
            ui.Add("details.id", {.Kind = editor::Property,
                .Content = "项目 ID", .Value = DisplayText(project.Id)});
            ui.Add("details.location", {.Kind = editor::Property,
                .Content = "所在目录", .Value = DisplayText(project.Root)});
            ui.Add("details.runtime", {.Kind = editor::Property,
                .Content = "运行配置", .Value = project.Available ?
                    "可打开" : "缺少运行配置"});
            if (!project.Preview.empty() && PreviewPath(project.Preview).empty())
                ui.Property("details.last_preview", "项目预览",
                            "图片路径超过显示上限");
            ui.Button("details.template", "设为模板",
                [state, target = project.Target()] { state->SetTemplate(target, true); });
        }

        HubCommand& Owner;
    };

    Result<void> Bind(CommandBindContext& context) {
        auto author = context.Write(
            context.Get<WorldContext>().Get<editor::EditorAuthorControlApi>());
        if (!author) return Result<void>::Failure(
            author.GetError().Code(), author.GetError().Message());
        Author = std::move(author).Value();
        if (Windows.Register<ProjectsWindow>(*this) != editor::Ok)
            return Result<void>::Failure("hub.window_invalid",
                                         "Hub project window registration failed.");
        if (Windows.Register<DetailsWindow>(*this) != editor::Ok)
            return Result<void>::Failure("hub.window_invalid",
                                         "Hub detail window registration failed.");
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            auto author = context.Write(Author);
            if (!author) return CommandResult::Fatal(
                author.GetError().Code(), author.GetError().Message());
            auto borrowed = std::move(author).Value();
            if (Windows.Update(borrowed.Api(), borrowed.Instance()) != editor::Ok)
                return CommandResult::Fatal("hub.window_update_failed",
                                            "Hub project window update failed.");
            // Hub widgets execute synchronously and do not own editor drafts.
            // Acknowledge the input consumed by Update for exit negotiation.
            const editor::AuthorState state{};
            if (!borrowed.Api().SetAuthorState ||
                borrowed.Api().SetAuthorState(borrowed.Instance(), &state) != editor::Ok)
                return CommandResult::Fatal("hub.author_state_unavailable",
                                            "Hub input completion could not be reported.");
            return CommandResult::Success();
        } catch (...) {
            return CommandResult::Fatal("hub.window_exception",
                                        "Hub project window raised an exception.");
        }
    }

    std::shared_ptr<HubState> State;
    ControlBinding<editor::EditorAuthorControlApi> Author;
    editor::EditorWindowRegistry Windows;
};

class HubWorldControl final {
public:
    explicit HubWorldControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _host("Hub.Projects", {context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid())
            throw std::invalid_argument("Hub UI requires a World.");
        std::shared_ptr<HubState> state;
        {
            std::lock_guard lock(ActiveMutex);
            state = ActiveHub.lock();
        }
        if (!state) throw std::runtime_error("Hub Static entry is unavailable.");
        auto update = _host.BeginUpdate();
        if (!update.Bind<HubCommand>(CommandSpec{.Name = "Hub.Projects"}, state) ||
            !update.Commit())
            throw std::runtime_error("Hub project command publication failed.");
    }

    ISystemHost& GetSystemHost() noexcept { return _host; }
    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
            context.World == _world;
    }

private:
    WorldHandle _world;
    WorldCommandSystemHost _host;
};

constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{{"tye.editor", 10},
                                    {"0.1.0", 5}, {"2.0.0", 5}},
};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const HubStaticApi StaticInterface{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<HubStaticControl>(
        HubStaticApi::TyeControlType, {"Hub project entry", 17},
        abi::ObjectScope::Static, abi::ControlAccessRead,
        HubStaticApi::TyeInterfaceVersion, sizeof(HubStaticApi),
        HubStaticApi::TyeContractHash, &StaticInterface),
    abi::MakeHostInjectedControlDescriptor<HubWorldControl>(
        MakeTypeId("tye.hub.world"), {"Hub project UI", 14},
        MakeTypeId("tye.hub.world.v1")),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        launch::ProjectLaunchIntentApi::TyeCapabilityId,
        {"Project launch intent", 21},
        launch::ProjectLaunchIntentApi::TyeCapabilityVersion,
        sizeof(launch::ProjectLaunchIntentApi),
        launch::ProjectLaunchIntentApi::TyeCapabilityContractHash,
        &LaunchProvider,
    },
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.hub.project", 15}, {"TYE Hub Project", 15}, {"1.0.0", 5},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);
}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)

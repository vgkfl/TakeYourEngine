#ifndef TYE_HUB_PROJECT_DATA_HPP
#define TYE_HUB_PROJECT_DATA_HPP

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <ProjectManager/include/Support/tye/project/ProjectLayout.hpp>

namespace tye::hub {

inline constexpr const char* DefaultPackages[]{
    "AssemblyAuthoring", "ComponentAuthoring", "TransformEcs", "RenderEcs",
    "GameUi", "SceneDocument", "SceneContent", "EditorWindows"
};

struct ProjectMetadata final {
    std::string Id;
    std::string Name;
    std::string LaunchProfile;
    bool IsTemplate = false;
};

struct ModuleMetadata final {
    std::string Id;
    std::string Name;
    std::string Binary;
    std::vector<std::string> Dependencies;
};

bool ReadProjectMetadata(const std::filesystem::path& path,
                         ProjectMetadata& result) noexcept;
bool SetProjectTemplate(const std::filesystem::path& path, bool enabled,
                        std::string& error) noexcept;
bool InitializeProjectDirectories(const std::filesystem::path& root,
                                   std::string& error) noexcept;
bool RewriteTemplateProject(const std::filesystem::path& sourceRoot,
                            const std::filesystem::path& projectRoot,
                            const std::string& id, const std::string& name,
                            std::string& error) noexcept;
bool ReadModuleMetadata(const std::filesystem::path& path,
                        ModuleMetadata& result) noexcept;
bool WriteProjectFiles(const std::filesystem::path& projectRoot,
                       const std::string& id, const std::string& name,
                       const std::vector<ModuleMetadata>& modules,
                       std::string& error,
                       const std::filesystem::path& engineStore = {}) noexcept;
bool IsSharedEngineModule(std::string_view binary) noexcept;

std::filesystem::path SharedPackageModules(const std::filesystem::path& engineStore);
bool ConnectDefaultPackages(const std::filesystem::path& projectRoot,
                            const std::filesystem::path& releaseModules,
                            std::string& error) noexcept;
bool ReconnectSharedPackages(const std::filesystem::path& projectRoot,
                             const std::filesystem::path& engineStore,
                             std::string& error) noexcept;
std::vector<std::filesystem::path> ReadImportedProjectRoots(const std::filesystem::path& hubRoot);
bool RegisterImportedProject(const std::filesystem::path& hubRoot,
                             const std::filesystem::path& projectRoot,
                             std::string& error) noexcept;

bool CompleteDefaultPackages(const std::filesystem::path& projectRoot,
                             const std::filesystem::path& transformManifest,
                             std::string& error,
                             const std::filesystem::path& releaseModules = {}) noexcept;

}  // namespace tye::hub

#endif

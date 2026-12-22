#pragma once

#include <ProjectManager/include/Interface/tye/package/PackageManagerApi.hpp>
#include "PackageCatalog.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tye::package::detail {
namespace package_abi = tye::package::abi;
using namespace tye::package::format;

inline package_abi::StringView View(std::string_view value) noexcept {
    return {value.data(), value.size()};
}
inline std::string Copy(package_abi::StringView value) {
    return value.Data ? std::string(value.Data, value.Size) : std::string{};
}
inline bool InjectFailure(std::string_view stage) noexcept {
    const auto* configured =
        std::getenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
    return configured != nullptr && configured == stage;
}


inline bool RemoveDirectoryContents(int directory, std::string_view preserve = {}) noexcept {
    const int scan = ::dup(directory);
    if (scan < 0) return false;
    DIR* entries = ::fdopendir(scan);
    if (entries == nullptr) {
        ::close(scan);
        return false;
    }
    bool removed = true;
    while (removed) {
        errno = 0;
        const auto* entry = ::readdir(entries);
        if (entry == nullptr) {
            removed = errno == 0;
            break;
        }
        const std::string_view name(entry->d_name);
        if (name == "." || name == ".." || name == preserve) continue;
        struct stat metadata {};
        if (::fstatat(directory, entry->d_name, &metadata,
                      AT_SYMLINK_NOFOLLOW) != 0) {
            removed = false;
        } else if (S_ISDIR(metadata.st_mode)) {
            const int child = ::openat(directory, entry->d_name,
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child < 0) {
                removed = false;
            } else {
                removed = RemoveDirectoryContents(child);
                if (::close(child) != 0) removed = false;
                if (removed && ::unlinkat(directory, entry->d_name,
                                          AT_REMOVEDIR) != 0) removed = false;
            }
        } else if (::unlinkat(directory, entry->d_name, 0) != 0) {
            removed = false;
        }
    }
    if (::closedir(entries) != 0) removed = false;
    return removed;
}


struct TemporaryJsonFile final {
    int Descriptor;
    const std::string& Path;
    ~TemporaryJsonFile() {
        if (Descriptor >= 0) ::close(Descriptor);
        ::unlink(Path.c_str());
    }
};


inline bool PathWithin(const std::filesystem::path& root,
                const std::filesystem::path& path) {
    auto part = path.begin();
    for (const auto& expected : root) {
        if (part == path.end() || *part != expected) return false;
        ++part;
    }
    return true;
}

constexpr std::string_view PendingPluginMarker = ".tye-install-pending";
constexpr std::string_view RetiredPluginMarker = ".tye-retire-pending";

inline bool ResolvePackageLock(const std::filesystem::path& root,const std::string& logical,
    std::filesystem::path& output,tye::abi::ModuleError* error) {
    std::error_code io;
    const bool exists=std::filesystem::exists(root/logical,io);
    if(io){tye::abi::SetModuleError(error,"project.package_lock_path_invalid","Cannot inspect the package lock path.");return false;}
    if(exists) {
        if(!ResolveExisting(root,logical,output,error,"project.package_lock_path_invalid"))return false;
        if(!std::filesystem::is_regular_file(output)){tye::abi::SetModuleError(error,"project.package_lock_path_invalid","A package lock must be a regular file.");return false;}
        return true;
    }
    return ResolveCreatable(root,logical,output,error,"project.package_lock_path_invalid");
}

struct PackageRollback final {
    const char* Path = nullptr;

    ~PackageRollback() {
        if (Path == nullptr) return;
        const int directory = ::open(Path,
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (directory >= 0) {
            if (!RemoveDirectoryContents(directory) || ::rmdir(Path) != 0) {
                const int marker = ::openat(directory, PendingPluginMarker.data(),
                    O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (marker >= 0) ::close(marker);
            }
            ::close(directory);
        }
    }
};

class PluginInstallLock final {
public:
    PluginInstallLock() = default;
    PluginInstallLock(const PluginInstallLock&) = delete;
    PluginInstallLock& operator=(const PluginInstallLock&) = delete;
    ~PluginInstallLock() {
        if (_fd >= 0) {
            ::flock(_fd, LOCK_UN);
            ::close(_fd);
        }
    }

    bool Acquire(const std::filesystem::path& projectRoot,
                 tye::abi::ModuleError* error, bool shared=false) {
        std::filesystem::path path;
        if(!ResolvePackageLock(projectRoot,std::string(tye::project::layout::PackageCache)+"/.tye-install.lock",path,error))return false;
        std::filesystem::create_directories(path.parent_path());
        _fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (_fd < 0 || ::flock(_fd, shared?LOCK_SH:LOCK_EX) != 0) {
            tye::abi::SetModuleError(error, "project.plugin_install_lock_failed",
                "Could not acquire the project plugin installation lock.");
            return false;
        }
        return true;
    }

private:
    int _fd = -1;
};

class PackageUse final {
    int _fd=-1;
public:
    PackageUse()=default;
    ~PackageUse(){if(_fd>=0)::close(_fd);}
    PackageUse(const PackageUse&)=delete;
    bool Acquire(const std::filesystem::path& root,std::string_view id,bool exclusive,
        tye::abi::ModuleError* error) {
        if(!ValidPluginId(id))return false;
        std::filesystem::path path;
        if(!ResolvePackageLock(root,std::string(tye::project::layout::PackageCache)+"/.tye-use-"+std::string(id)+".lock",path,error))return false;
        std::filesystem::create_directories(path.parent_path());
        _fd=::open(path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
        if(_fd<0 || ::flock(_fd,(exclusive?LOCK_EX:LOCK_SH)|LOCK_NB)!=0) {
            tye::abi::SetModuleError(error,"project.package_in_use","Close sessions using this package before updating or uninstalling it.");return false;
        }
        return true;
    }
};

inline bool CheckPackageMutation(const std::filesystem::path& root,const std::string& id,
    const std::unordered_map<std::string,PluginPackage>& installed,
    const std::optional<PluginPackage>& replacement,tye::abi::ModuleError* error) {
    for(const auto& [consumer,package]:installed) {
        if(consumer==id)continue;
        const auto dependency=package.Dependencies.find(id);
        if(dependency!=package.Dependencies.end() && (!replacement || dependency->second!=replacement->Version)) {
            tye::abi::SetModuleError(error,"project.package_dependency_in_use","An installed package requires this exact dependency version.");return false;
        }
    }
    Json::Object project;std::string failure,code,defaultProfile;
    if(!LoadObject(root/".tye/project.json",project,failure,code) || !RequiredString(project,"defaultLaunchProfile",defaultProfile))return false;
    std::set<std::filesystem::path> profiles;
    std::filesystem::path primary;
    if(!ResolveExisting(root,defaultProfile,primary,error,"project.profile_path_invalid"))return false;
    profiles.insert(primary);
    const auto directory=root/".tye/Profiles";
    if(std::filesystem::is_symlink(directory)) {
        tye::abi::SetModuleError(error,"project.package_profiles_invalid","Project profile directories cannot be symlinks.");return false;
    }
    if(std::filesystem::exists(directory)) {
        std::size_t count=0;
        for(const auto& entry:std::filesystem::recursive_directory_iterator(directory)) {
            if(++count>4096 || entry.is_symlink()) {
                tye::abi::SetModuleError(error,"project.package_profiles_invalid","Project profile inventory exceeds capacity or contains a symlink.");return false;
            }
            if(entry.is_regular_file() && entry.path().extension()==".json")profiles.insert(entry.path());
        }
    }
    for(const auto& path:profiles) {
        Json::Object profile;
        std::filesystem::path approved;
        if(!ResolveExisting(root,path.lexically_relative(root).generic_string(),approved,error,"project.profile_path_invalid") || !LoadObject(approved,profile,failure,code)) {
            tye::abi::SetModuleError(error,"project.package_profiles_invalid",failure);return false;
        }
        if(!Find(profile,"enabledPlugins"))continue;
        std::vector<PackageSelection> selections;
        if(!ResolveSelections(profile,installed,selections,error))return false;
        if(std::any_of(selections.begin(),selections.end(),[&](const auto& s){return s.Id==id;})) {
            tye::abi::SetModuleError(error,"project.package_enabled","Disable this package and its dependants in project profiles before mutation.");return false;
        }
    }
    return true;
}

inline bool MarkPendingPlugin(const std::filesystem::path& directory,
                       tye::abi::ModuleError* error, bool retire = false) {
    const auto path = directory / (retire ? RetiredPluginMarker : PendingPluginMarker);
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
            "Could not record the pending plugin installation.");
        return false;
    }
    const bool durable = ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    if (!durable || !closed) {
        tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
            "Could not persist the pending plugin installation.");
        return false;
    }
    return true;
}

inline bool RemoveRetiredPlugin(const std::filesystem::path& packageRoot,
                               const std::string& directoryName) noexcept {
    const int parent = ::open(packageRoot.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) return false;
    const int child = ::openat(parent, directoryName.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    bool removed = false;
    if (child >= 0) {
        struct stat marker{};
        if (::fstatat(child, RetiredPluginMarker.data(), &marker, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(marker.st_mode) && RemoveDirectoryContents(child, RetiredPluginMarker) &&
            ::unlinkat(child, RetiredPluginMarker.data(), 0) == 0) {
            removed = ::unlinkat(parent, directoryName.c_str(), AT_REMOVEDIR) == 0;
            if (!removed) {
                const int retry = ::openat(child, RetiredPluginMarker.data(),
                    O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (retry >= 0) ::close(retry);
            }
        }
        ::close(child);
    }
    ::close(parent);
    return removed;
}

inline bool RecoverPendingPlugins(
    const std::filesystem::path& root,
    const std::unordered_map<std::string, PluginPackage>& installed,
    tye::abi::ModuleError* error) {
    const auto packagesRoot = root / tye::project::layout::Packages;
    std::error_code ioError;
    if (!std::filesystem::exists(packagesRoot, ioError)) {
        if (ioError) {
            tye::abi::SetModuleError(error, "project.plugin_recovery_failed",
                "Could not inspect the project plugin package directory: " +
                    ioError.message());
            return false;
        }
        return true;
    }
    std::unordered_set<std::string> referenced;
    for (const auto& [id, package] : installed) {
        (void)id;
        referenced.insert(std::filesystem::path(package.Manifest).parent_path().generic_string());
    }
    for (std::filesystem::directory_iterator it(packagesRoot, ioError), end;
         !ioError && it != end; it.increment(ioError)) {
        const auto status = it->symlink_status(ioError);
        if (ioError) break;
        if (!std::filesystem::is_directory(status)) continue;
        const auto name = it->path().filename().string();
        const bool temporary = name.starts_with(".tye-install-");
        const auto marker = it->path() / PendingPluginMarker;
        const bool marked = std::filesystem::is_regular_file(
            std::filesystem::symlink_status(marker, ioError));
        if (ioError == std::errc::no_such_file_or_directory) ioError.clear();
        if (ioError) break;
        const auto retirement = it->path() / RetiredPluginMarker;
        const bool retiring = std::filesystem::is_regular_file(
            std::filesystem::symlink_status(retirement, ioError));
        if (ioError == std::errc::no_such_file_or_directory) ioError.clear();
        if (ioError) break;
        if (!temporary && !marked && !retiring) continue;
        if (referenced.contains(name)) {
            if (marked) {
                std::error_code cleanupError;
                std::filesystem::remove(marker, cleanupError);
            }
            if (retiring) std::filesystem::remove(retirement, ioError);
            continue;
        }
        if (retiring) {
            if (!RemoveRetiredPlugin(packagesRoot, name)) {
                tye::abi::SetModuleError(error, "project.plugin_recovery_failed",
                    "Could not remove the retired package directory.");
                return false;
            }
            continue;
        }
        std::filesystem::path recoverySentinel;
        if (!ResolveCreatable(root, ".tye/Backups/Packages/.tye-recovery-sentinel",
                              recoverySentinel, error,
                              "project.plugin_recovery_path_invalid")) return false;
        std::filesystem::create_directories(recoverySentinel.parent_path(), ioError);
        if (ioError) break;
        const auto destination = recoverySentinel.parent_path() / name;
        if (std::filesystem::exists(destination, ioError) || ioError) {
            tye::abi::SetModuleError(error, "project.plugin_recovery_conflict",
                "A recovered plugin package already has the same directory name.");
            return false;
        }
        std::filesystem::rename(it->path(), destination, ioError);
        if (ioError) break;
    }
    if (ioError) {
        tye::abi::SetModuleError(error, "project.plugin_recovery_failed",
            "Could not recover a pending plugin package: " + ioError.message());
        return false;
    }
    return true;
}

inline bool CopyPluginPackage(const std::filesystem::path& source,
                       const std::filesystem::path& target,
                       tye::abi::ModuleError* error) {
    std::uintmax_t totalBytes = 0;
    std::size_t entries = 0;
    std::error_code ioError;
    for (std::filesystem::recursive_directory_iterator it(source, ioError), end;
         !ioError && it != end; it.increment(ioError)) {
        if (++entries > 8192) {
            tye::abi::SetModuleError(error, "project.plugin_package_limit",
                "A local plugin package has too many entries.");
            return false;
        }
        const auto status = it->symlink_status(ioError);
        if (ioError || std::filesystem::is_symlink(status) ||
            (!std::filesystem::is_directory(status) &&
             !std::filesystem::is_regular_file(status))) {
            tye::abi::SetModuleError(error, "project.plugin_package_invalid",
                "A local plugin package contains a symlink or unsupported entry.");
            return false;
        }
        const auto destination = target / it->path().lexically_relative(source);
        if (std::filesystem::is_directory(status)) {
            std::filesystem::create_directory(destination, ioError);
        } else {
            const auto size = it->file_size(ioError);
            if (ioError || size > (8ull << 30) - totalBytes) {
                tye::abi::SetModuleError(error, "project.plugin_package_limit",
                    "A local plugin package exceeds the supported size.");
                return false;
            }
            totalBytes += size;
            std::filesystem::copy_file(it->path(), destination,
                                       std::filesystem::copy_options::none,
                                       ioError);
        }
        if (ioError) break;
    }
    if (ioError) {
        tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
            "A local plugin package could not be copied: " + ioError.message());
        return false;
    }
    return true;
}

inline bool WritePluginCatalog(
    const std::filesystem::path& catalogPath,
    const std::optional<std::string>& original,
    std::string_view content,
    tye::abi::ModuleError* error) {
    std::filesystem::create_directories(catalogPath.parent_path());
    auto pattern = catalogPath.string() + ".tye-install-XXXXXX";
    const int fd = ::mkstemp(pattern.data());
    if (fd < 0) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_write_failed",
            "Could not stage the installed plugin catalog.");
        return false;
    }
    TemporaryJsonFile temporary{fd, pattern};
    bool written = true;
    for (std::size_t offset = 0; offset < content.size();) {
        const auto count = ::write(fd, content.data() + offset,
                                   content.size() - offset);
        if (count > 0) offset += static_cast<std::size_t>(count);
        else if (count < 0 && errno == EINTR) continue;
        else { written = false; break; }
    }
    if (written && !InjectFailure("plugin_catalog_write")) {
        while (::fsync(fd) != 0) {
            if (errno != EINTR) { written = false; break; }
        }
    } else {
        written = false;
    }
    if (::close(fd) != 0) written = false;
    temporary.Descriptor = -1;
    if (!written || InjectFailure("plugin_catalog_replace")) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_write_failed",
            "Could not finish the installed plugin catalog.");
        return false;
    }
    std::error_code existsError;
    const bool exists = std::filesystem::exists(catalogPath, existsError);
    auto current = exists ? tye::ReadJsonInput(catalogPath)
                          : tye::Result<std::string>::Success({});
    if (existsError || (exists != original.has_value()) || !current ||
        (original && current.Value() != *original)) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_changed",
            "The installed plugin catalog changed during installation.");
        return false;
    }
    std::error_code renameError;
    std::filesystem::rename(pattern, catalogPath, renameError);
    if (renameError) {
        tye::abi::SetModuleError(error, "project.plugin_catalog_write_failed",
            "Could not publish the installed plugin catalog: " + renameError.message());
        return false;
    }
    return true;
}

std::uint32_t InstallPackage(
    void* context, package_abi::StringView projectRoot,
    package_abi::StringView packageRoot,
    tye::abi::ModuleError* error, const std::string* expectedVersion=nullptr) noexcept {
    try {
        if (context == nullptr || projectRoot.Data == nullptr ||
            packageRoot.Data == nullptr || projectRoot.Size == 0 ||
            packageRoot.Size == 0) {
            tye::abi::SetModuleError(error, "project.plugin_install_invalid",
                "A local plugin installation requires project and package roots.");
            return 0;
        }
        const auto requestedRoot = std::filesystem::path(Copy(projectRoot));
        const auto requestedPackage = std::filesystem::path(Copy(packageRoot));
        if (!requestedRoot.is_absolute() || !requestedPackage.is_absolute()) {
            tye::abi::SetModuleError(error, "project.plugin_install_invalid",
                "Project and plugin package roots must be absolute directories.");
            return 0;
        }
        auto rootResult = tye::project::CanonicalizeApprovedRoot(requestedRoot);
        auto packageResult = tye::project::CanonicalizeApprovedRoot(requestedPackage);
        if (!rootResult || !packageResult) {
            tye::abi::SetModuleError(error, "project.plugin_install_invalid",
                "Project and plugin package roots must exist.");
            return 0;
        }
        const auto& root = rootResult.Value();
        const auto& source = packageResult.Value();
        std::filesystem::path projectManifest;
        if (!ResolveExisting(root, ".tye/project.json", projectManifest, error,
                             "project.manifest_path_invalid")) return 0;
        Json::Object projectDescriptor;
        std::string failure, code;
        std::string projectId, projectName, defaultProfile;
        if (!LoadObject(projectManifest, projectDescriptor, failure, code) ||
            !Schema(projectDescriptor, 1.0) ||
            !Only(projectDescriptor, {"schemaVersion", "id", "name",
                                      "defaultLaunchProfile", "cacheRoot",
                                      "retainHistory", "sourceRoot"}) ||
            !RequiredString(projectDescriptor, "id", projectId) ||
            !RequiredString(projectDescriptor, "name", projectName) ||
            !RequiredString(projectDescriptor, "defaultLaunchProfile",
                            defaultProfile) ||
            (Find(projectDescriptor, "retainHistory") != nullptr &&
             Find(projectDescriptor, "retainHistory")->AsBool() == nullptr)) {
            tye::abi::SetModuleError(error, "project.manifest_invalid",
                failure.empty() ? "The destination has no valid project manifest."
                                : failure);
            return 0;
        }
        std::filesystem::path packageSentinel;
        if (!ResolveCreatable(root, "Source/Assets/Packages/.tye-install-sentinel",
                              packageSentinel, error,
                              "project.plugin_package_path_invalid")) return 0;
        const auto packagesRoot = packageSentinel.parent_path();
        if (PathWithin(packagesRoot, source) || PathWithin(source, packagesRoot)) {
            tye::abi::SetModuleError(error, "project.plugin_install_invalid",
                "Plugin source and installation directories cannot contain one another.");
            return 0;
        }
        std::filesystem::path sourceManifest;
        if (!ResolveExisting(source, "plugin.json", sourceManifest, error,
                             "project.plugin_manifest_path_invalid")) return 0;
        Json::Object descriptor;
        failure.clear();
        code.clear();
        if (!LoadObject(sourceManifest, descriptor, failure, code)) {
            tye::abi::SetModuleError(error, "project.plugin_manifest_invalid",
                failure.empty() ? "The plugin manifest is invalid." : failure);
            return 0;
        }
        PluginPackage package;
        if (!ParsePluginPackage(descriptor, package, error)) return 0;
        std::string originalDescriptor;
        AppendJson(originalDescriptor, Json(descriptor));
        if (!package.SourceRoot.empty()) {
            std::filesystem::path content;
            if (!ResolveExisting(source, package.SourceRoot, content, error, "project.plugin_content_invalid") ||
                !std::filesystem::is_directory(content)) return 0;
        }

        std::error_code ioError;
        std::filesystem::create_directories(packagesRoot, ioError);
        if (ioError) {
            tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
                "The project plugin directory could not be created.");
            return 0;
        }
        PluginInstallLock installLock;
        if (!installLock.Acquire(root, error)) return 0;
        Json::Object catalog;
        std::unordered_map<std::string, PluginPackage> installed;
        if (!ReadCatalog(root, true, catalog, installed, error)) return 0;
        if (!RecoverPendingPlugins(root, installed, error)) return 0;
        if (!expectedVersion && installed.contains(package.Id)) {
            tye::abi::SetModuleError(error, "project.plugin_already_installed",
                "A plugin with this stable id is already installed.");
            return 0;
        }
        PackageUse use;
        if(expectedVersion) {
            const auto previous=installed.find(package.Id);
            if(previous==installed.end() || previous->second.Version!=*expectedVersion) {
                tye::abi::SetModuleError(error,"project.package_version_stale","The installed package version changed.");return 0;
            }
            if (IsSharedPackage(previous->second.Manifest)) {
                tye::abi::SetModuleError(error, "project.shared_package_read_only",
                    "This package is managed by Hub. Import a project-owned version to edit it.");
                return 0;
            }
            if(!use.Acquire(root,package.Id,true,error) || !CheckPackageMutation(root,package.Id,installed,package,error))return 0;
        }
        std::filesystem::path catalogPath;
        if (!ResolvePluginCatalogPath(root, catalogPath, error)) return 0;
        std::optional<std::string> originalCatalog;
        if (std::filesystem::exists(catalogPath, ioError)) {
            auto content = tye::ReadJsonInput(catalogPath);
            if (!content) {
                tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
                    content.GetError().Message());
                return 0;
            }
            originalCatalog = std::move(content).Value();
        }
        if (ioError) {
            tye::abi::SetModuleError(error, "project.plugin_catalog_invalid",
                "The plugin catalog could not be inspected.");
            return 0;
        }
        std::filesystem::path finalDirectory;
        auto pattern = (packagesRoot / ".tye-install-XXXXXX").string();
        PackageRollback rollback;
        if (::mkdtemp(pattern.data()) == nullptr) {
            tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
                "A temporary plugin directory could not be created.");
            return 0;
        }
        rollback.Path = pattern.c_str();
        const std::filesystem::path temporaryDirectory(pattern);
        if (!CopyPluginPackage(source, temporaryDirectory, error)) return 0;
        if (!MarkPendingPlugin(temporaryDirectory, error)) return 0;
        Json::Object copiedDescriptor;
        failure.clear();
        code.clear();
        PluginPackage copiedPackage;
        std::string copiedDescriptorText;
        const bool copied = LoadObject(temporaryDirectory / "plugin.json", copiedDescriptor, failure, code);
        if (copied) AppendJson(copiedDescriptorText, Json(copiedDescriptor));
        if (!copied || copiedDescriptorText != originalDescriptor ||
            !ParsePluginPackage(copiedDescriptor, copiedPackage, error) ||
            copiedPackage.Id != package.Id || copiedPackage.Version != package.Version) {
            if (error != nullptr && error->Code[0] == '\0')
                tye::abi::SetModuleError(error, "project.plugin_package_changed",
                    "The plugin manifest changed while the package was copied.");
            return 0;
        }
        const auto suffix = temporaryDirectory.filename().string().substr(
            sizeof(".tye-install-") - 1);
        finalDirectory = packagesRoot / (package.Id + "-" + suffix);
        const auto finalMarker = finalDirectory / PendingPluginMarker;
        if (std::filesystem::exists(finalDirectory, ioError) || ioError) {
            tye::abi::SetModuleError(error, "project.plugin_package_conflict",
                "The destination plugin package already exists.");
            return 0;
        }
        std::filesystem::rename(temporaryDirectory, finalDirectory, ioError);
        if (ioError) {
            tye::abi::SetModuleError(error, "project.plugin_package_copy_failed",
                "The plugin package could not be published.");
            return 0;
        }
        rollback.Path = finalDirectory.c_str();
        const auto relativeManifest =
            (finalDirectory / "plugin.json").lexically_relative(packagesRoot)
                .generic_string();
        Json::Object entry;
        entry.emplace("manifest", Json(relativeManifest));
        auto* entries = catalog.at("plugins").AsArray();
        if(expectedVersion) {
            const auto oldManifest=installed.at(package.Id).Manifest;
            const auto oldDirectory=(root/tye::project::layout::Packages/oldManifest).parent_path();
            const auto* history = Find(projectDescriptor, "retainHistory");
            const bool retain = history && *history->AsBool();
            if (!MarkPendingPlugin(oldDirectory, error, !retain)) return 0;
            std::erase_if(*entries,[&](const Json& item){std::string manifest;return item.AsObject() && RequiredString(*item.AsObject(),"manifest",manifest) && manifest==oldManifest;});
        }
        entries->emplace_back(std::move(entry));
        std::string updatedCatalog;
        AppendJson(updatedCatalog, Json(std::move(catalog)));
        if (!WritePluginCatalog(catalogPath, originalCatalog, updatedCatalog,
                                error)) return 0;
        rollback.Path = nullptr;
        std::filesystem::remove(finalMarker, ioError);
        // Catalog publication is the commit. Keep old package recovery owned
        // by the same pending marker protocol if cleanup cannot finish now.
        if(expectedVersion) {
            installed[package.Id]=package;installed[package.Id].Manifest=relativeManifest;
            static_cast<void>(RecoverPendingPlugins(root,installed,error));
        }
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.plugin_install_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.plugin_install_failed",
            "A local plugin package could not be installed.");
        return 0;
    }
}

inline std::uint32_t InstallLocalPlugin(void* context,package_abi::StringView root,
    package_abi::StringView source,tye::abi::ModuleError* error) noexcept {
    return InstallPackage(context,root,source,error);
}
inline std::uint32_t UpdateLocalPackage(void* context,package_abi::StringView root,
    package_abi::StringView source,package_abi::StringView version,tye::abi::ModuleError* error) noexcept {
    try {const auto expected=Copy(version);if(expected.empty())return 0;return InstallPackage(context,root,source,error,&expected);}
    catch(...){tye::abi::SetModuleError(error,"project.package_update_failed","Package update failed before publication.");return 0;}
}
inline std::uint32_t UninstallPackage(void* context,package_abi::StringView requestedRoot,
    package_abi::StringView requestedId,package_abi::StringView requestedVersion,tye::abi::ModuleError* error) noexcept {
    try {
        if(!context)return 0;
        auto resolved=tye::project::CanonicalizeApprovedRoot(std::filesystem::path(Copy(requestedRoot)));
        if(!resolved)return 0;
        const auto root=resolved.Value();const auto id=Copy(requestedId),version=Copy(requestedVersion);
        if(!ValidPluginId(id) || version.empty())return 0;
        PluginInstallLock lock;if(!lock.Acquire(root,error))return 0;
        Json::Object catalog;std::unordered_map<std::string,PluginPackage> packages;
        if(!ReadCatalog(root,false,catalog,packages,error) || !RecoverPendingPlugins(root,packages,error))return 0;
        const auto found=packages.find(id);
        if(found==packages.end() || found->second.Version!=version) {
            tye::abi::SetModuleError(error,"project.package_version_stale","The installed package version changed.");return 0;
        }
        PackageUse use;
        if(!use.Acquire(root,id,true,error) || !CheckPackageMutation(root,id,packages,std::nullopt,error))return 0;
        Json::Object project;
        std::string failure, code;
        if (!LoadObject(root / ".tye/project.json", project, failure, code)) return 0;
        const auto* history = Find(project, "retainHistory");
        if (history && !history->AsBool()) {
            tye::abi::SetModuleError(error, "project.manifest_invalid", "retainHistory must be a boolean.");
            return 0;
        }
        const bool retain = history && *history->AsBool();
        const auto manifest=found->second.Manifest;
        const auto path=root/tye::project::layout::PackageCatalog;auto original=tye::ReadJsonInput(path);
        if (!original || (!IsSharedPackage(manifest) && !MarkPendingPlugin(
                (root / tye::project::layout::Packages / manifest).parent_path(), error, !retain))) return 0;
        std::erase_if(*catalog.at("plugins").AsArray(),[&](const Json& item){std::string text;return item.AsObject() && RequiredString(*item.AsObject(),"manifest",text) && text==manifest;});
        std::string updated;AppendJson(updated,Json(catalog));
        if(!WritePluginCatalog(path,original.Value(),updated,error))return 0;
        packages.erase(id);static_cast<void>(RecoverPendingPlugins(root,packages,error));return 1;
    }catch(const std::exception& failure){tye::abi::SetModuleError(error,"project.package_uninstall_failed",failure.what());return 0;}
    catch(...){tye::abi::SetModuleError(error,"project.package_uninstall_failed","Package removal failed before publication.");return 0;}
}

std::uint32_t ListInstalledPlugins(
    void* context, package_abi::StringView projectRoot,
    package_abi::PackageSink* sink,
    tye::abi::ModuleError* error) noexcept {
    try {
        if (context == nullptr || projectRoot.Data == nullptr ||
            projectRoot.Size == 0 || sink == nullptr ||
            sink->StructSize < sizeof(*sink) || sink->Reserved != 0 ||
            sink->Context == nullptr || sink->AddPlugin == nullptr) {
            tye::abi::SetModuleError(error, "project.plugin_list_invalid",
                "A plugin listing needs a project root and complete sink.");
            return 0;
        }
        const auto requestedRoot = std::filesystem::path(Copy(projectRoot));
        if (!requestedRoot.is_absolute()) {
            tye::abi::SetModuleError(error, "project.plugin_list_invalid",
                "A plugin listing needs an absolute project root.");
            return 0;
        }
        auto canonical = tye::project::CanonicalizeApprovedRoot(requestedRoot);
        if (!canonical) {
            tye::abi::SetModuleError(error, "project.plugin_list_invalid",
                canonical.GetError().Message());
            return 0;
        }
        std::filesystem::path projectManifest;
        if (!ResolveExisting(canonical.Value(), ".tye/project.json", projectManifest,
                             error, "project.manifest_path_invalid")) return 0;
        PluginInstallLock installLock;
        if(!installLock.Acquire(canonical.Value(),error))return 0;
        std::vector<PluginPackage> snapshot;
        {
            Json::Object catalog;
            std::unordered_map<std::string, PluginPackage> packages;
            if (!ReadCatalog(canonical.Value(), true, catalog,
                                      packages, error)) return 0;
            if (!RecoverPendingPlugins(canonical.Value(), packages, error)) return 0;
            snapshot.reserve(packages.size());
            for (auto& [id, package] : packages)
                snapshot.push_back(std::move(package));
        }
        std::sort(snapshot.begin(), snapshot.end(),
                  [](const PluginPackage& first, const PluginPackage& second) {
                      return first.Id < second.Id;
                  });
        for (const auto& package : snapshot) {
            const package_abi::PackageInfoView view{
                sizeof(package_abi::PackageInfoView), 0,
                View(package.Id), View(package.Version), View(package.Manifest)};
            if (sink->AddPlugin(sink->Context, &view, error) == 0) return 0;
        }
        return 1;
    } catch (const std::exception& exception) {
        tye::abi::SetModuleError(error, "project.plugin_list_failed", exception.what());
        return 0;
    } catch (...) {
        tye::abi::SetModuleError(error, "project.plugin_list_failed",
            "Could not list installed plugins.");
        return 0;
    }
}


} // namespace tye::package::detail

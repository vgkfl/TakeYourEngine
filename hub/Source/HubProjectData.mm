#include "HubProjectData.hpp"

#import <Foundation/Foundation.h>

#include <fstream>
#include <algorithm>
#include <map>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

namespace tye::hub {
namespace layout = tye::project::layout;
namespace {

void SetFailureMessage(std::string& error, const char* message) noexcept {
    try {
        error = message;
    } catch (...) {
        error.clear();
    }
}

NSString* String(const std::string& value) {
    return [NSString stringWithUTF8String:value.c_str()];
}

std::string Utf8(NSString* value) {
    return value ? std::string(value.UTF8String) : std::string{};
}

NSDictionary* ReadObject(const std::filesystem::path& path) {
    // Measure and read one opened file. Never allocate its complete contents
    // before enforcing the metadata limit, and reject growth while reading.
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return nil;
    const auto size = input.tellg();
    if (size < 0 || size > 1024 * 1024) return nil;
    std::string contents(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if ((!contents.empty() && !input.read(contents.data(), size)) ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) return nil;
    NSData* bytes = [NSData dataWithBytes:contents.data() length:contents.size()];
    id parsed = [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil];
    return [parsed isKindOfClass:[NSDictionary class]] ? parsed : nil;
}

NSString* Field(NSDictionary* object, NSString* key) {
    id value = object[key];
    return [value isKindOfClass:[NSString class]] ? value : nil;
}

bool LocalProjectPath(const std::filesystem::path& root, NSString* value) {
    if (!value || !value.length) return false;
    const std::filesystem::path relative(Utf8(value));
    if (relative.is_absolute() || relative.empty()) return false;
    for (const auto& component : relative)
        if (component == ".." || component == ".") return false;
    std::error_code error;
    auto current = root;
    for (const auto& part : relative) {
        current /= part;
        if (std::filesystem::is_symlink(current, error) || error) return false;
    }
    return std::filesystem::is_regular_file(current, error) && !error;
}

bool LocalModulePackage(const std::filesystem::path& root,
                        NSString* manifest) {
    if (!LocalProjectPath(root, manifest)) return false;
    const auto relative = std::filesystem::path(Utf8(manifest));
    NSDictionary* package = ReadObject(root / relative);
    NSString* binary = Field(package, @"binary");
    if (!binary || !binary.length) return false;
    return LocalProjectPath(root, String(
        (relative.parent_path() / Utf8(binary)).string()));
}

bool WriteObject(const std::filesystem::path& path, NSDictionary* object,
                 std::string& error) {
    NSError* failure = nil;
    NSData* bytes = [NSJSONSerialization dataWithJSONObject:object
        options:NSJSONWritingPrettyPrinted error:&failure];
    if (!bytes || ![bytes writeToFile:String(path.string()) atomically:YES]) {
        error = failure ? Utf8(failure.localizedDescription) :
            "Could not write project metadata.";
        return false;
    }
    return true;
}

bool AddPackageResources(NSMutableDictionary* profile, const std::filesystem::path& package,
                         const std::string& reference, std::string& error) {
    NSDictionary* registration = ReadObject(package / "Source/Registration.generated.json");
    NSDictionary* addition = registration[@"resources"];
    if (![addition isKindOfClass:[NSDictionary class]]) {
        error = "The package has no generated resource registration: " + package.filename().string();
        return false;
    }
    NSMutableDictionary* resources = [profile[@"resources"] mutableCopy];
    if (!resources) return false;
    for (NSString* group in @[@"dataCatalogs", @"importers", @"representations"]) {
        NSMutableArray* entries = [resources[group] mutableCopy] ?: [NSMutableArray array];
        for (NSDictionary* value in addition[group]) {
            NSMutableDictionary* copy = [value mutableCopy];
            if (NSString* library = Field(copy, @"library"))
                copy[@"library"] = String(reference + "/Binaries/" + Utf8(library));
            [entries addObject:copy];
        }
        resources[group] = entries;
    }
    profile[@"resources"] = resources;
    return true;
}

bool ReadyAssetFolder(const std::filesystem::path& releaseModules, std::string_view folder) {
    const auto directory = std::filesystem::path(folder);
    if (!tye::project::ValidateLogicalPath(folder) || directory.has_parent_path()) return false;
    const auto prefix = "Assets/" + std::string(folder) + "/";
    const auto descriptor = prefix + "asset.json";
    if (!LocalProjectPath(releaseModules, String(descriptor))) return false;
    NSDictionary* document = ReadObject(releaseModules / descriptor);
    NSArray* sources = [document[@"sources"] isKindOfClass:[NSArray class]] ? document[@"sources"] : nil;
    if (![document[@"schemaVersion"] isEqual:@1] || !sources.count) return false;
    for (id value in sources) {
        if (![value isKindOfClass:[NSString class]]) return false;
        const auto source = Utf8(value);
        if (!tye::project::ValidateLogicalPath(source) ||
            !LocalProjectPath(releaseModules, String(prefix + source)) ||
            !LocalProjectPath(releaseModules, String(prefix + source + ".tyeasset"))) return false;
    }
    return true;
}

bool ConnectDefaultFbxFolders(const std::filesystem::path& projectRoot,
                              const std::filesystem::path& releaseModules,
                              NSMutableArray* packageEntries, std::string& error) {
    const auto assetRoot = releaseModules / "Assets";
    if (!std::filesystem::exists(assetRoot)) return true;
    std::vector<std::string> folders;
    for (const auto& entry : std::filesystem::directory_iterator(assetRoot)) {
        const auto folder = entry.path().filename().generic_string();
        if (!ReadyAssetFolder(releaseModules, folder)) {
            error = "The Hub release contains an incomplete asset folder: " + folder;
            return false;
        }
        folders.push_back(folder);
    }
    if (folders.empty()) return true;
    std::sort(folders.begin(), folders.end());
    NSMutableArray* assets = [NSMutableArray array];
    for (const auto& folder : folders) [assets addObject:String(folder)];
    NSDictionary* descriptor = ReadObject(releaseModules / "Packages/Fbx/plugin.json");
    NSMutableDictionary* project = [ReadObject(projectRoot / layout::Manifest) mutableCopy];
    NSMutableDictionary* profile = [ReadObject(projectRoot / layout::Profile) mutableCopy];
    NSMutableDictionary* world = [ReadObject(projectRoot / layout::DefaultWorld) mutableCopy];
    if (!descriptor || !project || !profile || !world ||
        !AddPackageResources(profile, releaseModules / "Packages/Fbx", "shared:Packages/Fbx", error)) {
        if (error.empty()) error = "The Hub release has no complete FBX package.";
        return false;
    }
    [packageEntries addObject:@{@"manifest": @"shared:Packages/Fbx/plugin.json", @"descriptor": descriptor}];
    project[@"sharedAssets"] = assets;
    profile[@"enabledPlugins"] = [profile[@"enabledPlugins"] arrayByAddingObject:
        @{@"id": @"tye.package.fbx", @"worlds": @[@"main"]}];
    profile[@"modules"] = [profile[@"modules"] arrayByAddingObject:
        @{@"manifest": @"shared:Packages/Fbx/Binaries/tye_fbx_views.dylib.manifest.json", @"watch": @NO}];
    world[@"install"] = [world[@"install"] arrayByAddingObject:@"tye.fbx.views"];
    return WriteObject(projectRoot / layout::Manifest, project, error) &&
        WriteObject(projectRoot / layout::Profile, profile, error) &&
        WriteObject(projectRoot / layout::DefaultWorld, world, error);
}

}  // namespace

bool ReadProjectMetadata(const std::filesystem::path& path,
                         ProjectMetadata& result) noexcept {
    @autoreleasepool {
        try {
            NSDictionary* object = ReadObject(path);
            NSString* identifier = Field(object, @"id");
            NSString* name = Field(object, @"name");
            NSString* profile = Field(object, @"defaultLaunchProfile");
            if (!identifier || !name || !profile || !identifier.length || !name.length ||
                !profile.length) return false;
            NSDictionary* hubSettings = ReadObject(
                path.parent_path() / "Settings" / "Hub.json");
            id templateValue = hubSettings[@"isTemplate"];
            result = {Utf8(identifier), Utf8(name), Utf8(profile),
                      [templateValue isKindOfClass:[NSNumber class]] &&
                          [templateValue boolValue]};
            return true;
        } catch (...) { return false; }
    }
}

bool SetProjectTemplate(const std::filesystem::path& path, bool enabled,
                        std::string& error) noexcept {
    @autoreleasepool {
        try {
            NSDictionary* project = ReadObject(path);
            if (!project || !Field(project, @"id") ||
                !Field(project, @"name") ||
                !Field(project, @"defaultLaunchProfile")) {
                error = "Invalid project metadata.";
                return false;
            }
            const auto settingsPath = path.parent_path() / "Settings" / "Hub.json";
            std::error_code filesystemError;
            std::filesystem::create_directories(settingsPath.parent_path(),
                                                filesystemError);
            if (filesystemError) {
                error = "Could not create project Editor settings: " +
                    filesystemError.message();
                return false;
            }
            NSDictionary* source = ReadObject(settingsPath);
            if (!source && std::filesystem::exists(settingsPath,
                                                    filesystemError)) {
                error = "Existing Hub project settings are invalid.";
                return false;
            }
            if (filesystemError) {
                error = "Could not inspect Hub project settings: " +
                    filesystemError.message();
                return false;
            }
            NSMutableDictionary* next = source ? [source mutableCopy] :
                [NSMutableDictionary dictionary];
            next[@"isTemplate"] = @(enabled);
            return WriteObject(settingsPath, next, error);
        } catch (...) {
            SetFailureMessage(error, "Could not update project template status.");
            return false;
        }
    }
}

bool InitializeProjectDirectories(const std::filesystem::path& root,
                                   std::string& error) noexcept {
    try {
        for (const auto* path : {layout::Assets, "Source/Assets/Editor", layout::Packages,
                "Source/Assets/Worlds", "Source/Engine/Data", "Source/Engine/Modules",
                "Source/Engine/Build", ".tye/Profiles", ".tye/Settings", ".tye/Schemas",
                ".tye/Index", layout::Cache, layout::Modules, ".tye/Logs", layout::User})
            std::filesystem::create_directories(root / path);
        return true;
    } catch (const std::exception& failure) {
        SetFailureMessage(error, failure.what());
        return false;
    } catch (...) {
        SetFailureMessage(error, "Could not initialize project directories.");
        return false;
    }
}

bool RewriteTemplateProject(const std::filesystem::path& sourceRoot,
                            const std::filesystem::path& projectRoot,
                            const std::string& projectId, const std::string& name,
                            std::string& error) noexcept {
    @autoreleasepool {
        try {
            const auto projectPath = projectRoot / layout::Manifest;
            NSDictionary* sourceProject = ReadObject(projectPath);
            NSString* launchProfile = Field(sourceProject, @"defaultLaunchProfile");
            NSDictionary* sourceProfile = launchProfile ?
                ReadObject(projectRoot / Utf8(launchProfile)) : nil;
            NSDictionary* sourceRuntimeObject = ReadObject(sourceRoot / layout::Runtime);
            NSDictionary* manager = sourceRuntimeObject ?
                sourceRuntimeObject[@"projectManager"] : nil;
            if (!sourceProject || !LocalProjectPath(projectRoot, launchProfile) ||
                !sourceProfile ||
                ![manager isKindOfClass:[NSDictionary class]] ||
                !Field(manager, @"manifest") ||
                ![sourceRuntimeObject[@"schemaVersion"] isEqual:@5] ||
                manager[@"projectRoot"]) {
                error = "Template project configuration is incomplete.";
                return false;
            }
            id moduleEntries = sourceProfile[@"modules"];
            if (![moduleEntries isKindOfClass:[NSArray class]]) {
                error = "Template profile has no module list.";
                return false;
            }
            if (!InitializeProjectDirectories(projectRoot, error)) return false;
            id worldEntries = sourceProfile[@"worlds"];
            if (![worldEntries isKindOfClass:[NSArray class]]) {
                error = "Template profile has no World list.";
                return false;
            }
            for (id world in (NSArray*)worldEntries) {
                if (![world isKindOfClass:[NSDictionary class]]) {
                    error = "Template profile contains an invalid World.";
                    return false;
                }
                id content = world[@"content"];
                if (content && (![content isKindOfClass:[NSString class]] ||
                        !LocalProjectPath(projectRoot, content))) {
                    error = "Template profile references missing World content.";
                    return false;
                }
            }
            std::map<std::filesystem::path, std::filesystem::path> staged;
            NSString* sharedStore = Field(sourceRuntimeObject, @"engineStore");
            const auto sharedReference = [&](NSString* value) {
                if (!sharedStore.length || ![value hasPrefix:@"shared:"]) return false;
                return bool(tye::project::ValidateLogicalPath(Utf8([value substringFromIndex:7])));
            };
            const auto copy = [&](NSString* value,
                                  std::filesystem::path relative = {}) -> NSString* {
                if (sharedReference(value)) return value;
                if (!LocalProjectPath(sourceRoot, value)) return nil;
                const auto from = sourceRoot / Utf8(value);
                if (relative.empty())
                    relative = std::filesystem::path(layout::Modules) / from.filename();
                const auto destination = projectRoot / relative;
                if (const auto it = staged.find(destination); it != staged.end())
                    return it->second == from ? String(relative.string()) : nil;
                std::filesystem::create_directories(destination.parent_path());
                std::filesystem::copy_file(from, destination);
                staged.emplace(destination, from);
                return String(relative.string());
            };
            const auto stageModule = [&](NSString* manifest) -> NSString* {
                if (sharedReference(manifest)) return manifest;
                if (!LocalModulePackage(sourceRoot, manifest)) return nil;
                NSDictionary* package = ReadObject(sourceRoot / Utf8(manifest));
                const auto binary = std::filesystem::path(Utf8(manifest)).parent_path() /
                    Utf8(Field(package, @"binary"));
                // Preserve the manifest's relative binary path, including subdirectories.
                if (!copy(String(binary.string()),
                          std::filesystem::path(layout::Modules) /
                              Utf8(Field(package, @"binary")))) return nil;
                return copy(manifest);
            };
            NSMutableArray* modules = [NSMutableArray array];
            for (id entry in (NSArray*)moduleEntries) {
                NSString* manifest = [entry isKindOfClass:[NSDictionary class]] ?
                    Field(entry, @"manifest") : nil;
                NSString* installed = manifest ? stageModule(manifest) : nil;
                if (!installed) {
                    error = "Template profile references a missing module package.";
                    return false;
                }
                NSMutableDictionary* next = [entry mutableCopy];
                next[@"manifest"] = installed;
                [modules addObject:next];
            }
            id resources = sourceProfile[@"resources"];
            NSMutableDictionary* nextResources = [resources isKindOfClass:[NSDictionary class]]
                ? [resources mutableCopy] : nil;
            if ([resources isKindOfClass:[NSDictionary class]]) {
                for (NSString* group in @[@"dataCatalogs", @"importers"]) {
                    id entries = resources[group];
                    if (!entries) continue;
                    if (![entries isKindOfClass:[NSArray class]]) {
                        error = "Template resources are invalid.";
                        return false;
                    }
                    NSMutableArray* nextEntries = [NSMutableArray array];
                    for (id entry in (NSArray*)entries) {
                        NSString* library =
                            [entry isKindOfClass:[NSDictionary class]] ?
                            Field(entry, @"library") : nil;
                        NSString* installed = library ? copy(library) : nil;
                        if (!installed) {
                            error = "Template references a missing resource library.";
                            return false;
                        }
                        NSMutableDictionary* next = [entry mutableCopy];
                        next[@"library"] = installed;
                        [nextEntries addObject:next];
                    }
                    nextResources[group] = nextEntries;
                }
            }
            NSString* managerManifest = stageModule(Field(manager, @"manifest"));
            if (!managerManifest) {
                error = "Template has no complete ProjectManager package.";
                return false;
            }
            NSMutableDictionary* project = [sourceProject mutableCopy];
            project[@"id"] = String(projectId);
            project[@"name"] = String(name);
            project[@"defaultLaunchProfile"] = String(layout::Profile);
            project[@"cacheRoot"] = String(layout::Cache);
            [project removeObjectForKey:@"isTemplate"];
            NSMutableDictionary* profile = [sourceProfile mutableCopy];
            profile[@"id"] = String(projectId + ".editor");
            profile[@"modules"] = modules;
            if (nextResources) profile[@"resources"] = nextResources;
            NSMutableDictionary* runtime = [sourceRuntimeObject mutableCopy];
            NSMutableDictionary* runtimeManager = [manager mutableCopy];
            runtimeManager[@"manifest"] = managerManifest;
            runtimeManager[@"launchProfile"] = String(layout::Profile);
            runtime[@"projectManager"] = runtimeManager;
            // Bundled templates live one level deeper than the new project.
            if (sharedStore.length && std::filesystem::path(Utf8(sharedStore)).is_relative()) {
                const auto store = (sourceRoot / Utf8(sharedStore)).lexically_normal();
                runtime[@"engineStore"] = String(store.lexically_relative(projectRoot).generic_string());
            }
            if (!WriteObject(projectPath, project, error) ||
                !WriteObject(projectRoot / layout::Profile, profile, error) ||
                !WriteObject(projectRoot / layout::Runtime, runtime, error) ||
                !SetProjectTemplate(projectPath, false, error)) return false;
            if (Utf8(launchProfile) != layout::Profile)
                std::filesystem::remove(projectRoot / Utf8(launchProfile));
            return true;
        } catch (...) {
            SetFailureMessage(error, "Could not rewrite template project configuration.");
            return false;
        }
    }
}

bool ReadModuleMetadata(const std::filesystem::path& path,
                        ModuleMetadata& result) noexcept {
    @autoreleasepool {
        try {
            NSDictionary* object = ReadObject(path);
            NSString* identifier = Field(object, @"id");
            NSString* name = Field(object, @"name");
            NSString* binary = Field(object, @"binary");
            if (!identifier || !name || !binary || !identifier.length || !binary.length)
                return false;
            ModuleMetadata next{Utf8(identifier), Utf8(name), Utf8(binary), {}};
            id dependencies = object[@"dependencies"];
            if (dependencies && ![dependencies isKindOfClass:[NSArray class]])
                return false;
            for (id dependency in (NSArray*)dependencies) {
                if (![dependency isKindOfClass:[NSDictionary class]])
                    return false;
                NSString* required = Field(dependency, @"id");
                if (!required || !required.length) return false;
                next.Dependencies.push_back(Utf8(required));
            }
            result = std::move(next);
            return true;
        } catch (...) { return false; }
    }
}

std::filesystem::path SharedPackageModules(const std::filesystem::path& engineStore) {
    if (engineStore.empty() || !LocalProjectPath(engineStore, @"current")) return {};
    std::ifstream marker(engineStore / "current", std::ios::binary);
    std::string identity(65, '\0');
    if (!marker.read(identity.data(), identity.size()) || marker.peek() != std::char_traits<char>::eof() ||
        identity.back() != '\n') return {};
    identity.pop_back();
    if (!std::all_of(identity.begin(), identity.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) return {};
    const auto modules = engineStore / identity / "modules";
    std::error_code error;
    if (!LocalProjectPath(engineStore, String(identity + "/release-id")) ||
        std::filesystem::symlink_status(modules, error).type() != std::filesystem::file_type::directory)
        return {};
    if (std::filesystem::symlink_status(modules / "Packages", error).type() != std::filesystem::file_type::directory)
        return {};
    return modules;
}

bool ConnectDefaultPackages(const std::filesystem::path& projectRoot,
                            const std::filesystem::path& releaseModules,
                            std::string& error) noexcept {
    @autoreleasepool {
        try {
            NSMutableArray* entries = [NSMutableArray array];
            for (const char* name : DefaultPackages) {
                const auto manifest = std::string("Packages/") + name + "/plugin.json";
                NSDictionary* descriptor = LocalProjectPath(releaseModules, String(manifest))
                    ? ReadObject(releaseModules / manifest) : nil;
                if (!Field(descriptor, @"id") || !Field(descriptor, @"version")) {
                    error = "The Hub release has an incomplete default package: " + std::string(name);
                    return false;
                }
                [entries addObject:@{@"manifest": String("shared:" + manifest), @"descriptor": descriptor}];
            }
            const auto catalogPath = projectRoot / layout::PackageCatalog;
            std::filesystem::create_directories(catalogPath.parent_path());
            return ConnectDefaultFbxFolders(projectRoot, releaseModules, entries, error) &&
                WriteObject(catalogPath, @{@"schemaVersion": @2, @"plugins": entries}, error) &&
                CompleteDefaultPackages(projectRoot,
                    "shared:Packages/TransformEcs/Binaries/tye_transform_ecs.dylib.manifest.json",
                    error, releaseModules);
        } catch (...) {
            SetFailureMessage(error, "Could not connect the Hub default package directories.");
            return false;
        }
    }
}

bool ReconnectSharedPackages(const std::filesystem::path& projectRoot,
                             const std::filesystem::path& engineStore,
                             std::string& error) noexcept {
    @autoreleasepool {
        try {
            if (!LocalProjectPath(projectRoot, String(layout::PackageCatalog))) return true;
            NSDictionary* catalog = ReadObject(projectRoot / layout::PackageCatalog);
            NSArray* entries = [catalog[@"plugins"] isKindOfClass:[NSArray class]] ? catalog[@"plugins"] : nil;
            std::filesystem::path modules;
            for (id entry in entries) {
                if (![entry isKindOfClass:[NSDictionary class]]) continue;
                NSString* manifest = Field(entry, @"manifest");
                if (![manifest hasPrefix:@"shared:"]) continue;
                if (modules.empty()) modules = SharedPackageModules(engineStore);
                NSString* logical = [manifest substringFromIndex:7];
                if (modules.empty() || ![logical hasPrefix:@"Packages/"] ||
                    !LocalProjectPath(modules, logical) ||
                    ![ReadObject(modules / Utf8(logical)) isEqual:entry[@"descriptor"]]) {
                    error = "Hub does not have the package required by " + Utf8(manifest) + ".";
                    return false;
                }
            }
            id configured = ReadObject(projectRoot / layout::Manifest)[@"sharedAssets"];
            if (configured && ![configured isKindOfClass:[NSArray class]]) {
                error = "The project sharedAssets setting must list Hub folders.";
                return false;
            }
            for (id folder in (NSArray*)configured) {
                if (modules.empty()) modules = SharedPackageModules(engineStore);
                if (![folder isKindOfClass:[NSString class]] || modules.empty() ||
                    !ReadyAssetFolder(modules, Utf8(folder))) {
                    error = "Hub is missing a prepared asset folder required by the project.";
                    return false;
                }
            }
            if (modules.empty()) return true;
            if (!LocalProjectPath(projectRoot, String(layout::Runtime))) {
                error = "Could not locate the project runtime configuration for reconnection.";
                return false;
            }
            const auto runtimePath = projectRoot / layout::Runtime;
            NSMutableDictionary* runtime = [ReadObject(runtimePath) mutableCopy];
            if (!runtime) {
                error = "Could not read the project runtime configuration for reconnection.";
                return false;
            }
            NSString* store = String(engineStore.lexically_relative(projectRoot).generic_string());
            if (!store.length || [Field(runtime, @"engineStore") isEqualToString:store]) return store.length != 0;
            runtime[@"engineStore"] = store;
            return WriteObject(runtimePath, runtime, error);
        } catch (...) {
            SetFailureMessage(error, "Could not reconnect the project's Hub packages.");
            return false;
        }
    }
}

std::vector<std::filesystem::path> ReadImportedProjectRoots(const std::filesystem::path& hubRoot) {
    @autoreleasepool {
        const auto path = hubRoot / ".tye/Settings/ImportedProjects.json";
        if (!std::filesystem::exists(path) && !std::filesystem::is_symlink(path)) return {};
        NSDictionary* stored = LocalProjectPath(hubRoot, @".tye/Settings/ImportedProjects.json")
            ? ReadObject(path) : nil;
        NSArray* entries = [stored[@"projects"] isKindOfClass:[NSArray class]] ? stored[@"projects"] : nil;
        if (![stored[@"schemaVersion"] isEqual:@1] || !entries || entries.count > 512)
            throw std::runtime_error("Hub could not read its imported projects registry.");
        std::vector<std::filesystem::path> result;
        for (id value in entries) {
            if (![value isKindOfClass:[NSString class]])
                throw std::runtime_error("An imported project has an invalid path.");
            const auto text = Utf8(value);
            std::filesystem::path root(text);
            if (!root.is_absolute())
                throw std::runtime_error("An imported project requires an absolute path.");
            result.push_back(std::move(root));
        }
        return result;
    }
}

bool RegisterImportedProject(const std::filesystem::path& hubRoot,
                             const std::filesystem::path& projectRoot,
                             std::string& error) noexcept {
    @autoreleasepool {
        try {
            auto projects = ReadImportedProjectRoots(hubRoot);
            if (std::find(projects.begin(), projects.end(), projectRoot) != projects.end()) return true;
            if (projects.size() == 512) {
                error = "Hub has reached its imported project limit.";
                return false;
            }
            projects.push_back(projectRoot);
            NSMutableArray* entries = [NSMutableArray array];
            for (const auto& project : projects) [entries addObject:String(project.string())];
            const auto path = hubRoot / ".tye/Settings/ImportedProjects.json";
            auto approved = std::filesystem::exists(path)
                ? tye::project::ResolveExistingPathWithinRoot(hubRoot, ".tye/Settings/ImportedProjects.json")
                : tye::project::ResolveCreatablePathWithinRoot(hubRoot, ".tye/Settings/ImportedProjects.json");
            if (!approved || approved.Value() != path) {
                error = "The imported projects registry must be stored inside Hub.";
                return false;
            }
            std::filesystem::create_directories(path.parent_path());
            return WriteObject(path, @{@"schemaVersion": @1, @"projects": entries}, error);
        } catch (const std::exception& failure) {
            SetFailureMessage(error, failure.what());
            return false;
        }
    }
}

bool CompleteDefaultPackages(const std::filesystem::path& projectRoot,
                             const std::filesystem::path& transformManifest,
                             std::string& error,
                             const std::filesystem::path& releaseModules) noexcept {
    @autoreleasepool {
        try {
            NSMutableDictionary* profile=[ReadObject(projectRoot/layout::Profile) mutableCopy];
            NSMutableArray* modules=[profile[@"modules"] mutableCopy];
            if(!profile || !modules){error="The new project profile is unavailable.";return false;}
            [modules addObject:@{@"manifest":String(transformManifest.generic_string()),@"watch":@NO}];
            NSDictionary* installed=ReadObject(projectRoot/layout::PackageCatalog);
            std::filesystem::path contentRoot;
            std::string contentReference;
            for(NSDictionary* entry in installed[@"plugins"]){
                const auto logical = Utf8(Field(entry,@"manifest"));
                const bool shared = logical.starts_with("shared:");
                if (shared && releaseModules.empty()) continue;
                const auto manifest = shared ? releaseModules / logical.substr(7) :
                    projectRoot / layout::Packages / logical;
                if([Field(ReadObject(manifest),@"id") isEqual:@"tye.package.scene_document"]){
                    contentRoot=manifest.parent_path();
                    contentReference = shared ? "shared:" + contentRoot.lexically_relative(releaseModules).generic_string() :
                        contentRoot.lexically_relative(projectRoot).generic_string();
                    break;
                }
            }
            if(contentRoot.empty()){error="The default content document package is unavailable.";return false;}
            [modules addObject:@{@"manifest":String(contentReference + "/Binaries/tye_scene_document.dylib.manifest.json"),@"watch":@NO}];
            if (!AddPackageResources(profile, contentRoot, contentReference, error)) return false;
            profile[@"modules"]=modules;
            return WriteObject(projectRoot/layout::Profile,profile,error) &&
                WriteObject(projectRoot/".tye/Settings/InitialDiscovery.json",
                    @{@"schemaVersion":@1,@"acceptInitialSchema":@YES},error);
        }catch(...){SetFailureMessage(error,"Could not initialize default project packages.");return false;}
    }
}

bool IsSharedEngineModule(std::string_view binary) noexcept {
    return binary == "tye_default_project_manager.dylib" ||
        binary == "tye_window_sdl3.dylib" || binary == "tye_editor.dylib" ||
        binary == "tye_transform.dylib" || binary == "tye_render.dylib" ||
        binary == "tye_ui.dylib";
}

bool WriteProjectFiles(const std::filesystem::path& projectRoot,
                       const std::string& id, const std::string& name,
                       const std::vector<ModuleMetadata>& modules,
                       std::string& error, const std::filesystem::path& engineStore) noexcept {
    @autoreleasepool {
        try {
            if (!LocalProjectPath(projectRoot, String(layout::DefaultWorld))) {
                error = "The empty project skeleton has no default World content.";
                return false;
            }
            NSDictionary* world = ReadObject(projectRoot / layout::DefaultWorld);
            if (![world[@"schemaVersion"] isEqual:@2] ||
                ![world[@"install"] isKindOfClass:[NSArray class]] || ![world[@"instances"] isKindOfClass:[NSArray class]]) {
                error = "The empty project default World content is invalid.";
                return false;
            }
            if (!InitializeProjectDirectories(projectRoot, error)) return false;
            NSDictionary* bindings = ReadObject(projectRoot / "Source/Assets/DefaultWorld/Bindings.json");
            if (![bindings[@"schemaVersion"] isEqual:@1] ||
                ![bindings[@"resources"] isKindOfClass:[NSDictionary class]]) {
                error = "The default World has no valid project-owned bindings.";
                return false;
            }
            const auto artifactPath = [&](std::string_view binary) {
                return (!engineStore.empty() && IsSharedEngineModule(binary)
                    ? std::string("shared:") : std::string(layout::Modules) + "/") + std::string(binary);
            };
            NSMutableArray* manifests = [NSMutableArray array];
            for (const auto& module : modules) {
                [manifests addObject:@{@"manifest": String(
                    artifactPath(module.Binary) + ".manifest.json"),
                    @"watch": @NO}];
            }
            NSDictionary* project = @{
                @"schemaVersion": @1,
                @"id": String(id), @"name": String(name),
                @"defaultLaunchProfile": String(layout::Profile),
                @"cacheRoot": String(layout::Cache),
            };
            NSMutableDictionary* resourceBindings = [bindings[@"resources"] mutableCopy];
            for (NSString* group in @[@"dataCatalogs", @"importers"]) {
                NSMutableArray* entries = [NSMutableArray array];
                for (NSDictionary* entry in resourceBindings[group]) {
                    NSMutableDictionary* next = [entry mutableCopy];
                    NSString* library = Field(entry, @"library");
                    if (library) {
                        auto binary = std::filesystem::path(Utf8(library)).filename().string();
                        if (!engineStore.empty() && IsSharedEngineModule(binary))
                            next[@"library"] = String(artifactPath(binary));
                    }
                    [entries addObject:next];
                }
                resourceBindings[group] = entries;
            }
            NSDictionary* profile = @{
                @"schemaVersion": @5,
                @"enabledPlugins": @[@{@"id": @"tye.package.render_ecs", @"worlds": @[@"main"]},
                                     @{@"id": @"tye.package.game_ui", @"worlds": @[@"main"]},
                                     @{@"id": @"tye.package.scene_content", @"worlds": @[@"main"]},
                                     @{@"id": @"tye.package.editor_windows", @"worlds": @[]}],
                @"id": String(id + ".editor"),
                @"resources": @{
                    @"assetRoot": String(layout::Assets),
                    @"updates": @{
                        @"watch": @YES, @"pollMilliseconds": @250,
                        @"maxPendingMiB": @16,
                        @"maxPendingMiBPerSource": @8,
                        @"maxConcurrentPrepares": @1,
                        @"dirtyPolicy": @"reject",
                    },
                    @"dataCatalogs": resourceBindings[@"dataCatalogs"],
                    @"importers": resourceBindings[@"importers"],
                    @"representations": resourceBindings[@"representations"] ?: @[],
                },
                @"modules": manifests,
                @"staticInstall": @[@"tye.render", @"tye.window.sdl3", @"tye.editor", @"tye.project.workspace", @"tye.project.workspace.editor"],
                @"worlds": @[@{
                    @"key": @"main",
                    @"content": String(layout::DefaultWorld),
                    @"startActive": @NO,
                }],
            };
            const auto managerPath = artifactPath("tye_default_project_manager.dylib") + ".manifest.json";
            NSMutableDictionary* runtime = [@{
                @"schemaVersion": @5,
                @"budget": @{
                    @"module": @{
                        @"softMiB": @256, @"admissionMiB": @384,
                        @"hardMiB": @448,
                    },
                },
                @"projectManager": @{
                    @"manifest": String(managerPath),
                    @"launchProfile": String(layout::Profile),
                    @"restartOnChange": @NO,
                },
            } mutableCopy];
            if (!engineStore.empty())
                runtime[@"engineStore"] = String(engineStore.lexically_relative(projectRoot).generic_string());
            return WriteObject(projectRoot / layout::Manifest, project, error) &&
                WriteObject(projectRoot / layout::Profile, profile, error) &&
                WriteObject(projectRoot / layout::Runtime, runtime, error);
        } catch (...) {
            SetFailureMessage(error, "Could not create project metadata.");
            return false;
        }
    }
}

}  // namespace tye::hub

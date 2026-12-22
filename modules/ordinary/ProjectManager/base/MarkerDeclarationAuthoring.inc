// Included in module.cpp's private namespace after its JSON/file transaction
// helpers. No ECS or Editor dependency: this creates project source only.
std::uint32_t CreateMarkerDeclaration(void* context,
    project_abi::ProjectSessionHandle handle,
    const project_abi::ProjectMarkerDeclaration* request,
    tye::abi::ModuleError* error) noexcept {
    const auto fail = [&](std::string_view code, std::string_view message) {
        tye::abi::SetModuleError(error, code, message);
        return 0u;
    };
    try {
        if (!context || !handle.IsValid() || !request || request->StructSize < sizeof(*request) ||
            request->Reserved0 || request->Reserved1 || !request->Name.Data ||
            request->Name.Size == 0 || request->Name.Size > 63 ||
            !request->Manifest.Data || request->Manifest.Size == 0 ||
            request->Manifest.Size > 512 ||
            request->Kind < project_abi::ProjectMarkerKind::Marker ||
            request->Kind > project_abi::ProjectMarkerKind::Layer)
            return fail("project.marker_request_invalid", "A marker name, kind and owner manifest are required.");
        const auto name = Copy(request->Name);
        const auto alpha = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
        if (!alpha(name[0]) || !std::all_of(name.begin(), name.end(), [&](char c) {
                return alpha(c) || (c >= '0' && c <= '9') || c == '_'; }) ||
            name.find("__") != std::string::npos)
            return fail("project.marker_name_invalid", "Use a C++ identifier beginning with a letter.");
        constexpr std::string_view keywords =
            " alignas alignof and and_eq asm atomic_cancel atomic_commit atomic_noexcept auto bitand bitor "
            " bool break case catch char char8_t char16_t char32_t class compl concept const consteval "
            " constexpr constinit const_cast continue contract_assert co_await co_return co_yield decltype "
            " default delete do double dynamic_cast else enum explicit export extern false float for friend "
            " goto if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq "
            " private protected public register reinterpret_cast requires return short signed sizeof static "
            " static_assert static_cast struct switch synchronized template this thread_local throw true "
            " try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor xor_eq ";
        if (keywords.find(" " + name + " ") != std::string_view::npos)
            return fail("project.marker_name_invalid", "A C++ keyword cannot name a marker.");
        auto& manager = State(context);
        std::lock_guard lock(manager.Mutex);
        const auto session = manager.Sessions.find(handle.Value);
        if (session == manager.Sessions.end())
            return fail("project.session_stale", "The project session is no longer open.");
        if (session->second.ActiveBuild)
            return fail("project.build_active", "Finish the active build before authoring a type.");
        const std::filesystem::path root(session->second.ProjectRoot);
        std::error_code io;
        if (std::filesystem::canonical(root, io) != root || io)
            return fail("project.root_changed", "The opened project root has changed.");
        std::filesystem::path manifest;
        if (!ResolveExisting(root, Copy(request->Manifest), manifest, error,
                             "project.marker_manifest_invalid")) return 0;
        // A source owner is a real directory. Do not redirect writes through a
        // symlink, even when its current target happens to be within the project.
        auto logical = root;
        for (const auto& part : std::filesystem::path(Copy(request->Manifest))) {
            logical /= part;
            if (std::filesystem::is_symlink(std::filesystem::symlink_status(logical, io)))
                return fail("project.marker_manifest_invalid", "Marker source paths cannot use symlinks.");
            if (io) return fail("project.marker_manifest_invalid", "The owner manifest is unavailable.");
        }
        auto content = tye::ReadJsonInput(manifest, {.Bytes = 1024 * 1024});
        Json parsed(nullptr);
        std::string failure;
        if (!content || !Parser(content.Value()).Parse(parsed, failure) || !parsed.AsObject())
            return fail("project.marker_manifest_invalid", "The component manifest is not valid JSON.");
        auto* object = parsed.AsObject();
        const auto* format = Find(*object, "format");
        const auto componentsEntry = object->find("components");
        auto* components = componentsEntry == object->end() ? nullptr : componentsEntry->second.AsArray();
        if (!format || !format->AsNumber() || *format->AsNumber() != 1 ||
            !components || components->size() >= 4096)
            return fail("project.marker_manifest_invalid", "A format=1 component manifest is required.");
        std::filesystem::path projectPath;
        if (!ResolveExisting(root, ".tye/project.json", projectPath, error,
                             "project.manifest_path_invalid")) return 0;
        Json::Object project;
        std::string projectId, code;
        if (!LoadObject(projectPath, project, failure, code) || !RequiredString(project, "id", projectId))
            return fail("project.marker_identity_invalid", "The project identity is unavailable.");
        const auto cpp = "tye::project_components::" + name;
        const auto stable = projectId + ".component." + name;
        if (stable.size() >= 128 || !std::all_of(stable.begin(), stable.end(), [&](char c) {
                return alpha(c) || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':' || c == '-'; }))
            return fail("project.marker_identity_invalid", "The generated stable identity exceeds the catalog contract.");
        const auto duplicate = [&](const Json::Array& entries) {
            for (const auto& value : entries) {
                const auto* row = value.AsObject();
                std::string type, id;
                if (!row || !RequiredString(*row, "cppType", type) || !RequiredString(*row, "stableName", id))
                    return true;
                if (type == cpp || id == stable) return true;
            }
            return false;
        };
        if (duplicate(*components))
            return fail("project.marker_duplicate", "This identity already exists, or the catalog entries are invalid.");
        std::vector<std::filesystem::path> observed{manifest, projectPath};
        std::optional<std::string> lockContent;
        const auto stem = manifest.filename().string();
        if (!stem.ends_with(".manifest.json"))
            return fail("project.marker_manifest_invalid", "Use a component .manifest.json file.");
        const auto lockPath = manifest.parent_path() /
            (stem.substr(0, stem.size() - 14) + ".schema.lock.json");
        if (std::filesystem::exists(lockPath, io)) {
            auto locked = tye::ReadJsonInput(lockPath, {.Bytes = 1024 * 1024});
            Json lockDocument(nullptr);
            if (!locked || !Parser(locked.Value()).Parse(lockDocument, failure) || !lockDocument.AsObject())
                return fail("project.marker_lock_invalid", "The existing schema lock is invalid.");
            const auto* entries = Find(*lockDocument.AsObject(), "components");
            if (!entries || !entries->AsArray() || duplicate(*entries->AsArray()))
                return fail("project.marker_duplicate", "A historical type identity cannot be reused.");
            observed.push_back(lockPath);
            lockContent = locked.Value();
        } else if (io) return fail("project.marker_lock_invalid", "The schema lock cannot be read.");
        const auto inputs = Observe(observed, true);
        Json observedProject(nullptr);
        std::string observedId;
        if (inputs.size() != observed.size() || inputs[0].Content != content.Value() ||
            !inputs[1].Content || !Parser(*inputs[1].Content).Parse(observedProject, failure) ||
            !observedProject.AsObject() ||
            !RequiredString(*observedProject.AsObject(), "id", observedId) || observedId != projectId ||
            (lockContent && inputs[2].Content != lockContent))
            return fail("project.marker_stale", "A source input changed while preparing the declaration.");
        const std::string headerRelative = "Data/Markers/" + name + ".hpp";
        std::filesystem::path header;
        const auto relative = (manifest.parent_path().lexically_relative(root) / headerRelative).generic_string();
        if (!ResolveCreatable(root, relative, header, error, "project.marker_path_invalid")) return 0;
        const auto kind = request->Kind == project_abi::ProjectMarkerKind::Tag ? "tag" :
            request->Kind == project_abi::ProjectMarkerKind::Layer ? "layer" : "marker";
        Json::Object entry;
        entry.emplace("header", Json(headerRelative));
        entry.emplace("cppType", Json(cpp));
        entry.emplace("stableName", Json(stable));
        entry.emplace("displayName", Json(name));
        entry.emplace("version", Json(Json::Number{1, "1"}));
        entry.emplace("kind", Json(std::string(kind)));
        components->push_back(Json(std::move(entry)));
        std::string replacement;
        AppendJson(replacement, parsed);
        replacement += '\n';
        const auto declaration = "#pragma once\n\nnamespace tye::project_components {\nstruct " + name + " {};\n}\n";
        struct Rollback {
            std::filesystem::path File;
            std::array<std::filesystem::path, 2> Directories;
            std::array<bool, 2> Created{};
            bool OwnsFile = false;
            bool Committed = false;
            ~Rollback() {
                if (Committed) return;
                std::error_code ignored;
                if (OwnsFile) std::filesystem::remove(File, ignored);
                for (std::size_t i = Directories.size(); i != 0; --i)
                    if (Created[i - 1]) std::filesystem::remove(Directories[i - 1], ignored);
            }
        } rollback{header, {manifest.parent_path() / "Data", header.parent_path()}};
        for (std::size_t i = 0; i < rollback.Directories.size(); ++i) {
            const auto& directory = rollback.Directories[i];
            const auto status = std::filesystem::symlink_status(directory, io);
            if (std::filesystem::is_symlink(status))
                return fail("project.marker_path_invalid", "Marker directories cannot use symlinks.");
            if (std::filesystem::exists(status)) {
                if (!std::filesystem::is_directory(status))
                    return fail("project.marker_path_invalid", "A marker directory is occupied by a file.");
            } else {
                if (!std::filesystem::create_directory(directory, io) || io)
                    return fail("project.marker_write_failed", "Could not create the source directory.");
                rollback.Created[i] = true;
            }
        }
        const int fd = ::open(header.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd < 0) return fail("project.marker_write_failed", "The declaration exists or cannot be created.");
        rollback.OwnsFile = true;
        bool written = true;
        for (std::size_t offset = 0; offset < declaration.size();) {
            const auto count = ::write(fd, declaration.data() + offset, declaration.size() - offset);
            if (count > 0) offset += static_cast<std::size_t>(count);
            else if (count < 0 && errno == EINTR) continue;
            else { written = false; break; }
        }
        while (::fsync(fd) != 0) {
            if (errno != EINTR) { written = false; break; }
        }
        if (::close(fd) != 0) written = false;
        if (!written || InjectFailure("marker_header"))
            return fail("project.marker_write_failed", "Could not finish the marker declaration.");
        const auto published = WriteJsonAtomically(manifest, replacement, content.Value(),
                                                   inputs, "marker", failure);
        if (published != JsonWriteResult::Committed)
            return fail(published == JsonWriteResult::Stale ? "project.marker_stale" :
                        "project.marker_write_failed", failure);
        rollback.Committed = true;
        return 1;
    } catch (const std::exception& exception) {
        return fail("project.marker_write_failed", exception.what());
    } catch (...) {
        return fail("project.marker_write_failed", "Could not create the marker source.");
    }
}

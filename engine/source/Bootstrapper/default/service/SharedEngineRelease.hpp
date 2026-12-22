#pragma once

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#if defined(__APPLE__)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tye::service {

class SharedEngineRelease final {
public:
    ~SharedEngineRelease() noexcept {
#if defined(__APPLE__)
        if (_descriptor >= 0) ::close(_descriptor);
        if (_collect) {
            try {
                const auto gate = OpenLock(_store / ".lock", LOCK_EX | LOCK_NB);
                if (gate.Value >= 0) Collect(_store);
            } catch (...) {
                // A subsequent open or publication can retry maintenance.
            }
        }
#endif
    }
    SharedEngineRelease(const SharedEngineRelease&) = delete;
    SharedEngineRelease& operator=(const SharedEngineRelease&) = delete;
    [[nodiscard]] const std::filesystem::path& Root() const noexcept { return _root; }
    [[nodiscard]] std::filesystem::path Modules() const { return _root / "modules"; }
    [[nodiscard]] std::filesystem::path Host() const { return _root / "bin/tye_host"; }
    [[nodiscard]] int Descriptor() const noexcept { return _descriptor; }

    static Result<std::shared_ptr<SharedEngineRelease>> OpenForAuthoring(
        const std::filesystem::path& projectRoot) {
        using Output = Result<std::shared_ptr<SharedEngineRelease>>;
        const auto config = projectRoot / ".tye/runtime.json";
        if (!std::filesystem::exists(config)) return Output::Success({});
        json::Json::Object object;
        std::string message, code;
        if (!json::LoadObject(config, object, message, code))
            return Output::Failure("project.runtime_configuration_invalid", message);
        const auto* field = json::Find(object, "engineStore");
        if (!field) return Output::Success({});
        const auto* path = field->AsString();
        if (!path || path->empty() || path->find('\0') != std::string::npos)
            return Output::Failure("project.shared_engine_invalid", "engineStore requires a valid path.");
        return Open(projectRoot / *path);
    }

    static Result<std::shared_ptr<SharedEngineRelease>> Open(
        const std::filesystem::path& store, const std::filesystem::path& executable = {},
        int inherited = -1) {
        using Output = Result<std::shared_ptr<SharedEngineRelease>>;
#if defined(__APPLE__)
        const auto invalid = [](std::string_view message) {
            return Output::Failure("project.shared_engine_invalid", message);
        };
        // Check the borrowed number before opening anything that could reuse
        // a closed descriptor, especially the release lock itself.
        struct stat observed{};
        if (inherited != -1 && (inherited < 3 || ::fstat(inherited, &observed) != 0 ||
                               !S_ISREG(observed.st_mode)))
            return invalid("The inherited engine lease is not open.");
        auto canonical = project::CanonicalizeApprovedRoot(store);
        if (!canonical) return invalid(canonical.GetError().Message());
        const auto& base = canonical.Value();
        if (std::filesystem::symlink_status(base / "leases").type() != std::filesystem::file_type::directory)
            return invalid("The shared engine store has no lease directory.");
        const auto gate = OpenLock(base / ".lock", LOCK_SH);
        if (gate.Value < 0) return invalid("The shared engine store is unavailable.");
        std::string id;
        if (executable.empty()) {
            id = Current(base);
        } else {
            const auto root = executable.parent_path().parent_path();
            if (root.parent_path() != base || executable != root / "bin/tye_host")
                return invalid("Open this project from Hub or with the Host from its shared engine release.");
            id = root.filename().string();
        }
        if (!ValidId(id) || !OwnedRelease(base, id))
            return invalid("The selected shared engine release is missing or incomplete.");
        auto lease = OpenLock(base / "leases" / (id + ".lock"), LOCK_SH);
        if (lease.Value < 0) return invalid("The selected shared engine release could not be leased.");
        if (inherited >= 0) {
            struct stat expected{};
            if (lease.Value == inherited || ::fstat(lease.Value, &expected) != 0 ||
                expected.st_dev != observed.st_dev ||
                expected.st_ino != observed.st_ino)
                return invalid("The inherited lease belongs to a different engine release.");
        }
        auto root = base / id;
        auto moduleRoot = project::ValidateExistingPathWithinRoot(root, root / "modules");
        auto host = project::ValidateExistingPathWithinRoot(root, root / "bin/tye_host");
        if (!moduleRoot || moduleRoot.Value() != root / "modules" ||
            !std::filesystem::is_directory(moduleRoot.Value()) ||
            !host || host.Value() != root / "bin/tye_host" ||
            !std::filesystem::is_regular_file(host.Value()))
            return invalid("The selected shared engine release is missing its Host or modules.");
        auto result = std::shared_ptr<SharedEngineRelease>(new SharedEngineRelease(base, std::move(root)));
        result->_descriptor = std::exchange(lease.Value, -1);
        result->_collect = true;
        if (inherited >= 0) ::close(inherited);
        return Output::Success(std::move(result));
#else
        (void)store;
        (void)executable;
        (void)inherited;
        return Output::Failure("project.shared_engine_unsupported", "Shared engine releases currently require macOS.");
#endif
    }

private:
    SharedEngineRelease(std::filesystem::path store, std::filesystem::path root)
        : _store(std::move(store)), _root(std::move(root)) {}

#if defined(__APPLE__)
    struct Lock final {
        int Value;
        explicit Lock(int value) noexcept : Value(value) {}
        ~Lock() { if (Value >= 0) ::close(Value); }
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
    };

    static Lock OpenLock(const std::filesystem::path& path, int mode) noexcept {
        const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) return Lock(-1);
        struct stat entry{};
        // Keep the handoff descriptor clear of the child's stdio handling.
        const int owned = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
        ::close(fd);
        if (owned < 0) return Lock(-1);
        if (::fstat(owned, &entry) == 0 && S_ISREG(entry.st_mode) && ::flock(owned, mode) == 0)
            return Lock(owned);
        ::close(owned);
        return Lock(-1);
    }

    static bool ValidId(std::string_view id) noexcept {
        return id.size() == 64 && std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    }

    static std::string Current(const std::filesystem::path& store) {
        const auto file = store / "current";
        if (std::filesystem::symlink_status(file).type() != std::filesystem::file_type::regular)
            return {};
        auto value = ReadJsonInput(file, {.Bytes = 65});
        if (!value || value.Value().size() != 65 || value.Value().back() != '\n') return {};
        value.Value().pop_back();
        return std::move(value).Value();
    }

    static bool OwnedRelease(const std::filesystem::path& store, const std::string& id) {
        const auto root = store / id;
        const auto marker = root / "release-id";
        if (std::filesystem::symlink_status(root).type() != std::filesystem::file_type::directory ||
            std::filesystem::symlink_status(marker).type() != std::filesystem::file_type::regular)
            return false;
        const auto value = ReadJsonInput(marker, {.Bytes = 65});
        return value && value.Value() == id + '\n';
    }

    static void Collect(const std::filesystem::path& store) {
        const auto current = Current(store);
        if (!ValidId(current) || !OwnedRelease(store, current)) return;
        for (const auto& item : std::filesystem::directory_iterator(store)) {
            const auto id = item.path().filename().string();
            if (!ValidId(id) || id == current || !OwnedRelease(store, id)) continue;
            const auto lease = OpenLock(store / "leases" / (id + ".lock"), LOCK_EX | LOCK_NB);
            if (lease.Value < 0) continue;
            std::error_code failure;
            std::filesystem::remove_all(item.path(), failure);
        }
    }
#endif

    std::filesystem::path _store;
    std::filesystem::path _root;
    int _descriptor = -1;
    bool _collect = false;
};

} // namespace tye::service

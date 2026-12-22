#include "ModuleShadowCache.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>

#include <array>
#include <atomic>
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>

#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/file.h>
#include <sys/stat.h>
#endif
#endif

namespace tye::module_manager_test {
namespace { std::atomic<void (*)(const void*)> ShadowCacheMutexHook{nullptr}; }
void SetShadowCacheMutexHook(void (*hook)(const void*)) noexcept {
    ShadowCacheMutexHook.store(hook, std::memory_order_release);
}
}

namespace tye::service {
bool CopyModuleShadowFile(const std::filesystem::path& source,
    const std::filesystem::path& destination, bool& created, std::error_code& error) {
    assert(!created);
    error.clear();
#if defined(_WIN32)
    const auto reserved = ::CreateFileW(destination.c_str(), GENERIC_WRITE, 0,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (reserved == INVALID_HANDLE_VALUE) {
        const auto failure = ::GetLastError();
        error = failure == ERROR_FILE_EXISTS || failure == ERROR_ALREADY_EXISTS
            ? std::make_error_code(std::errc::file_exists)
            : std::error_code(static_cast<int>(failure), std::system_category());
        return false;
    }
    created = true;
    if (!::CloseHandle(reserved)) {
        error = std::error_code(static_cast<int>(::GetLastError()), std::system_category());
        return false;
    }
#else
    const int reserved = ::open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (reserved < 0) {
        error = std::error_code(errno, std::generic_category());
        return false;
    }
    // The native descriptor directly witnesses creation; no stdio wrapper may
    // fail after creating a file while leaving its cleanup owner unarmed.
    created = true;
    if (::close(reserved) != 0) {
        error = std::error_code(errno, std::generic_category());
        return false;
    }
#endif
    // Overwrite is restricted to the file just created by this owner. This
    // retains filesystem copy/permission behavior without orphaning partial IO.
    return std::filesystem::copy_file(source, destination,
        std::filesystem::copy_options::overwrite_existing, error);
}

#if defined(__APPLE__)
namespace {
constexpr std::uintmax_t MaximumBytes = 512ull * 1024 * 1024;
constexpr std::size_t MaximumImages = 128;
constexpr std::size_t MaximumProcessSlots = 4096;
struct Descriptor final {
    int Value = -1;
    ~Descriptor() { if (Value >= 0) ::close(Value); }
    int Release() noexcept { return std::exchange(Value, -1); }
};
std::mutex CacheMutex;
std::unique_lock<std::mutex> LockCacheMutex() {
    try {
        if (auto hook = module_manager_test::ShadowCacheMutexHook.load(std::memory_order_acquire)) hook(&CacheMutex);
        return std::unique_lock(CacheMutex);
    } catch (const std::system_error&) {
        std::fputs("TYE fatal: Host module shadow cache synchronization failed.\n", stderr);
        std::abort();
    }
}
struct UsedSlot final { dev_t Device = 0; ino_t File = 0; ResourceDigest PathHash{}; };
std::array<UsedSlot, MaximumProcessSlots> UsedProcessSlots;
std::size_t UsedSlotCount = 0;
pid_t CacheProcess = 0;

bool Regular(int descriptor) noexcept {
    struct stat status{};
    return descriptor >= 0 && ::fstat(descriptor, &status) == 0 && S_ISREG(status.st_mode);
}
} // namespace
#endif

ModuleShadowCacheLease::~ModuleShadowCacheLease() {
#if defined(__APPLE__)
    if (_descriptor >= 0) ::close(_descriptor);
#endif
}

ModuleShadowCacheLease::ModuleShadowCacheLease(ModuleShadowCacheLease&& other) noexcept
    : _path(std::move(other._path)), _descriptor(std::exchange(other._descriptor, -1)) {}

ModuleShadowCacheLease& ModuleShadowCacheLease::operator=(ModuleShadowCacheLease&& other) noexcept {
    if (this != &other) {
#if defined(__APPLE__)
        if (_descriptor >= 0) ::close(_descriptor);
#endif
        _path = std::move(other._path);
        _descriptor = std::exchange(other._descriptor, -1);
    }
    return *this;
}

bool ModuleShadowCacheLease::RemoveCachedImage(std::error_code& error) noexcept {
    if (_descriptor < 0) return false;
    // Keep the exclusive slot lock and its lock file throughout removal.
    std::filesystem::remove(_path, error);
    return !error;
}

std::optional<ModuleShadowCacheLease> ModuleShadowCacheLease::TryAcquire(
    const std::filesystem::path& source, const std::filesystem::path& shadowRoot,
    std::string_view name) noexcept {
#if defined(__APPLE__)
    try {
        auto processLock = LockCacheMutex();
        if (CacheProcess != ::getpid()) { UsedSlotCount = 0; CacheProcess = ::getpid(); }
        if (UsedSlotCount >= MaximumProcessSlots) return {};
        const auto digest = Sha256File(source);
        if (!digest) return {};
        const auto root = shadowRoot.parent_path() / (shadowRoot.filename().string() + ".immutable");
        std::error_code error;
        if (std::filesystem::is_symlink(root, error)) return {};
        error.clear();
        std::filesystem::create_directories(root, error);
        if (error) return {};
        Descriptor directoryGuard{::open((root / ".index.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
        if (!Regular(directoryGuard.Value) || ::flock(directoryGuard.Value, LOCK_EX | LOCK_NB) != 0) return {};
        std::string safeName;
        for (const unsigned char c : name) safeName += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' ? static_cast<char>(c) : '_';
        const auto prefix = safeName + "." + DigestHex(digest.Value()) + ".";
        const auto modulePrefix = safeName + ".";
        const auto extension = source.extension().string();
        std::size_t count = 0;
        std::uintmax_t bytes = 0;
        for (std::filesystem::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
            const auto filename = it->path().filename().string();
            if (filename.ends_with(".lock")) continue;
            if (it->is_symlink(error) || error || !it->is_regular_file(error) || error) return {};
            if (filename.starts_with(modulePrefix) && !filename.starts_with(prefix) &&
                filename.ends_with(extension) &&
                filename.size() == modulePrefix.size() + 66 + extension.size()) {
                const auto suffix = std::string_view(filename).substr(modulePrefix.size(), 66);
                const bool ownedSlot = suffix[64] == '.' && suffix[65] >= '0' && suffix[65] <= '7' &&
                    std::all_of(suffix.begin(), suffix.begin() + 64, [](char c) {
                        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                    });
                if (ownedSlot) {
                    Descriptor stale{::open((it->path().string() + ".lock").c_str(),
                        O_RDWR | O_CLOEXEC | O_NOFOLLOW)};
                    std::error_code cleanup;
                    if (Regular(stale.Value) && ::flock(stale.Value, LOCK_EX | LOCK_NB) == 0 &&
                        std::filesystem::remove(it->path(), cleanup)) continue;
                }
            }
            const auto size = it->file_size(error);
            if (error) return {};
            bytes += std::min(size, MaximumBytes - bytes);
            if (count < MaximumImages) ++count;
        }
        if (error) return {};
        for (unsigned slot = 0; slot != 8; ++slot) {
            const auto path = root / (prefix + std::to_string(slot) + extension);
            const auto pathText = path.string();
            const auto pathHash = Sha256(std::as_bytes(std::span(pathText)));
            if (std::any_of(UsedProcessSlots.begin(), UsedProcessSlots.begin() + UsedSlotCount,
                [&](const auto& used) { return used.PathHash == pathHash; })) continue;
            error.clear();
            const bool exists = std::filesystem::exists(path, error);
            if (error || std::filesystem::is_symlink(path, error)) continue;
            error.clear();
            const auto size = std::filesystem::file_size(source, error);
            if (error || (!exists && (count >= MaximumImages || size > MaximumBytes - bytes))) return {};
            Descriptor lease{::open((path.string() + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
            if (!Regular(lease.Value) || ::flock(lease.Value, LOCK_EX | LOCK_NB) != 0) continue;
            if (!exists) {
                struct Preparation final {
                    std::filesystem::path Path;
                    bool Created = false;
                    ~Preparation() {
                        if (Created) {
                            std::error_code ignored;
                            std::filesystem::remove(Path, ignored);
                        }
                    }
                } temporary{path.string() + ".prepare." + std::to_string(::getpid())};
                // The index and slot locks exclude an active preparation. A
                // previous failed deletion of this never-loaded file can retry.
                std::filesystem::remove(temporary.Path, error);
                if (error) continue;
                if (!CopyModuleShadowFile(source, temporary.Path, temporary.Created, error)) continue;
                const auto copied = Sha256File(temporary.Path);
                if (!copied || copied.Value() != digest.Value() || ::chmod(temporary.Path.c_str(), 0444) != 0) continue;
                std::filesystem::rename(temporary.Path, path, error);
                if (error) continue;
                temporary.Created = false;
                ++count;
                bytes += size;
            }
            const auto cached = Sha256File(path);
            if (!cached || cached.Value() != digest.Value()) continue;
            Descriptor image{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
            struct stat identity{};
            if (!Regular(image.Value) || ::fstat(image.Value, &identity) != 0) continue;
            if (std::any_of(UsedProcessSlots.begin(), UsedProcessSlots.begin() + UsedSlotCount,
                [&](const auto& used) { return used.Device == identity.st_dev && used.File == identity.st_ino; })) continue;
            UsedProcessSlots[UsedSlotCount++] = {identity.st_dev, identity.st_ino, pathHash};
            std::optional<ModuleShadowCacheLease> result{ModuleShadowCacheLease(path, lease.Value)};
            static_cast<void>(lease.Release());
            return result;
        }
    } catch (...) { /* Cache admission is optional; the unique-copy route remains authoritative. */ }
#else
    static_cast<void>(source); static_cast<void>(shadowRoot); static_cast<void>(name);
#endif
    return {};
}
} // namespace tye::service

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

namespace {

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << "path-contract-fixture\n";
    Require(static_cast<bool>(stream), "Could not write path fixture.");
}

void CheckNativePaths(const std::filesystem::path& root) {
    bool rejected = true;
    for (const bool trailingOnly : {false, true}) {
        const auto withNul = [&](const std::filesystem::path& path) {
            auto text = path.native();
            text.push_back(std::filesystem::path::value_type{});
            if (!trailingOnly) text += std::filesystem::path("hidden").native();
            return std::filesystem::path(text);
        };
        const auto check = [&](const auto& result, const char* entry, std::string_view code) {
            const bool invalid = !result && result.GetError().Code() == code;
            std::cerr << "native_path=" << entry << " trailing_only=" << trailingOnly
                      << " rejected=" << invalid << '\n';
            rejected = invalid && rejected;
        };
        const auto invalidRoot = withNul(root);
        check(tye::project::CanonicalizeApprovedRoot(invalidRoot), "root", "path.root_invalid");
        check(tye::project::ResolveExistingPathWithinRoot(invalidRoot, "existing/file.txt"),
            "resolve_existing_root", "path.root_invalid");
        check(tye::project::ResolveCreatablePathWithinRoot(invalidRoot, "cache/new.bin"),
            "resolve_creatable_root", "path.root_invalid");
        check(tye::project::ValidateExistingPathWithinRoot(invalidRoot, root / "existing/file.txt"),
            "validate_existing_root", "path.root_invalid");
        check(tye::project::ValidateCreatablePathWithinRoot(invalidRoot, root / "cache/new.bin"),
            "validate_creatable_root", "path.root_invalid");
        check(tye::project::ValidateExistingPathWithinRoot(root, withNul(root / "existing/file.txt")),
            "existing_target", "path.resolved_path_invalid");
        check(tye::project::ValidateCreatablePathWithinRoot(root, withNul(root / "existing") / "new.bin"),
            "creatable_target", "path.resolved_path_invalid");
    }
    Require(rejected, "A NUL-containing native path selected its prefix target.");
    Require(tye::project::CanonicalizeApprovedRoot(root) &&
            tye::project::ValidateExistingPathWithinRoot(root, root / "existing/file.txt") &&
            tye::project::ValidateCreatablePathWithinRoot(root, root / "cache/new.bin"),
            "Native path rejection poisoned subsequent valid operations.");
}

int Run() {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto base = std::filesystem::temp_directory_path() /
                      ("tye-path-contract-" + serial);
    const auto root = base / "approved";
    const auto outside = base / "approved-other";
    Write(root / "existing/file.txt");
    Write(outside / "secret.txt");

    for (const auto invalid : {
             std::string_view{},
             std::string_view{"/absolute"},
             std::string_view{"C:/absolute"},
             std::string_view{"."},
             std::string_view{"./existing/file.txt"},
             std::string_view{"existing/../existing/file.txt"},
             std::string_view{"existing\\file.txt"},
             std::string_view{"existing/file.txt\0hidden",24},
         }) {
        Require(!tye::project::ValidateLogicalPath(invalid),
                "An invalid logical path was accepted.");
    }

    auto existing = tye::project::ResolveExistingPathWithinRoot(
        root, "existing/file.txt");
    auto creatable = tye::project::ResolveCreatablePathWithinRoot(
        root, "cache/generated/output.bin");
    Require(existing && creatable,
            "A valid existing or creatable path was rejected.");
    CheckNativePaths(root);

    std::error_code linkError;
    std::filesystem::create_directory_symlink(
        outside, root / "escape", linkError);
    Require(!linkError, "Could not create the path escape fixture.");
    auto escapedExisting = tye::project::ResolveExistingPathWithinRoot(
        root, "escape/secret.txt");
    auto escapedCreation = tye::project::ResolveCreatablePathWithinRoot(
        root, "escape/new/output.bin");
    auto sibling = tye::project::ValidateExistingPathWithinRoot(
        root, outside / "secret.txt");
    Require(!escapedExisting && !escapedCreation && !sibling &&
                escapedExisting.GetError().Code() ==
                    "path.outside_approved_root" &&
                escapedCreation.GetError().Code() ==
                    "path.outside_approved_root",
            "Component or symlink containment accepted a path outside the root.");

    std::error_code cleanupError;
    std::filesystem::remove_all(base, cleanupError);
    return 0;
}

}  // namespace

int main() {
    try {
        return Run();
    } catch (const std::exception& exception) {
        std::cerr << "path contract test failed: " << exception.what() << '\n';
        return 1;
    }
}

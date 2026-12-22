#ifndef TYE_COMMON_PATH_CONTRACT_HPP
#define TYE_COMMON_PATH_CONTRACT_HPP

#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::project {
namespace path_contract_detail {

inline bool ContainsNul(const std::filesystem::path& path) noexcept {
    return path.native().find(std::filesystem::path::value_type{}) !=
        std::filesystem::path::string_type::npos;
}

inline bool IsWithin(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate) {
    auto rootPart = root.begin();
    auto candidatePart = candidate.begin();
    for (; rootPart != root.end(); ++rootPart, ++candidatePart) {
        if (candidatePart == candidate.end() || *rootPart != *candidatePart) {
            return false;
        }
    }
    return true;
}

inline Result<std::filesystem::path> CanonicalRoot(
    const std::filesystem::path& root) {
    if (root.empty()) {
        return Result<std::filesystem::path>::Failure(
            "path.root_empty", "An approved path root is required.");
    }
    if (ContainsNul(root)) {
        return Result<std::filesystem::path>::Failure(
            "path.root_invalid", "An approved path root cannot contain NUL characters.");
    }
    std::error_code error;
    auto canonical = std::filesystem::canonical(root, error);
    if (error || !std::filesystem::is_directory(canonical, error) || error) {
        return Result<std::filesystem::path>::Failure(
            "path.root_invalid",
            "The approved path root does not resolve to an existing directory.");
    }
    return Result<std::filesystem::path>::Success(std::move(canonical));
}

inline Result<std::filesystem::path> ResolveExistingAbsolute(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate) {
    if (candidate.empty() || !candidate.is_absolute() || ContainsNul(candidate)) {
        return Result<std::filesystem::path>::Failure(
            "path.resolved_path_invalid",
            "An emitted path must be absolute and contain no NUL characters.");
    }
    auto canonicalRoot = CanonicalRoot(root);
    if (!canonicalRoot) return canonicalRoot;
    std::error_code error;
    auto canonicalCandidate = std::filesystem::canonical(candidate, error);
    if (error) {
        return Result<std::filesystem::path>::Failure(
            "path.target_unavailable",
            "The configured path does not resolve to an existing target.");
    }
    if (!IsWithin(canonicalRoot.Value(), canonicalCandidate)) {
        return Result<std::filesystem::path>::Failure(
            "path.outside_approved_root",
            "The configured path resolves outside its approved root.");
    }
    return Result<std::filesystem::path>::Success(
        std::move(canonicalCandidate));
}

inline Result<std::filesystem::path> ResolveCreatableAbsolute(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate) {
    if (candidate.empty() || !candidate.is_absolute() || ContainsNul(candidate)) {
        return Result<std::filesystem::path>::Failure(
            "path.resolved_path_invalid",
            "An emitted path must be absolute and contain no NUL characters.");
    }
    auto canonicalRoot = CanonicalRoot(root);
    if (!canonicalRoot) return canonicalRoot;

    const auto normalized = candidate.lexically_normal();
    auto ancestor = normalized;
    std::error_code error;
    while (true) {
        const bool ancestorExists = std::filesystem::exists(ancestor, error);
        if (error) {
            return Result<std::filesystem::path>::Failure(
                "path.target_inspection_failed",
                "The configured path ancestor could not be inspected.");
        }
        if (ancestorExists) break;
        const auto parent = ancestor.parent_path();
        if (parent == ancestor || parent.empty()) {
            return Result<std::filesystem::path>::Failure(
                "path.target_unavailable",
                "The configured path has no existing ancestor.");
        }
        ancestor = parent;
    }

    auto canonicalAncestor = std::filesystem::canonical(ancestor, error);
    if (error) {
        return Result<std::filesystem::path>::Failure(
            "path.target_unavailable",
            "The configured path ancestor could not be canonicalized.");
    }
    if (!std::filesystem::is_directory(canonicalAncestor, error) || error) {
        return Result<std::filesystem::path>::Failure(
            "path.creation_ancestor_not_directory",
            "A creatable path requires an existing directory ancestor.");
    }
    if (!IsWithin(canonicalRoot.Value(), canonicalAncestor)) {
        return Result<std::filesystem::path>::Failure(
            "path.outside_approved_root",
            "The configured path resolves outside its approved root.");
    }
    auto suffix = normalized.lexically_relative(ancestor);
    auto resolved = (canonicalAncestor / suffix).lexically_normal();
    if (!IsWithin(canonicalRoot.Value(), resolved)) {
        return Result<std::filesystem::path>::Failure(
            "path.outside_approved_root",
            "The configured path resolves outside its approved root.");
    }
    return Result<std::filesystem::path>::Success(std::move(resolved));
}

}  // namespace path_contract_detail

inline Result<void> ValidateLogicalPath(std::string_view value) {
    if (value.empty()) {
        return Result<void>::Failure(
            "path.logical_empty", "A persisted logical path cannot be empty.");
    }
    if (value.find('\0') != std::string_view::npos) {
        return Result<void>::Failure(
            "path.logical_nul", "A persisted logical path cannot contain a NUL byte.");
    }
    if (value.find('\\') != std::string_view::npos) {
        return Result<void>::Failure(
            "path.logical_separator_invalid",
            "A persisted logical path must use '/' separators.");
    }
    if (value.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(value[0])) != 0 &&
        value[1] == ':') {
        return Result<void>::Failure(
            "path.logical_rooted",
            "A persisted logical path cannot contain a drive root.");
    }
    const std::filesystem::path path{std::string(value)};
    if (path.is_absolute() || path.has_root_path()) {
        return Result<void>::Failure(
            "path.logical_rooted",
            "A persisted logical path must be relative.");
    }
    for (const auto& component : path) {
        if (component == "." || component == "..") {
            return Result<void>::Failure(
                "path.logical_segment_invalid",
                "A persisted logical path cannot contain '.' or '..' segments.");
        }
    }
    return Result<void>::Success();
}

inline Result<std::filesystem::path> CanonicalizeApprovedRoot(
    const std::filesystem::path& root) {
    return path_contract_detail::CanonicalRoot(root);
}

inline Result<std::filesystem::path> ResolveExistingPathWithinRoot(
    const std::filesystem::path& root,
    std::string_view logicalPath) {
    auto logical = ValidateLogicalPath(logicalPath);
    if (!logical) {
        return Result<std::filesystem::path>::Failure(logical.GetError());
    }
    auto canonicalRoot = path_contract_detail::CanonicalRoot(root);
    if (!canonicalRoot) return canonicalRoot;
    return path_contract_detail::ResolveExistingAbsolute(
        canonicalRoot.Value(),
        canonicalRoot.Value() / std::filesystem::path{std::string(logicalPath)});
}

inline Result<std::filesystem::path> ResolveCreatablePathWithinRoot(
    const std::filesystem::path& root,
    std::string_view logicalPath) {
    auto logical = ValidateLogicalPath(logicalPath);
    if (!logical) {
        return Result<std::filesystem::path>::Failure(logical.GetError());
    }
    auto canonicalRoot = path_contract_detail::CanonicalRoot(root);
    if (!canonicalRoot) return canonicalRoot;
    return path_contract_detail::ResolveCreatableAbsolute(
        canonicalRoot.Value(),
        canonicalRoot.Value() / std::filesystem::path{std::string(logicalPath)});
}

inline Result<std::filesystem::path> ValidateExistingPathWithinRoot(
    const std::filesystem::path& root,
    const std::filesystem::path& absolutePath) {
    return path_contract_detail::ResolveExistingAbsolute(root, absolutePath);
}

inline Result<std::filesystem::path> ValidateCreatablePathWithinRoot(
    const std::filesystem::path& root,
    const std::filesystem::path& absolutePath) {
    return path_contract_detail::ResolveCreatableAbsolute(root, absolutePath);
}

}  // namespace tye::project

#endif  // TYE_COMMON_PATH_CONTRACT_HPP

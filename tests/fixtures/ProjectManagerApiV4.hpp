#ifndef TYE_TEST_PROJECT_MANAGER_API_V4_HPP
#define TYE_TEST_PROJECT_MANAGER_API_V4_HPP

#include <cstddef>
#include <cstdint>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::project::abi_v4 {

struct StringView final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

enum class ProjectValidationMode : std::uint8_t {
    Release = 0,
    Debug = 1,
    Safe = 2,
};

struct ProjectOpenRequest final {
    std::uint32_t StructSize = sizeof(ProjectOpenRequest);
    StringView ProjectRoot;
    StringView LaunchProfile;
};

using SetProjectIdentityFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;
using SetCacheRootFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using AddInputDependencyFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using SetResourceRootsFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;

enum class ProjectResourceDirtyPolicy : std::uint8_t {
    Reject = 0,
};

struct ProjectResourceUpdateView final {
    std::uint32_t StructSize = sizeof(ProjectResourceUpdateView);
    std::uint32_t PollMilliseconds = 250;
    std::uint64_t MaxPendingBytes = 256ull * 1024ull * 1024ull;
    std::uint64_t MaxPendingBytesPerSource = 64ull * 1024ull * 1024ull;
    std::uint32_t MaxConcurrentPrepares = 2;
    std::uint8_t Watch = 1;
    ProjectResourceDirtyPolicy DirtyPolicy =
        ProjectResourceDirtyPolicy::Reject;
    std::uint16_t Reserved = 0;
};

using SetResourceUpdatePolicyFunction = std::uint32_t (*)(
    void*, const ProjectResourceUpdateView*,
    ::tye::abi::ModuleError*) noexcept;
using AddDataCatalogFunction = std::uint32_t (*)(
    void*, StringView, StringView, StringView,
    ::tye::abi::ModuleError*) noexcept;
using AddImporterFunction = std::uint32_t (*)(
    void*, StringView, StringView, StringView, StringView,
    const StringView*, std::uint32_t,
    ::tye::abi::ModuleError*) noexcept;
using AddModuleFunction = std::uint32_t (*)(
    void*, StringView, std::uint32_t, ::tye::abi::ModuleError*) noexcept;
using AddStaticInstallFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using AddWorldFunction = std::uint32_t (*)(
    void*, StringView, StringView, ProjectValidationMode,
    ::tye::abi::ModuleError*) noexcept;
using AddWorldInstallFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;

struct ProjectPlanSink final {
    std::uint32_t StructSize = sizeof(ProjectPlanSink);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    SetProjectIdentityFunction SetIdentity = nullptr;
    SetCacheRootFunction SetCacheRoot = nullptr;
    AddInputDependencyFunction AddInputDependency = nullptr;
    SetResourceRootsFunction SetResourceRoots = nullptr;
    SetResourceUpdatePolicyFunction SetResourceUpdatePolicy = nullptr;
    AddDataCatalogFunction AddDataCatalog = nullptr;
    AddImporterFunction AddImporter = nullptr;
    AddModuleFunction AddModule = nullptr;
    AddStaticInstallFunction AddStaticInstall = nullptr;
    AddWorldFunction AddWorld = nullptr;
    AddWorldInstallFunction AddWorldInstall = nullptr;
};

struct ProjectSessionHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

struct ProjectPlanCandidateHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

enum class ProjectRefreshKind : std::uint8_t {
    Unchanged,
    CandidateReady,
};

struct ProjectRefreshResult final {
    std::uint32_t StructSize = sizeof(ProjectRefreshResult);
    ProjectRefreshKind Kind = ProjectRefreshKind::Unchanged;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint64_t ObservedGeneration = 0;
    ProjectPlanCandidateHandle Candidate;
    std::uint64_t CandidateFingerprint = 0;
};

enum class ProjectCommitStatus : std::uint8_t {
    Committed = 0,
    Stale = 1,
    RetryableFailure = 2,
};

struct ProjectCommitResult final {
    std::uint32_t StructSize = sizeof(ProjectCommitResult);
    ProjectCommitStatus Status = ProjectCommitStatus::RetryableFailure;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint64_t CommittedGeneration = 0;
    ProjectPlanCandidateHandle Candidate;
    std::uint64_t CandidateFingerprint = 0;
};

struct ProjectManagerApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.manager");
    static constexpr std::uint32_t TyeCapabilityVersion = 4;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x831697e210bd84d5ull;

    std::uint32_t StructSize = sizeof(ProjectManagerApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*OpenProject)(
        void*, const ProjectOpenRequest*, ProjectSessionHandle*,
        ProjectPlanSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*PrepareRefresh)(
        void*, ProjectSessionHandle, ProjectRefreshResult*, ProjectPlanSink*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*CommitRefresh)(
        void*, ProjectSessionHandle, ProjectPlanCandidateHandle,
        ProjectCommitResult*, ::tye::abi::ModuleError*) noexcept = nullptr;
    void (*CancelRefresh)(
        void*, ProjectSessionHandle,
        ProjectPlanCandidateHandle) noexcept = nullptr;
    std::uint32_t (*CloseProject)(
        void*, ProjectSessionHandle,
        ::tye::abi::ModuleError*) noexcept = nullptr;
};

}  // namespace tye::project::abi_v4

#endif  // TYE_TEST_PROJECT_MANAGER_API_V4_HPP

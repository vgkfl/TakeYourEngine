#include <cstddef>
#include "../fixtures/ProjectManagerApiV4.hpp"
#include <cstdint>
#include <type_traits>

#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectSourcePlanApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectContextApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorFileApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>

namespace project_abi = tye::project::abi;

static_assert(std::is_standard_layout_v<project_abi::ProjectContextV1>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectContextV1>);
static_assert(tye::CapabilityInterface<project_abi::ProjectAssetApi>);
static_assert(project_abi::ProjectAssetApi::TyeCapabilityVersion==4);
static_assert(std::is_standard_layout_v<project_abi::ProjectAssetPath> && std::is_trivially_copyable_v<project_abi::ProjectAssetPath>);
static_assert(sizeof(project_abi::ProjectAssetApi)==16+5*sizeof(void*));
static_assert(project_abi::ProjectAuthorFileApi::TyeCapabilityVersion==3);
static_assert(sizeof(project_abi::ProjectAuthorFileApi)==16+7*sizeof(void*));
static_assert(sizeof(project_abi::AuthorFileChange)==40 && offsetof(project_abi::AuthorFileChange,Bytes)==24);
static_assert(project_abi::ProjectWorkspacePanelApi::TyeCapabilityVersion == 6);
static_assert(std::is_standard_layout_v<project_abi::WorkspaceProjectBinding>);
static_assert(sizeof(project_abi::ProjectWorkspacePanelApi)==16+3*sizeof(void*));

static_assert(tye::CapabilityInterface<project_abi::ProjectManagerApi>);
static_assert(tye::CapabilityInterface<project_abi::ProjectSourcePlanApi>);
static_assert(std::is_standard_layout_v<project_abi::ProjectSourcePlanApi>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectSourcePlanApi>);
static_assert(sizeof(project_abi::ProjectSourcePlanApi) == 16 + sizeof(void*));
static_assert(tye::CapabilityInterface<project_abi::ProjectProfileEditApi>);
static_assert(tye::CapabilityInterface<project_abi::ProjectPluginInstallApi>);
static_assert(tye::CapabilityInterface<project_abi::ProjectSettingsApi>);
static_assert(project_abi::ProjectProfileEditApi::TyeCapabilityVersion == 8);
static_assert(project_abi::ProjectPluginInstallApi::TyeCapabilityVersion == 3);
static_assert(std::is_standard_layout_v<project_abi::StringView>);
static_assert(std::is_standard_layout_v<project_abi::ProjectOpenRequest>);
static_assert(std::is_standard_layout_v<project_abi::ProjectPlanSink>);
static_assert(std::is_standard_layout_v<project_abi::ProjectRefreshResult>);
static_assert(std::is_standard_layout_v<project_abi::ProjectCommitResult>);
static_assert(std::is_standard_layout_v<project_abi::ProjectManagerApi>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectManagerApi>);
static_assert(std::is_standard_layout_v<project_abi::ProjectProfileEditApi>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectProfileEditApi>);
static_assert(std::is_standard_layout_v<project_abi::ProjectProfileEditOperation>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectProfileEditOperation>);
static_assert(sizeof(project_abi::ProjectProfileEditHandle) == sizeof(std::uint64_t));
static_assert(sizeof(project_abi::ProjectProfileEditApi) == 16 + 7 * sizeof(void*));
static_assert(std::is_standard_layout_v<project_abi::ProjectProfileSelectionView>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectProfileSelectionView>);
static_assert(sizeof(project_abi::ProjectPluginInstallApi) == 16 + 2 * sizeof(void*));
static_assert(std::is_standard_layout_v<project_abi::ProjectPluginInfoView>);
static_assert(std::is_standard_layout_v<project_abi::ProjectSettingsView>);
static_assert(sizeof(project_abi::ProjectSettingsApi) == 16 + 3 * sizeof(void*));
static_assert(project_abi::ProjectSettingsApi::TyeCapabilityVersion==2);

static_assert(sizeof(project_abi::ProjectSessionHandle) == sizeof(std::uint64_t));
static_assert(
    sizeof(project_abi::ProjectPlanCandidateHandle) == sizeof(std::uint64_t));
static_assert(sizeof(project_abi::ProjectRefreshResult) == 32);
static_assert(offsetof(project_abi::ProjectRefreshResult, Kind) == 4);
static_assert(offsetof(project_abi::ProjectRefreshResult, ObservedGeneration) == 8);
static_assert(offsetof(project_abi::ProjectRefreshResult, Candidate) == 16);
static_assert(
    offsetof(project_abi::ProjectRefreshResult, CandidateFingerprint) == 24);
static_assert(sizeof(project_abi::ProjectCommitResult) == 32);
static_assert(offsetof(project_abi::ProjectCommitResult, Status) == 4);
static_assert(
    offsetof(project_abi::ProjectCommitResult, CommittedGeneration) == 8);
static_assert(offsetof(project_abi::ProjectCommitResult, Candidate) == 16);
static_assert(
    offsetof(project_abi::ProjectCommitResult, CandidateFingerprint) == 24);

static_assert(offsetof(project_abi::ProjectManagerApi, Context) == 8);
static_assert(offsetof(project_abi::ProjectManagerApi, OpenProject) == 16);
static_assert(
    offsetof(project_abi::ProjectManagerApi, CloseProject) ==
    16 + 4 * sizeof(void*));
static_assert(
    sizeof(project_abi::ProjectManagerApi) == 16 + 5 * sizeof(void*));
static_assert(project_abi::ProjectManagerApi::TyeCapabilityVersion == 8);
static_assert(
    project_abi::ProjectManagerApi::TyeCapabilityContractHash ==
    tye::MakeTypeId("tye.project.manager.v8;world-optional-command-selection"));

int main() {
    return 0;
}

static_assert(tye::project::abi_v4::ProjectManagerApi::TyeCapabilityVersion == 4);
static_assert(tye::project::abi_v4::ProjectManagerApi::TyeCapabilityContractHash ==
              0x831697e210bd84d5ull);
static_assert(sizeof(tye::project::abi_v4::ProjectPlanSink) == 16 + 11 * sizeof(void*));
static_assert(sizeof(tye::project::abi_v4::ProjectManagerApi) == 16 + 5 * sizeof(void*));
static_assert(sizeof(project_abi::ProjectPlanSink) == 16 + 15 * sizeof(void*));
static_assert(offsetof(project_abi::ProjectPlanSink, AddResourceRepresentation) ==
              sizeof(tye::project::abi_v4::ProjectPlanSink));
static_assert(offsetof(project_abi::ProjectPlanSink, AddWorldCommandPortDependency) ==
              sizeof(tye::project::abi_v4::ProjectPlanSink) + sizeof(void*));
static_assert(offsetof(project_abi::ProjectPlanSink, SetWorldStartActive) ==
              sizeof(tye::project::abi_v4::ProjectPlanSink) + 2 * sizeof(void*));
static_assert(offsetof(project_abi::ProjectPlanSink, AddWorldOptionalCommand) ==
              sizeof(tye::project::abi_v4::ProjectPlanSink) + 3 * sizeof(void*));
static_assert(std::is_standard_layout_v<project_abi::ProjectResourceRepresentationView>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectResourceRepresentationView>);
static_assert(offsetof(project_abi::ProjectResourceRepresentationView, StableType) == 8);
static_assert(offsetof(project_abi::ProjectResourceRepresentationView, CatalogId) == 32);
static_assert(sizeof(project_abi::ProjectResourceRepresentationView) == 72);

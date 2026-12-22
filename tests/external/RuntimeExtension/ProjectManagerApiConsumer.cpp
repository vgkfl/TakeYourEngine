#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectContextApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectWorkspacePanelApi.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonString.hpp>

namespace project_abi = tye::project::abi;

static_assert(tye::CapabilityInterface<project_abi::ProjectManagerApi>);
static_assert(std::is_standard_layout_v<project_abi::ProjectManagerApi>);
static_assert(std::is_trivially_copyable_v<project_abi::ProjectManagerApi>);
static_assert(offsetof(project_abi::ProjectManagerApi, Context) == 8);
static_assert(offsetof(project_abi::ProjectManagerApi, OpenProject) == 16);
static_assert(
    sizeof(project_abi::ProjectManagerApi) == 16 + 5 * sizeof(void*));
static_assert(
    project_abi::ProjectManagerApi::TyeCapabilityVersion == 8);
static_assert(
    project_abi::ProjectManagerApi::TyeCapabilityContractHash ==
    tye::MakeTypeId("tye.project.manager.v8;world-optional-command-selection"));

static_assert(sizeof(project_abi::ProjectResourceRepresentationView) == 72);
static_assert(sizeof(project_abi::ProjectPlanSink) == 16 + 15 * sizeof(void*));

int main() {
    [[maybe_unused]] project_abi::ProjectManagerApi api{};
    static_assert(project_abi::ProjectWorkspacePanelApi::TyeCapabilityVersion == 6);
    static_assert(std::is_trivially_copyable_v<project_abi::ProjectContextV1>);
    std::size_t position=0;
    std::string decoded;
    if (!tye::DecodeJsonString(R"("\ud83d\ude00")",position,decoded) || decoded!="😀") return 1;
    return 0;
}

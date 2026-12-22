#include "control/WorldEditorControl.hpp"
#include "../../../Assets/Editor/ContentEditor.hpp"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <array>
namespace {
using namespace tye;
constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{{"tye.editor", 10}, {"0.1.0", 5}, {"1.0.0", 5}},
};
constexpr std::array<abi::StringView, 0> Services{};
constexpr std::array<abi::DataTypeDescriptor, 0> Data{};
constexpr std::uint32_t ContentEditorInterface=1;
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<workspace::ContentEditorControl>(
        MakeTypeId("tye.project.workspace.content_editor"),{"Project content author",22},
        abi::ObjectScope::Static,abi::ControlAccessRead,1,sizeof(ContentEditorInterface),
        MakeTypeId("tye.project.workspace.content_editor.v1"),&ContentEditorInterface),
    abi::MakeHostInjectedControlDescriptor<workspace::WorldEditorControl>(
        MakeTypeId("tye.project.workspace.editor.control"), {"Project World editor", 20},
        MakeTypeId("tye.project.workspace.editor.control.v1")),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> Loaders{};
const auto AuthorValidation=[] {auto value=workspace::ContentDefinitions::Validation;value.ValidateAsset=&workspace_renderer::MaterialAuthor::ValidateAsset;return value;}();
const std::array Capabilities{abi::CapabilityDescriptor{scene_content::ContentValidationApi::TyeCapabilityId,{"Content validation",18},
    scene_content::ContentValidationApi::TyeCapabilityVersion,sizeof(scene_content::ContentValidationApi),scene_content::ContentValidationApi::TyeCapabilityContractHash,&AuthorValidation}};
const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary, {"tye.project.workspace.editor", 28},
    {"Project workspace editor", 24}, {"1.0.0", 5}, Dependencies, Services,
    Data, Controls, Launchers, Loaders, Capabilities);
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)

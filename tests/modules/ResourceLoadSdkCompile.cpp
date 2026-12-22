#include <type_traits>
#include <utility>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace {
struct Scene { static constexpr auto TyeStableTypeName = "test.sdk.scene"; };
using namespace tye;
static_assert(sizeof(TyeResourceViewKeyV1) == 24);
static_assert(sizeof(TyeResourceViewArrayV1) == 56);
static_assert(sizeof(TyeResourceViewExportV1) == 496);
static_assert(sizeof(TyeResourceViewContractV1) == 280);
static_assert(sizeof(TyeAbiResourceViewRequestV1) == 88);
static_assert(sizeof(TyeAbiResourceViewV1) == 552);
static_assert(offsetof(TyeAbiResourceViewV1, Arrays) == 72);
static_assert(sizeof(TyeAbiResourceViewHostV1) == 72);
static_assert(std::is_standard_layout_v<TyeAbiResourceViewV1>);
static_assert(std::is_trivially_copyable_v<TyeAbiResourceViewV1>);
static_assert(sizeof(TyeAbiResourceNativeRequestV1) == 80);
static_assert(sizeof(TyeAbiResourceNativeViewV1) == 96);
static_assert(sizeof(TyeAbiResourceNativeHostV1) == 72);
static_assert(std::is_standard_layout_v<TyeAbiResourceNativeViewV1>);
static_assert(std::is_trivially_copyable_v<TyeAbiResourceNativeViewV1>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Read(std::declval<ResourcePreparedReadBinding<Scene>&>())),
    Result<ResourcePreparedLease<const Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Write(std::declval<ResourcePreparedWriteBinding<Scene>&>())),
    Result<ResourcePreparedLease<Scene>>>);
static_assert(!std::is_convertible_v<ReadOnlyHandle<Scene>, Handle<Scene>>);
static_assert(!std::is_convertible_v<ResourceLoadDeclaration<Scene>, Handle<Scene>>);
static_assert(!std::is_convertible_v<ResourceReadOnlyLoadDeclaration<Scene>, ReadOnlyHandle<Scene>>);
static_assert(std::is_same_v<decltype(std::declval<CommandBindContext&>().DeclareLoad<Scene>("scene")),
    Result<ResourceLoadDeclaration<Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandBindContext&>().DeclareLoadToRead<Scene>("scene")),
    Result<ResourceReadOnlyLoadDeclaration<Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandBindContext&>().Read(std::declval<ResourceReadOnlyLoadDeclaration<Scene>&>())),
    Result<ResourcePreparedReadBinding<Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandBindContext&>().Write(std::declval<ResourceLoadDeclaration<Scene>&>())),
    Result<ResourcePreparedWriteBinding<Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Resolve(std::declval<ResourceReadOnlyLoadDeclaration<Scene>&>())),
    Result<ReadOnlyHandle<Scene>>>);
static_assert(std::is_same_v<decltype(std::declval<CommandRunContext&>().Resolve(std::declval<ResourceLoadDeclaration<Scene>&>())),
    Result<Handle<Scene>>>);
}

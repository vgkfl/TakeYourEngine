#include <FBXClipView/include/Interface/tye/fbx/ClipView.h>
#include <FBXMeshView/include/Interface/tye/fbx/MeshView.h>
#include <FBXSkinView/include/Interface/tye/fbx/SkinView.h>
#include <FBXMaterialView/include/Interface/tye/fbx/MaterialView.h>
#include <ImageView/include/Interface/tye/image/ImageView.h>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptAuthoringApi.h>
#include <stddef.h>
#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>
_Static_assert(TYE_RESOURCE_IMPORTER_VERSION==2,"source import metadata protocol");
_Static_assert(sizeof(TyeResourceImportRequestV1)==96,"complete source and metadata request");
_Static_assert(offsetof(TyeResourceImportRequestV1,SourceMetadata)==72,"source metadata offset");
_Static_assert(sizeof(TyePlanBindInstanceV1)==56,"source binding instance layout");
_Static_assert(offsetof(TyePlanBindInstanceV1,Acquire)==40,"source binding acquisition");
_Static_assert(sizeof(TyePlanBindInstancesViewV1)==32,"source binding view layout");
_Static_assert(sizeof(TyeScriptAuthoringRemovalV1)==24,"script removal layout");
_Static_assert(offsetof(TyeScriptAuthoringRemovalV1,Type)==16,"script removal type identity");
int main(void){TyeFbxClipTrackV1 track={0};TyeImageInfoV1 image={0};return track.SampleCount || image.Width;}

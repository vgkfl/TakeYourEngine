#include <Ecs/include/Interface/tye/ecs/SceneView.h>
_Static_assert(TYE_REAL_SCENE_VIEW_ID == UINT64_C(0x491cf8bd602a3e75), "view id");
_Static_assert(TYE_REAL_SCENE_VIEW_HASH == UINT64_C(0x739d06a4c81ef252), "view hash");
_Static_assert(TYE_REAL_SCENE_VIEW_VERSION == 1, "view version");
_Static_assert(TYE_REAL_SCENE_ARRAY_ID == UINT64_C(0x38b27a94f561dce0), "array id");
_Static_assert(TYE_REAL_SCENE_ELEMENT_FORMAT == UINT64_C(0x851fdb692c073ea4), "element format");
int main(void) {
    const TyeRealSceneViewElementV1 scene = {3, 2};
    return scene.SpawnCount == 3 && scene.SceneVersion == 2 ? 0 : 1;
}

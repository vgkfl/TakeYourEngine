#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>
#include <WavView/include/Interface/tye/wav/PcmView.h>
_Static_assert(sizeof(TyeWavPcmInfoV1)==16,"PCM info layout");
int main(void) {
    TyeResourceImporterV1 importer = {0};
    importer.StructSize = sizeof(importer);
    return importer.StructSize == sizeof(TyeResourceImporterV1) ? 0 : 1;
}

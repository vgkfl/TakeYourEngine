// Instrument the actual generated descriptor in this fixture TU only.
#define TransformTrsCatalog UninstrumentedCatalog
#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#undef TransformTrsCatalog
#include "Probe.hpp"

namespace tye::generated_data_layout {
TrsLayoutProbe Probe;
const DataLayoutCatalogApi TransformTrsCatalog{sizeof(DataLayoutCatalogApi),0,&Probe,
    [](void* context,TypeId type,TyeDataLayoutV1* output,abi::ModuleError* error) noexcept {
        static_cast<TrsLayoutProbe*>(context)->Descriptions.fetch_add(1);
        auto result=UninstrumentedCatalog.Describe(nullptr,type,output,error);
#if defined(TYE_TEST_BAD_TRS_SEMANTICS)
        if(result)output->Semantics^=1;
#endif
        return result;
    }};
}
#include "../../../modules/ordinary/Transform/module.cpp"

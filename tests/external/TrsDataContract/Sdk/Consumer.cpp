#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
static_assert(tye::CapabilityInterface<tye::DataLayoutCatalogApi>);
static_assert(sizeof(TyeDataLayoutV1)==64);
static_assert(tye::generated_data_layout::Definition<TyeTransformTrsV3>::Layout.FieldCount==10);
int main(){
    using Contract=tye::generated_data_layout::Definition<TyeTransformTrsV3>;
    return tye::PreparedDataLayout::Prepare(Contract::Layout,Contract::Layout)?0:1;
}

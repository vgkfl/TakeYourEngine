#include <ModuleSdk/include/Interface/tye/data/DataLayoutCApi.h>
#include <stddef.h>
_Static_assert(sizeof(TyeDataLayoutFieldV1)==40,"Fixed field record");
_Static_assert(sizeof(TyeDataLayoutV1)==64,"Fixed contract record");
_Static_assert(offsetof(TyeDataLayoutV1,Fields)==56,"Contract array pointer");
_Static_assert(offsetof(TyeDataLayoutV1,Semantics)==24,"Semantic identity");
int main(void){return TYE_DATA_LAYOUT_RECORD_VERSION==1?0:1;}

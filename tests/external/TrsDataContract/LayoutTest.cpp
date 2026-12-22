#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <array>
#include <cstring>
#include <cstdio>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>

namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
constexpr std::array<tye::ResourceLayoutField,3> OldFields{{{1,2,0,12,4},{3,4,12,16,4},{5,6,28,12,4}}};
static_assert(tye::MakeResourceRuntimeLayoutHash(9,3,40,4,OldFields)==0x1e3c359cf221572cull);
static_assert(sizeof(TyeDataLayoutV1)==64 && sizeof(TyeDataLayoutFieldV1)==40);
static_assert(offsetof(TyeDataLayoutV1,Fields)==56);
}
int main(){
    try {
        using Contract=tye::generated_data_layout::Definition<TyeTransformTrsV3>;
        Check(Contract::Layout.FieldCount==10 && Contract::Layout.ElementBytes==sizeof(TyeTransformTrsV3),"Generated TRS shape");
        auto prepared=tye::PreparedDataLayout::Prepare(Contract::Layout,Contract::Layout);
        Check(prepared && prepared.Value().IsValid(),"Prepare generated TRS");
        auto bad=Contract::Layout;bad.Semantics^=1;
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"Same bytes with different semantics must reject");
        bad=Contract::Layout;bad.Version++;
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"Version mismatch must reject");
        bad=Contract::Layout;bad.ElementAlignment=16;
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"Invalid size/alignment must reject");
        auto fields=Contract::Fields;
        fields[1].Name=fields[0].Name;
        bad=Contract::Layout;bad.Fields=fields.data();
        bad.LayoutHash=tye::MakeDataLayoutHash(bad.Type,bad.Version,bad.ElementBytes,bad.ElementAlignment,fields);
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"Duplicate semantic fields must reject");
        fields=Contract::Fields;fields[0].Type^=7;
        bad=Contract::Layout;bad.Fields=fields.data();
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"A supplied fingerprint must not hide field mismatch");
        const auto page=static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
        void* memory=::mmap(nullptr,page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
        Check(memory!=MAP_FAILED,"Allocate descriptor guard page");
        std::memcpy(memory,Contract::Fields.data(),sizeof(Contract::Fields));
        auto transient=Contract::Layout;transient.Fields=static_cast<TyeDataLayoutFieldV1*>(memory);
        auto bound=tye::PreparedDataLayout::Prepare(Contract::Layout,transient);
        Check(bool(bound),"Prepare temporary descriptor");
        Check(::mprotect(memory,page,PROT_NONE)==0,"Protect retired descriptor storage");
        for(unsigned frame=0;frame<10000;++frame)
            Check(bound.Value().IsValid() && bound.Value().ElementBytes()==40 &&
                bound.Value().LayoutHash()==Contract::Layout.LayoutHash,"Prepared plan must not reread field arrays");
        bad=Contract::Layout;bad.StructSize=0;bad.Fields=static_cast<TyeDataLayoutFieldV1*>(memory);
        Check(!tye::PreparedDataLayout::Prepare(Contract::Layout,bad),"Short metadata must reject before fields");
        ::munmap(memory,page);
        std::puts("TRS layout: generated fields, legacy hash, semantic/layout rejection, no retired metadata reads=ok");
        return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"%s\n",error.what());return 1;}
}

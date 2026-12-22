#include "packages/Image/Runtime/ImageView/base/ImageViewCodec.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>

namespace {
void Check(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
struct Writer final:tye::ResourceWriter {
    std::vector<std::uint8_t> Bytes;
    bool WriteBytes(const void* data,std::size_t count) noexcept override {
        try {
            const auto* first=static_cast<const std::uint8_t*>(data);
            Bytes.insert(Bytes.end(),first,first+count);return true;
        } catch(...) {return false;}
    }
};
struct Reader final:tye::ResourceReader {
    std::span<const std::uint8_t> Bytes;std::size_t At=0;void* DecodedPixels=nullptr;
    explicit Reader(std::span<const std::uint8_t> bytes):Bytes(bytes){}
    bool ReadBytes(void* data,std::size_t count) noexcept override {
        if(count>Remaining())return false;
        std::memcpy(data,Bytes.data()+At,count);At+=count;
        if(count>16)DecodedPixels=data;
        return true;
    }
    std::size_t Remaining()const noexcept override{return Bytes.size()-At;}
    std::uint32_t SourceSchemaVersion()const noexcept override{return 2;}
};
using Payload=tye::image_view::Payload;
struct Storage final {
    alignas(Payload) std::array<std::byte,sizeof(Payload)> Bytes{};
    tye::ResourceObjectStorage View(){return {Bytes.data(),Bytes.size(),alignof(Payload)};}
    Payload* Object(){return reinterpret_cast<Payload*>(Bytes.data());}
};
void Run(tye::image_data::Format format) {
    tye::image_data::Image image;image.Width=image.Height=512;image.RowBytes=2048;image.PixelFormat=format;
    image.Pixels.resize(512*512*4);
    for(std::size_t i=0;i<image.Pixels.size();++i)image.Pixels[i]=static_cast<std::uint8_t>(i*37);
    tye::ResourceModuleError error{};Writer encoded;tye::image_data::ImageResourceData encoding;
    Check(encoding.Serialize(&image,encoded,&error)!=0,"serialize codec fixture");
    Reader reader(encoded.Bytes);Storage original,clone,moved,invalid;
    tye::image_view::ImageViewData codec;
    Check(codec.Deserialize(reader,original.View(),&error)!=0,"decode immutable Image View backing");
    Check(original.Object()->View && original.Object()->View->Image.Pixels.data()==reader.DecodedPixels &&
        original.Object()->View->Image.Pixels==image.Pixels,"Image View copied decoded pixels into a second allocation");
    Check(codec.CopyConstruct(original.Object(),clone.View(),&error)!=0 &&
        clone.Object()->View==original.Object()->View,"clone did not share the immutable decoded backing");
    Check(codec.MoveConstruct(clone.Object(),moved.View(),&error)!=0 && moved.Object()->View==original.Object()->View &&
        !clone.Object()->View,"move lost or copied immutable backing");
    Writer reencoded;
    Check(codec.Serialize(moved.Object(),reencoded,&error)!=0 && reencoded.Bytes==encoded.Bytes,
        "shared-backing serialization changed the portable image encoding");
    const auto contract=tye::image_view::ImageViewContract();TyeResourceViewExportV1 view{};view.StructSize=sizeof(view);
    Check(contract.Export(nullptr,original.Object(),&view,&error)!=0 && view.ArrayCount==2 &&
        view.Arrays[1].Data==reader.DecodedPixels,"export did not borrow the single retained pixel array");
    auto truncated=encoded.Bytes;truncated.pop_back();Reader bad(truncated);
    Check(!codec.Deserialize(bad,invalid.View(),&error),"truncated replacement was accepted");
    codec.Destroy(original.Object());codec.Destroy(clone.Object());codec.Destroy(moved.Object());
    const auto& info=*static_cast<const TyeImageInfoV1*>(view.Arrays[0].Data);
    Check(info.Width==512 && info.Height==512 && info.Format==static_cast<std::uint32_t>(format) &&
        view.Arrays[1].ExtentBytes==image.Pixels.size() &&
        std::memcmp(view.Arrays[1].Data,image.Pixels.data(),image.Pixels.size())==0,
        "export guard did not preserve image bytes after all payload owners retired");
    contract.ReleaseGuard(nullptr,view.Guard);
}
}
int main() {
    try {
        Run(tye::image_data::Format::Rgba8Srgb);Run(tye::image_data::Format::Rgba8Linear);
        std::puts("image_view_codec: single_pixel_allocation shared_clone guarded_retirement portable_roundtrip=ok");
        return 0;
    } catch(const std::exception& error) {std::fprintf(stderr,"%s\n",error.what());return 1;}
}

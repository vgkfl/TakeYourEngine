#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string_view>

#include <Image/include/Support/tye/image/ImageDataCatalog.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>

namespace {

template <typename T>
class ScopedCF final {
public:
    explicit ScopedCF(T value = nullptr) noexcept : _value(value) {}
    ScopedCF(const ScopedCF&) = delete;
    ScopedCF& operator=(const ScopedCF&) = delete;
    ~ScopedCF() { if (_value) CFRelease(_value); }
    T get() const noexcept { return _value; }
    explicit operator bool() const noexcept { return _value != nullptr; }

private:
    T _value;
};

void CheckCancelled(const TyeResourceImportRequestV1& request) {
    if (tye::resource_author::Cancelled(request)) throw std::runtime_error("cancelled");
}

std::uint32_t Import(const TyeResourceImportRequestV1& request,
                     const TyeResourceImportSinkV1& sink,
                     TyeResourceError* error) {
    if (request.StructSize < sizeof(request) ||
        request.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        !request.SourceContents.Data || !request.SourceContents.Size ||
        request.SourceContents.Size > tye::image_data::MaxPixelBytes ||
        request.SourceContents.Size > static_cast<std::uint64_t>(std::numeric_limits<CFIndex>::max()) ||
        sink.StructSize < sizeof(sink) ||
        sink.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION) {
        tye::SetResourceModuleError(error, "image.request_invalid",
                                    "Image importer request or compressed source extent is invalid.");
        return 0;
    }
    auto settings=tye::resource_author::ImportSettings(request,"tye.image",{"flipY"});
    if(!settings){tye::SetResourceModuleError(error,settings.GetError().Code(),settings.GetError().Message());return 0;}
    auto flipY=tye::resource_author::ImportBoolean(settings.Value(),"flipY",false);
    if(!flipY){tye::SetResourceModuleError(error,flipY.GetError().Code(),flipY.GetError().Message());return 0;}
    CheckCancelled(request);
    constexpr std::array<std::uint8_t, 8> pngSignature{
        137, 80, 78, 71, 13, 10, 26, 10};
    if (request.SourceContents.Size < pngSignature.size() ||
        std::memcmp(request.SourceContents.Data, pngSignature.data(), pngSignature.size()) != 0) {
        tye::SetResourceModuleError(error, "image.decode_failed", "Source is not PNG data.");
        return 0;
    }
    const auto* sourceBytes = static_cast<const UInt8*>(request.SourceContents.Data);
    ScopedCF<CFDataRef> source(CFDataCreateWithBytesNoCopy(
        kCFAllocatorDefault, sourceBytes, static_cast<CFIndex>(request.SourceContents.Size),
        kCFAllocatorNull));
    if (!source) throw std::bad_alloc();
    ScopedCF<CGImageSourceRef> decoder(CGImageSourceCreateWithData(source.get(), nullptr));
    if (!decoder || !CGImageSourceGetCount(decoder.get())) {
        tye::SetResourceModuleError(error, "image.decode_failed", "PNG source is malformed.");
        return 0;
    }
    ScopedCF<CFDictionaryRef> properties(CGImageSourceCopyPropertiesAtIndex(decoder.get(), 0, nullptr));
    CFTypeRef widthValue = properties ? CFDictionaryGetValue(properties.get(), kCGImagePropertyPixelWidth) : nullptr;
    CFTypeRef heightValue = properties ? CFDictionaryGetValue(properties.get(), kCGImagePropertyPixelHeight) : nullptr;
    std::int64_t width = 0, height = 0;
    if (!widthValue || !heightValue ||
        CFGetTypeID(widthValue) != CFNumberGetTypeID() ||
        CFGetTypeID(heightValue) != CFNumberGetTypeID() ||
        !CFNumberGetValue(static_cast<CFNumberRef>(widthValue), kCFNumberSInt64Type, &width) ||
        !CFNumberGetValue(static_cast<CFNumberRef>(heightValue), kCFNumberSInt64Type, &height) ||
        width <= 0 || height <= 0 ||
        width > tye::image_data::MaxDimension ||
        height > tye::image_data::MaxDimension ||
        static_cast<std::uint64_t>(width) * 4 * static_cast<std::uint64_t>(height) >
            tye::image_data::MaxPixelBytes) {
        tye::SetResourceModuleError(error, "image.dimensions_invalid",
                                    "PNG dimensions exceed the RGBA8 image budget.");
        return 0;
    }
    CheckCancelled(request);
    ScopedCF<CGImageRef> sourceImage(CGImageSourceCreateImageAtIndex(decoder.get(), 0, nullptr));
    if (!sourceImage || CGImageGetWidth(sourceImage.get()) != static_cast<std::size_t>(width) ||
        CGImageGetHeight(sourceImage.get()) != static_cast<std::size_t>(height)) {
        tye::SetResourceModuleError(error, "image.decode_failed", "PNG pixels could not be decoded.");
        return 0;
    }
    // PNG data maps must bypass ICC/gamma conversion and premultiplication.
    // Use the decoder's original 8-bit RGB(A) provider bytes. This is a distinct
    // named output, selected explicitly by the resource request, never by filename.
    tye::image_data::Image linear;
    const auto alphaInfo=CGImageGetAlphaInfo(sourceImage.get());
    const auto bitmapInfo=CGImageGetBitmapInfo(sourceImage.get());
    const auto bits=CGImageGetBitsPerPixel(sourceImage.get());
    const bool rawRgb=CGImageGetBitsPerComponent(sourceImage.get())==8 &&
        CGColorSpaceGetModel(CGImageGetColorSpace(sourceImage.get()))==kCGColorSpaceModelRGB &&
        ((bits==24 && alphaInfo==kCGImageAlphaNone) ||
         (bits==32 && (alphaInfo==kCGImageAlphaLast || alphaInfo==kCGImageAlphaNoneSkipLast))) &&
        (bitmapInfo&kCGBitmapByteOrderMask)!=kCGBitmapByteOrder32Little;
    if(rawRgb) {
        ScopedCF<CFDataRef> raw(CGDataProviderCopyData(CGImageGetDataProvider(sourceImage.get())));
        const auto stride=CGImageGetBytesPerRow(sourceImage.get());
        const auto channels=bits/8;
        if(!raw || stride<static_cast<std::size_t>(width)*channels ||
           CFDataGetLength(raw.get())<static_cast<CFIndex>(stride*height)) {
            tye::SetResourceModuleError(error,"image.data_decode_failed","PNG data-map extent is invalid.");return 0;
        }
        linear.Width=static_cast<std::uint32_t>(width);linear.Height=static_cast<std::uint32_t>(height);
        linear.RowBytes=linear.Width*4;linear.PixelFormat=tye::image_data::Format::Rgba8Linear;
        linear.Pixels.resize(static_cast<std::size_t>(linear.RowBytes)*linear.Height);
        const auto* bytes=CFDataGetBytePtr(raw.get());
        for(unsigned y=0;y<linear.Height;++y) {
            CheckCancelled(request);
            for(unsigned x=0;x<linear.Width;++x) {
                const auto* source=bytes+y*stride+x*channels;
                auto* pixel=linear.Pixels.data()+y*linear.RowBytes+x*4;
                std::copy_n(source,3,pixel);pixel[3]=alphaInfo==kCGImageAlphaLast?source[3]:255;
            }
        }
    }
    tye::image_data::Image image;
    image.Width = static_cast<std::uint32_t>(width);
    image.Height = static_cast<std::uint32_t>(height);
    image.RowBytes = image.Width * 4;
    image.Pixels.resize(static_cast<std::size_t>(image.RowBytes) * image.Height);
    ScopedCF<CGColorSpaceRef> colorSpace(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    if (!colorSpace) throw std::bad_alloc();
    ScopedCF<CGContextRef> context(CGBitmapContextCreate(
        image.Pixels.data(), image.Width, image.Height, 8, image.RowBytes,
        colorSpace.get(),
        static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) |
            static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big)));
    if (!context) {
        tye::SetResourceModuleError(error, "image.decode_failed", "RGBA8 bitmap conversion failed.");
        return 0;
    }
    CGContextSetBlendMode(context.get(), kCGBlendModeCopy);
    CGContextDrawImage(context.get(), CGRectMake(0, 0, image.Width, image.Height), sourceImage.get());
    CheckCancelled(request);
    for (std::size_t pixel = 0; pixel < image.Pixels.size(); pixel += 4) {
        if ((pixel & ((1u << 20) - 1)) == 0) CheckCancelled(request);
        const auto alpha = image.Pixels[pixel + 3];
        if (!alpha) {
            image.Pixels[pixel] = image.Pixels[pixel + 1] = image.Pixels[pixel + 2] = 0;
        } else if (alpha != 255) {
            for (std::size_t channel = 0; channel < 3; ++channel) {
                image.Pixels[pixel + channel] = static_cast<std::uint8_t>(std::min(255u,
                    (static_cast<unsigned>(image.Pixels[pixel + channel]) * 255u + alpha / 2u) / alpha));
            }
        }
    }
    CheckCancelled(request);
    if(flipY.Value())for(auto* value:{&image,&linear})if(!value->Pixels.empty())for(std::uint32_t row=0;row<value->Height/2;++row){
        CheckCancelled(request);auto* first=value->Pixels.data()+std::size_t(row)*value->RowBytes;
        auto* last=value->Pixels.data()+std::size_t(value->Height-1-row)*value->RowBytes;std::swap_ranges(first,first+value->RowBytes,last);
    }
    if(!tye::resource_author::AddEncoded(sink,"Image",tye::image_data::ImageResourceData{},&image,error))return 0;
    return linear.Pixels.empty() || tye::resource_author::AddEncoded(
        sink,"LinearImage",tye::image_data::ImageResourceData{},&linear,error);
}

}  // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
    TyeResourceImporterV1* output, TyeResourceError* error) noexcept {
    if (!output || output->StructSize < sizeof(*output)) {
        tye::SetResourceModuleError(error, "image.host_invalid", "Importer output table is incomplete.");
        return 0;
    }
    static const TyeResourceString extensions[] = {{".png", 4}};
    *output = {sizeof(*output), TYE_RESOURCE_IMPORTER_VERSION, TYE_RESOURCE_IMPORTER_HASH,
        nullptr, {"tye.image", sizeof("tye.image") - 1},
        {"imageio-rgba8-dual-3", sizeof("imageio-rgba8-dual-3") - 1},
        {"1.1.0", 5}, extensions, 1, 0,
        [](void*, const TyeResourceImportRequestV1* request,
           const TyeResourceImportSinkV1* sink,
           TyeResourceError* diagnostic) -> std::uint32_t {
            if (!request || !sink) {
                tye::SetResourceModuleError(diagnostic, "image.request_invalid",
                                            "Importer arguments are null.");
                return 0;
            }
            try {
                return Import(*request, *sink, diagnostic);
            } catch (const std::exception& failure) {
                const std::string_view reason(failure.what());
                if (reason == "cancelled") {
                    tye::SetResourceModuleError(diagnostic, "resource.import_cancelled",
                                                "Image import was cancelled.");
                } else {
                    tye::SetResourceModuleError(diagnostic, "image.import_failed", reason);
                }
                return 0;
            } catch (...) {
                tye::SetResourceModuleError(diagnostic, "image.import_failed", "Image import failed.");
                return 0;
            }
        }, [](void*) {}};
    return 1;
}

#include "modules/ordinary/Editor/base/ProjectIconCache.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

namespace {
using namespace tye;
void Check(bool condition,const char* message){if(!condition){std::fprintf(stderr,"%s\n",message);std::abort();}}
struct FakeOwner {
    render::Status Validation=render::Status::Ok,Capture=render::Status::Busy;
    unsigned Captures=0;
    static render::Status Validate(void* raw,const render::SourcePreviewRequest*) noexcept {
        return static_cast<FakeOwner*>(raw)->Validation;
    }
    static render::Status Read(void* raw,const render::SourcePreviewRequest*,const render::ImageReadback* image) noexcept {
        auto& self=*static_cast<FakeOwner*>(raw);++self.Captures;
        if(self.Capture!=render::Status::Ok)return self.Capture;
        for(unsigned y=0;y<image->Height;++y)for(unsigned x=0;x<image->Width;++x){
            auto* pixel=image->Pixels+y*image->RowBytes+x*4;pixel[0]=180;pixel[1]=40;pixel[2]=20;pixel[3]=255;
        }
        return render::Status::Ok;
    }
};
void CheckUploadedPixels(SDL_GPUDevice* device,SDL_GPUTexture* texture) {
    SDL_GPUTransferBufferCreateInfo info{};info.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;info.size=128*128*4;
    auto* transfer=SDL_CreateGPUTransferBuffer(device,&info);Check(transfer,"Create thumbnail readback");
    auto* command=SDL_AcquireGPUCommandBuffer(device);Check(command,"Acquire thumbnail readback command");
    auto* pass=SDL_BeginGPUCopyPass(command);Check(pass,"Begin thumbnail readback");
    SDL_GPUTextureRegion region{};region.texture=texture;region.w=region.h=128;region.d=1;
    SDL_GPUTextureTransferInfo target{};target.transfer_buffer=transfer;
    SDL_DownloadFromGPUTexture(pass,&region,&target);SDL_EndGPUCopyPass(pass);
    auto* fence=SDL_SubmitGPUCommandBufferAndAcquireFence(command);Check(fence,"Submit thumbnail readback");
    Check(SDL_WaitForGPUFences(device,true,&fence,1),"Complete thumbnail readback");
    auto* pixels=static_cast<unsigned char*>(SDL_MapGPUTransferBuffer(device,transfer,false));
    Check(pixels && pixels[0]==180 && pixels[1]==40 && pixels[2]==20 && pixels[3]==255,
          "Asynchronous thumbnail upload did not precede its GPU consumer");
    SDL_UnmapGPUTransferBuffer(device,transfer);SDL_ReleaseGPUFence(device,fence);SDL_ReleaseGPUTransferBuffer(device,transfer);
}

void WritePng(const std::filesystem::path& path,unsigned size,bool green) {
    auto* space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    auto* bitmap=CGBitmapContextCreate(nullptr,size,size,8,size*4,space,
        static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast)|static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big));
    if(space)CGColorSpaceRelease(space);Check(bitmap,"Create image replacement fixture");
    CGContextSetRGBFillColor(bitmap,green?0:1,green?1:0,0,1);
    CGContextFillRect(bitmap,CGRectMake(0,0,size,size));
    auto* image=CGBitmapContextCreateImage(bitmap);
    const auto text=path.string();
    auto* url=CFURLCreateFromFileSystemRepresentation(nullptr,reinterpret_cast<const UInt8*>(text.data()),text.size(),false);
    auto* destination=CGImageDestinationCreateWithURL(url,CFSTR("public.png"),1,nullptr);
    Check(image && destination,"Prepare image replacement fixture");
    CGImageDestinationAddImage(destination,image,nullptr);Check(CGImageDestinationFinalize(destination),"Write image replacement fixture");
    CFRelease(destination);CFRelease(url);CGImageRelease(image);CGContextRelease(bitmap);
}

void CheckFirstPixel(SDL_GPUDevice* device,SDL_GPUTexture* texture,bool green) {
    SDL_GPUTransferBufferCreateInfo info{};info.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;info.size=4;
    auto* transfer=SDL_CreateGPUTransferBuffer(device,&info);Check(transfer,"Create image pixel readback");
    auto* command=SDL_AcquireGPUCommandBuffer(device);Check(command,"Acquire image pixel readback");
    auto* pass=SDL_BeginGPUCopyPass(command);Check(pass,"Begin image pixel readback");
    SDL_GPUTextureRegion region{};region.texture=texture;region.w=region.h=region.d=1;
    SDL_GPUTextureTransferInfo target{};target.transfer_buffer=transfer;
    SDL_DownloadFromGPUTexture(pass,&region,&target);SDL_EndGPUCopyPass(pass);
    auto* fence=SDL_SubmitGPUCommandBufferAndAcquireFence(command);Check(fence,"Submit image pixel readback");
    Check(SDL_WaitForGPUFences(device,true,&fence,1),"Complete image pixel readback");
    auto* pixels=static_cast<unsigned char*>(SDL_MapGPUTransferBuffer(device,transfer,false));
    Check(pixels && pixels[0]==(green?0:255) && pixels[1]==(green?255:0) && pixels[2]==0 && pixels[3]==255,
        "File preview did not adopt replacement pixels");
    SDL_UnmapGPUTransferBuffer(device,transfer);SDL_ReleaseGPUFence(device,fence);SDL_ReleaseGPUTransferBuffer(device,transfer);
}

void TestRenderedReplacementFailure(SDL_GPUDevice* device) {
    editor::ProjectIconCache cache;FakeOwner owner;owner.Capture=render::Status::Ok;
    render::RenderDispatchApi api{};api.ValidateSourcePreview=FakeOwner::Validate;api.CaptureSourcePreview=FakeOwner::Read;
    render::SourcePreviewRequest request{{1000,11,2,3,4,5},render::SourcePreviewKind::Mesh};
    SDL_GPUTexture* accepted=nullptr;
    for(unsigned i=0;i<32;++i) {
        request.Source.Value=1000+i;const auto preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.Texture,"Fill rendered preview capacity");if(!i)accepted=preview.Texture;
        cache.FinishIconFrame(device);
    }
    for(const auto failure:{render::Status::Busy,render::Status::Invalid,render::Status::DeviceFailed}) {
        owner.Capture=failure;request.Source.Value=1032;
        Check(!cache.RenderedPreview(device,&api,&owner,request).Texture,"Refused capture unexpectedly published a texture");
        const auto captures=owner.Captures;request.Source.Value=1000;
        Check(cache.RenderedPreview(device,&api,&owner,request).Texture==accepted && owner.Captures==captures,
            "Failed rendered replacement discarded an accepted LRU entry");
        cache.FinishIconFrame(device);
    }
    owner.Capture=render::Status::Ok;request.Source.Value=1032;
    const auto retry=cache.RenderedPreview(device,&api,&owner,request);
    Check(retry.Texture,"Rendered replacement could not recover after refusal");CheckUploadedPixels(device,retry.Texture);
    cache.Reset(device);
}

void TestFileReplacement(SDL_GPUDevice* device) {
    const auto root=std::filesystem::temp_directory_path()/
        ("tye-image-identity-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    struct Cleanup {std::filesystem::path Root;~Cleanup(){std::error_code e;std::filesystem::remove_all(Root,e);}} cleanup{root};
    const auto path=root/"preview.png",replacement=root/"replacement.png";
    WritePng(path,4,false);const auto stamp=std::filesystem::last_write_time(path);
    editor::ProjectIconCache cache;
    auto preview=cache.Preview(device,path.string());Check(preview.Texture,"Load original image");CheckFirstPixel(device,preview.Texture,false);
    cache.FinishIconFrame(device);
    WritePng(replacement,8,true);std::filesystem::last_write_time(replacement,stamp);std::filesystem::rename(replacement,path);
    preview=cache.Preview(device,path.string());Check(preview.Texture && preview.Width==8 && preview.Height==8,"Adopt same-mtime replacement extent");
    CheckFirstPixel(device,preview.Texture,true);cache.FinishIconFrame(device);
    WritePng(path,8,false);std::filesystem::last_write_time(path,stamp);
    preview=cache.Preview(device,path.string());Check(preview.Texture,"Adopt same-extent rewrite with restored mtime");
    CheckFirstPixel(device,preview.Texture,false);cache.FinishIconFrame(device);
    auto* accepted=preview.Texture;
    std::filesystem::copy_file(path,replacement);std::filesystem::last_write_time(replacement,stamp);
    std::filesystem::rename(replacement,path);
    Check(cache.Preview(device,path.string()).Texture==accepted,"Identical content replacement needlessly uploaded another texture");
    cache.FinishIconFrame(device);
    const auto copy=root/"saved.png";std::filesystem::copy_file(path,copy);
    auto* icon=cache.IconImage(device,path.string());Check(icon,"Load file icon identity fixture");cache.FinishIconFrame(device);
    {std::ofstream(path)<<"bad replacement";}
    Check(!cache.IconImage(device,path.string()),"Invalid replacement image was accepted");cache.FinishIconFrame(device);
    std::filesystem::copy_file(copy,path,std::filesystem::copy_options::overwrite_existing);
    Check(cache.IconImage(device,path.string())==icon,"Failed file icon replacement retired its accepted texture");
    cache.Reset(device);
}
}
int main(){
    if(!SDL_Init(SDL_INIT_VIDEO))return 77;
    auto* device=SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL,false,"metal");
    if(!device){SDL_Quit();return 77;}
    TestRenderedReplacementFailure(device);
    TestFileReplacement(device);
    {
        editor::ProjectIconCache cache;FakeOwner owner;
        render::RenderDispatchApi api{};api.ValidateSourcePreview=FakeOwner::Validate;api.CaptureSourcePreview=FakeOwner::Read;
        render::SourcePreviewRequest request{{7,11,2,3,4,5},render::SourcePreviewKind::Mesh};
        auto preview=cache.RenderedPreview(device,nullptr,&owner,request);
        Check(!preview.SourceChecked && !preview.Texture,"no live API must not claim a valid source");
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.SourceChecked && preview.SourceStatus==render::Status::Ok && !preview.Texture,
            "a currently valid source remains valid while capture is unavailable");
        owner.Validation=render::Status::NotFound;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.SourceChecked && preview.SourceStatus==render::Status::NotFound && !preview.Texture,
            "retired source reports current NotFound instead of a green copied metadata state");
        owner.Validation=render::Status::Busy;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.SourceStatus==render::Status::Busy && !preview.Texture,"busy owner is not presented as valid");
        owner.Validation=render::Status::DeviceFailed;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.SourceStatus==render::Status::DeviceFailed && !preview.Texture,"device failure is not presented as a valid resource");
        cache.FinishIconFrame(device);owner.Validation=owner.Capture=render::Status::Ok;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.Texture && preview.SourceStatus==render::Status::Ok,"valid capture creates a real GPU thumbnail");
        CheckUploadedPixels(device,preview.Texture);
        const auto captured=owner.Captures;auto* texture=preview.Texture;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.Texture==texture && owner.Captures==captured,"unchanged exact source reuses its GPU texture");
        owner.Validation=render::Status::NotFound;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(!preview.Texture && preview.SourceStatus==render::Status::NotFound,"cached source invalidates in the same UI frame");
        cache.FinishIconFrame(device);owner.Validation=render::Status::Ok;
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.Texture && owner.Captures==captured+1,"revalidated source cannot revive the invalidated cache entry");
        request.Orientation={0,0,.7071067812f,.7071067812f};
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(!preview.Texture && preview.SourceStatus==render::Status::Ok,"per-frame budget queues a new basis without marking it invalid");
        cache.FinishIconFrame(device);
        preview=cache.RenderedPreview(device,&api,&owner,request);
        Check(preview.Texture && owner.Captures==captured+2,"preview orientation is part of the cache identity");
        cache.Reset(device);
    }
    {
        // Sequential browsing must recycle capacity; same-frame saturation
        // must keep all already-published textures alive until frame completion.
        const auto root=std::filesystem::temp_directory_path()/
            ("tye-preview-cache-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directory(root);
        struct Cleanup {std::filesystem::path Root;~Cleanup(){std::error_code e;std::filesystem::remove_all(Root,e);}} cleanup{root};
        const auto source=std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path()/
            "modules/ordinary/Editor/assets/tye-file-icons/material.png";
        editor::ProjectIconCache cache;
        for(unsigned i=0;i<40;++i){
            const auto path=root/(std::to_string(i)+".png");
            std::filesystem::copy_file(source,path);
            Check(cache.Preview(device,path.string()).Texture,"sequential preview browsing stopped at the cache limit");
            cache.FinishIconFrame(device);
        }
        Check(cache.Preview(device,(root/"0.png").string()).Texture,"evicted image could not be loaded again");
        cache.FinishIconFrame(device);
        cache.Reset(device);
        for(unsigned i=0;i<32;++i)
            Check(cache.Preview(device,(root/(std::to_string(i)+".png")).string()).Texture,"frame lost a preview below capacity");
        Check(!cache.Preview(device,(root/"32.png").string()).Texture,"same-frame textures were evicted while still referenced");
        cache.FinishIconFrame(device);
        Check(cache.Preview(device,(root/"32.png").string()).Texture,"saturated preview did not recover on the next frame");
        cache.FinishIconFrame(device);
        const auto retained=cache.Preview(device,(root/"31.png").string()).Texture;
        {std::ofstream(root/"bad.png")<<"not a PNG";}
        Check(!cache.Preview(device,(root/"bad.png").string()).Texture &&
            cache.Preview(device,(root/"31.png").string()).Texture==retained,
            "failed image decoding displaced an accepted preview");
        cache.FinishIconFrame(device);
        cache.Reset(device);
        Check(cache.Preview(device,(root/"0.png").string()).Texture,"preview cache did not reopen after Reset");
        cache.Reset(device);
    }
    SDL_DestroyGPUDevice(device);SDL_Quit();std::puts("source_preview_cache=ok");return 0;
}

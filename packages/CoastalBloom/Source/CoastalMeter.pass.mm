#include "CoastalMeter.hpp"
#include "DefaultPipeline.hpp"
#import <Metal/Metal.h>

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

namespace coastal {
using namespace tye::render;

namespace {
class ExposureProgram final {
public:
    ~ExposureProgram() { [_pipeline release]; }

    id<MTLComputePipelineState> Lookup(id<MTLDevice> device) {
        std::lock_guard lock(_mutex);
        if (_pipeline && _pipeline.device == device) return [_pipeline retain];
        const auto source = workspace::default_pipeline::Resource("ExposureMeter.metal");
        if (!source) return nil;
        std::string text = R"metal(
#include <metal_stdlib>
using namespace metal;
struct TyeFullscreenFrame { float4x4 WorldFromClip; float4 CameraPosition; };
)metal";
        text.append(*source);
        text += R"metal(
kernel void coastal_exposure(uint index [[thread_position_in_grid]],
                              texture2d<float> scene [[texture(0)]],
                              device uint* output [[buffer(0)]],
                              constant TyeFullscreenFrame& frame [[buffer(1)]]) {
    tye_compute_graph(index,frame,float4(0),scene,output);
}
)metal";
        auto characters = [[NSString alloc] initWithBytes:text.data() length:text.size()
                                                  encoding:NSUTF8StringEncoding];
        NSError* error = nil;
        auto library = [device newLibraryWithSource:characters options:nil error:&error];
        [characters release];
        if (!library) {
            if (error) std::fprintf(stderr,"Coastal exposure program: %s\n",error.localizedDescription.UTF8String);
            return nil;
        }
        auto entry = [library newFunctionWithName:@"coastal_exposure"];
        auto prepared = entry ? [device newComputePipelineStateWithFunction:entry error:&error] : nil;
        [entry release];
        [library release];
        if (!prepared) return nil;
        [_pipeline release];
        _pipeline = prepared;
        return [_pipeline retain];
    }
private:
    std::mutex _mutex;
    id<MTLComputePipelineState> _pipeline = nil;
};

std::uint32_t Supports(std::uint64_t entry,GpuOperation operation) noexcept {
    return entry == NativeMeterEntry && operation == GpuOperation::NativeCompute;
}

std::uint32_t Encode(const NativeGpuPassContext* context) noexcept {
    if (!context || context->StructSize != sizeof(*context) || context->Backend != NativeGpuBackend::Metal ||
        !Supports(context->Entry,context->Operation) || !context->Device || !context->Encoder ||
        context->TextureCount != 1 || context->BufferCount != 1) return 0;
    const auto& texture = context->Textures[0];
    const auto& buffer = context->Buffers[0];
    if (!texture.Texture || texture.Access != NativeGpuAccess::Read || texture.Format != GpuFormat::Rgba16Float ||
        !buffer.Buffer || buffer.Access != NativeGpuAccess::Write || buffer.ElementCount != 64 ||
        buffer.Stride != sizeof(std::uint32_t)) return 0;
    try {
        static ExposureProgram program;
        auto pipeline = program.Lookup(static_cast<id<MTLDevice>>(context->Device));
        if (!pipeline) return 0;
        auto encoder = static_cast<id<MTLComputeCommandEncoder>>(context->Encoder);
        [encoder setComputePipelineState:pipeline];
        [encoder setTexture:static_cast<id<MTLTexture>>(texture.Texture) atIndex:0];
        [encoder setBuffer:static_cast<id<MTLBuffer>>(buffer.Buffer) offset:0 atIndex:0];
        const auto frameBytes = sizeof(context->WorldFromClip) + sizeof(context->CameraPosition);
        [encoder setBytes:context->WorldFromClip length:frameBytes atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(64,1,1)
             threadsPerThreadgroup:MTLSizeMake(pipeline.threadExecutionWidth,1,1)];
        [pipeline release];
        if (const auto* path = std::getenv("TYE_TEST_COASTAL_NATIVE_METER_TRACE")) {
            if (auto* trace = std::fopen(path,"a")) {
                std::fprintf(trace,"%llu %u %u %u\n",static_cast<unsigned long long>(context->View),
                    texture.Width,texture.Height,buffer.ElementCount);
                std::fclose(trace);
            }
        }
        return 1;
    } catch (...) {
        return 0;
    }
}
} // namespace

const NativeGpuPassApi NativeMeterApi{&Supports,&Encode};
} // namespace coastal

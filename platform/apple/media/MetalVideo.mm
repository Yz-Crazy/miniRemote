#include "MetalVideo.h"

#import <Metal/Metal.h>
#import <CoreVideo/CVMetalTextureCache.h>
#include <atomic>

namespace remote {
namespace {

// Match the sender's libyuv ARGBToI420 and the NV12ToARGB fallback (limited-range BT.601).
constexpr char shader[] = R"(
#include <metal_stdlib>
using namespace metal;
kernel void nv12(texture2d<float, access::read> luma [[texture(0)]],
                 texture2d<float, access::read> chroma [[texture(1)]],
                 texture2d<float, access::write> output [[texture(2)]],
                 uint2 p [[thread_position_in_grid]]) {
    if (p.x >= output.get_width() || p.y >= output.get_height())
        return;
    float y = (luma.read(p).r * 255.0f - 16.0f) / 219.0f;
    float2 uv = (chroma.read(p / 2u).rg * 255.0f - 128.0f) / 224.0f;
    output.write(float4(y + 1.402f * uv.y, y - 0.344136f * uv.x - 0.714136f * uv.y,
                        y + 1.772f * uv.x, 1.0f), p);
}
)";

struct Planes {
    CVPixelBufferRef pixel;
    CVMetalTextureRef y = nullptr;
    CVMetalTextureRef uv = nullptr;

    explicit Planes(CVPixelBufferRef source) : pixel(CVPixelBufferRetain(source)) {}
    ~Planes()
    {
        if (uv)
            CFRelease(uv);
        if (y)
            CFRelease(y);
        CVPixelBufferRelease(pixel);
    }
};

}

struct MetalVideo::State {
    id<MTLCommandQueue> queue;
    id<MTLComputePipelineState> pipeline;
    id<MTLTexture> rgba;
    CVMetalTextureCacheRef cache = nullptr;
    std::shared_ptr<std::atomic_bool> failed = std::make_shared<std::atomic_bool>(false);

    ~State()
    {
        if (cache)
            CFRelease(cache);
    }
};

MetalVideo::MetalVideo(void *commandQueue) : state_(std::make_unique<State>())
{
    auto &s = *state_;
    s.queue = (__bridge id<MTLCommandQueue>)commandQueue;
    auto device = s.queue.device;
    if (!device || CVMetalTextureCacheCreate(nullptr, nullptr, device, nullptr, &s.cache) != kCVReturnSuccess)
        return;
    auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:shader] options:nil error:nullptr];
    auto kernel = [library newFunctionWithName:@"nv12"];
    if (kernel)
        s.pipeline = [device newComputePipelineStateWithFunction:kernel error:nullptr];
}

MetalVideo::~MetalVideo() = default;

void *MetalVideo::convert(CVPixelBufferRef pixel, int width, int height)
{
    auto &s = *state_;
    if (!pixel || !s.pipeline || s.failed->load() || width <= 0 || height <= 0 ||
        CVPixelBufferGetPixelFormatType(pixel) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        CVPixelBufferGetPlaneCount(pixel) != 2 || CVPixelBufferGetWidth(pixel) != size_t(width) ||
        CVPixelBufferGetHeight(pixel) != size_t(height))
        return nullptr;

    const auto planes = std::make_shared<Planes>(pixel);
    const auto map = [&](size_t i, MTLPixelFormat format, CVMetalTextureRef *out) {
        return CVMetalTextureCacheCreateTextureFromImage(nullptr, s.cache, pixel, nullptr, format,
            CVPixelBufferGetWidthOfPlane(pixel, i), CVPixelBufferGetHeightOfPlane(pixel, i), i, out)
            == kCVReturnSuccess && *out && CVMetalTextureGetTexture(*out);
    };
    if (!map(0, MTLPixelFormatR8Unorm, &planes->y) || !map(1, MTLPixelFormatRG8Unorm, &planes->uv))
        return nullptr;

    if (s.rgba.width != size_t(width) || s.rgba.height != size_t(height)) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                     width:width height:height mipmapped:NO];
        desc.storageMode = MTLStorageModePrivate;
        desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        s.rgba = [s.queue.device newTextureWithDescriptor:desc];
    }
    if (!s.rgba)
        return nullptr;
    auto commands = [s.queue commandBuffer];
    auto encoder = [commands computeCommandEncoder];
    if (!encoder)
        return nullptr;
    [encoder setComputePipelineState:s.pipeline];
    [encoder setTexture:CVMetalTextureGetTexture(planes->y) atIndex:0];
    [encoder setTexture:CVMetalTextureGetTexture(planes->uv) atIndex:1];
    [encoder setTexture:s.rgba atIndex:2];
    [encoder dispatchThreadgroups:MTLSizeMake((width + 15) / 16, (height + 15) / 16, 1)
            threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    [encoder endEncoding];

    // Core Video may recycle the IOSurface once its last lease is released.
    const auto failed = s.failed;
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        (void)planes;
        if (done.status == MTLCommandBufferStatusError)
            failed->store(true);
    }];
    [commands commit];
    return (__bridge void *)s.rgba;
}

}

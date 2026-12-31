#include "backend_iface.hpp"
#include "metal_wsi.hpp"

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <cstdio>
#include <mutex>
#include <string>

namespace umeshu::dxmt_native {
namespace {

// The direct path supports position/color input and the legacy transformed
// diffuse vertex pipeline. DXMT handles general DXBC translation.
constexpr char source[] = R"msl(
#include <metal_stdlib>
using namespace metal;
struct Vertex { packed_float2 pixel; packed_float4 rgba; };
struct Varying { float4 position [[position]]; float4 color; };
vertex Varying colorVS(device const Vertex* vertices [[buffer(0)]],
                       constant float2& size [[buffer(1)]], uint i [[vertex_id]]) {
    float2 xy = float2(vertices[i].pixel) / size;
    return {float4(xy * float2(2,-2) + float2(-1,1), 0, 1), float4(vertices[i].rgba)};
}
fragment float4 colorPS(Varying in [[stage_in]]) { return in.color; }
vertex Varying blitVS(uint i [[vertex_id]]) {
    float2 uv = float2((i << 1) & 2, i & 2);
    return {float4(uv * float2(2,-2) + float2(-1,1), 0, 1), float4(uv, 0, 1)};
}
fragment float4 blitPS(Varying in [[stage_in]], texture2d<float> image [[texture(0)]]) {
    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::nearest);
    return image.sample(s, in.color.xy);
}
)msl";
static_assert(sizeof(ColorVertex) == 24);

struct MetalFailure {};
std::atomic<bool> foundDevice{false};
std::atomic<uint64_t> completedDraws{0}, completedPresents{0};

void require(bool success) {
    if (!success) throw MetalFailure{};
}

struct Window {
    uint64_t hwnd = 0;
    const umeshu_macdrv_metal_api_v1* api = nullptr;
    void* surface = nullptr;
    CAMetalLayer* layer = nil;
    ~Window() {
        layer = nil;
        if (surface) api->release_surface(surface);
    }
};

class MetalRenderer final : public Renderer {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> rgbaPipeline, bgraPipeline, blitPipeline;
    id<MTLTexture> scanout;
    std::string label;
    std::mutex presentMutex;

    id<MTLRenderPipelineState> pipeline(id<MTLLibrary> library, MTLPixelFormat format, bool blit) {
        auto* d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:blit ? @"blitVS" : @"colorVS"];
        d.fragmentFunction = [library newFunctionWithName:blit ? @"blitPS" : @"colorPS"];
        d.colorAttachments[0].pixelFormat = format;
        NSError* error = nil;
        id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:d error:&error];
        if (!state) std::fprintf(stderr, "DXMT Metal pipeline: %s\n", error.localizedDescription.UTF8String);
        return state;
    }

    id<MTLTexture> texture(RenderTarget t, bool upload, bool io = false) {
        require(t.width && t.height && t.width <= 16384 && t.height <= 16384 &&
                t.pitch >= t.width * 4 && size_t(t.pitch) * t.height <= t.bytes && t.data);
        auto* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
            (io || t.bgra) ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm
            width:t.width height:t.height mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;
        id<MTLTexture> result;
        if (io) {
            NSDictionary* props = @{
                (id)kIOSurfaceWidth: @(t.width), (id)kIOSurfaceHeight: @(t.height),
                (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @(0x42475241u)
            };
            IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
            require(surface != nullptr);
            result = [device newTextureWithDescriptor:d iosurface:surface plane:0];
            CFRelease(surface);
        } else {
            result = [device newTextureWithDescriptor:d];
        }
        require(result != nil);
        if (upload) [result replaceRegion:MTLRegionMake2D(0, 0, t.width, t.height)
                            mipmapLevel:0 withBytes:t.data bytesPerRow:t.pitch];
        return result;
    }

    static void finish(id<MTLCommandBuffer> cmd) {
        [cmd commit];
        [cmd waitUntilCompleted];
        require(cmd.status == MTLCommandBufferStatusCompleted);
    }

    static void readback(id<MTLTexture> tex, RenderTarget dst) {
        [tex getBytes:dst.data bytesPerRow:dst.pitch
            fromRegion:MTLRegionMake2D(0, 0, dst.width, dst.height) mipmapLevel:0];
    }

    static MTLRenderPassDescriptor* pass(id<MTLTexture> tex, MTLLoadAction load) {
        auto* desc = [MTLRenderPassDescriptor renderPassDescriptor];
        desc.colorAttachments[0].texture = tex;
        desc.colorAttachments[0].loadAction = load;
        desc.colorAttachments[0].storeAction = MTLStoreActionStore;
        return desc;
    }

    void blit(id<MTLCommandBuffer> cmd, id<MTLTexture> src, id<MTLTexture> dst) {
        auto enc = [cmd renderCommandEncoderWithDescriptor:pass(dst, MTLLoadActionDontCare)];
        require(enc != nil);
        [enc setRenderPipelineState:blitPipeline];
        [enc setFragmentTexture:src atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }

public:
    bool initialize() {
        device = MTLCreateSystemDefaultDevice();
        if (!device) device = MTLCopyAllDevices().firstObject;
        if (!device) return false;
        foundDevice = true;
        queue = [device newCommandQueue];
        label = "metal-direct: ";
        label += device.name.UTF8String;
        NSError* error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:[NSString stringWithUTF8String:source]
                                               options:nil error:&error];
        if (!library) {
            std::fprintf(stderr, "DXMT Metal MSL: %s\n", error.localizedDescription.UTF8String);
            return false;
        }
        rgbaPipeline = pipeline(library, MTLPixelFormatRGBA8Unorm, false);
        bgraPipeline = pipeline(library, MTLPixelFormatBGRA8Unorm, false);
        blitPipeline = pipeline(library, MTLPixelFormatBGRA8Unorm, true);
        return queue && rgbaPipeline && bgraPipeline && blitPipeline;
    }

    const char* name() const override { return label.c_str(); }

    void clear(RenderTarget dst, const float* c, uint32_t x, uint32_t y,
               uint32_t w, uint32_t h) override {
        if (x || y || w != dst.width || h != dst.height) {
            auto v = [&](float px, float py) { return ColorVertex{px, py, c[0], c[1], c[2], c[3]}; };
            ColorVertex rect[] = {v(x,y), v(x+w,y), v(x,y+h), v(x+w,y), v(x+w,y+h), v(x,y+h)};
            return draw(dst, rect, 6);
        }
        @autoreleasepool {
            auto tex = texture(dst, false);
            auto desc = pass(tex, MTLLoadActionClear);
            desc.colorAttachments[0].clearColor = MTLClearColorMake(c[0], c[1], c[2], c[3]);
            auto cmd = [queue commandBuffer];
            auto enc = [cmd renderCommandEncoderWithDescriptor:desc];
            require(enc != nil);
            [enc endEncoding];
            finish(cmd);
            readback(tex, dst);
        }
    }

    void draw(RenderTarget dst, const ColorVertex* vertices, size_t count) override {
        @autoreleasepool {
            auto tex = texture(dst, true);
            auto vb = [device newBufferWithBytes:vertices length:count * sizeof(*vertices)
                                         options:MTLResourceStorageModeShared];
            require(vb != nil);
            auto cmd = [queue commandBuffer];
            auto enc = [cmd renderCommandEncoderWithDescriptor:pass(tex, MTLLoadActionLoad)];
            require(enc != nil);
            float size[] = {float(dst.width), float(dst.height)};
            [enc setRenderPipelineState:dst.bgra ? bgraPipeline : rgbaPipeline];
            [enc setVertexBuffer:vb offset:0 atIndex:0];
            [enc setVertexBytes:size length:sizeof(size) atIndex:1];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:count];
            [enc endEncoding];
            finish(cmd);
            readback(tex, dst);
            ++completedDraws;
        }
    }

    void copy(RenderTarget dst, RenderTarget src) override {
        @autoreleasepool {
            require(dst.bgra == src.bgra);
            auto a = texture(src, true);
            auto b = texture(dst, false);
            auto cmd = [queue commandBuffer];
            auto enc = [cmd blitCommandEncoder];
            require(enc != nil);
            [enc copyFromTexture:a toTexture:b];
            [enc endEncoding];
            finish(cmd);
            readback(b, dst);
        }
    }

    void present(RenderTarget src, uint64_t hwnd, std::shared_ptr<void>& owner) override {
        @autoreleasepool {
            std::lock_guard<std::mutex> lock(presentMutex);
            if (!scanout || scanout.width != src.width || scanout.height != src.height)
                scanout = texture(src, false, true);
            auto image = texture(src, true);
            auto cmd = [queue commandBuffer];
            blit(cmd, image, scanout);
            const auto* api = macdrvMetal();
            if (api && hwnd) {
                if (owner && static_cast<Window*>(owner.get())->hwnd != hwnd) owner.reset();
                if (!owner) {
                    auto window = std::make_shared<Window>();
                    window->api = api;
                    window->hwnd = hwnd;
                    void* layer = nullptr;
                    window->surface = api->acquire_surface(reinterpret_cast<void*>(hwnd), (__bridge void*)device, &layer);
                    require(window->surface != nullptr);
                    if (!layer && api->get_metal_layer) layer = api->get_metal_layer(window->surface);
                    require(layer != nullptr);
                    window->layer = (__bridge CAMetalLayer*)layer;
                    owner = window;
                }
                auto* window = static_cast<Window*>(owner.get());
                if (api->resize_surface)
                    require(api->resize_surface(window->surface, src.width, src.height) == 0);
                id<CAMetalDrawable> drawable = [window->layer nextDrawable];
                require(drawable && drawable.texture.pixelFormat == MTLPixelFormatBGRA8Unorm);
                blit(cmd, scanout, drawable.texture);
                [cmd presentDrawable:drawable];
            }
            finish(cmd);
            ++completedPresents;
        }
    }
};

} // namespace

std::unique_ptr<NativeBackend> createMetalBackend() {
    @autoreleasepool {
        auto gpu = std::make_unique<MetalRenderer>();
        if (!gpu->initialize()) return nullptr;
        return createRenderBackend(std::move(gpu));
    }
}

bool metalDeviceFound() { return foundDevice.load(); }
uint64_t completedMetalDraws() { return completedDraws.load(); }
uint64_t completedMetalPresents() { return completedPresents.load(); }
} // namespace umeshu::dxmt_native

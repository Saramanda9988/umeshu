#include "backend_iface.hpp"
#include "metal_wsi.hpp"
#include "../../umeshu-display/cpp/macos_frame_sender.hpp"

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>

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
std::atomic<uint64_t> completedDraws{0}, completedPresents{0},
    completedHostPresents{0}, completedHostZeroCopyPresents{0};

void require(bool success) {
    if (!success) throw MetalFailure{};
}

struct WindowOwnerBase {
    virtual ~WindowOwnerBase() = default;
    virtual bool isHost() const = 0;
};

struct TraditionalWindow final : WindowOwnerBase {
    uint64_t hwnd = 0;
    const umeshu_macdrv_metal_api_v1* api = nullptr;
    void* surface = nullptr;
    CAMetalLayer* layer = nil;
    bool isHost() const override { return false; }
    ~TraditionalWindow() override {
        layer = nil;
        if (surface && api && api->release_surface) api->release_surface(surface);
    }
};

struct HostPresentState {
    umeshu_display::MacosFrameSender sender;
    std::mutex connectMutex;
    std::string socketPath;
    std::string failedPath;
    int64_t nextRetryMs = 0;
    std::mutex cacheMutex;
    std::unordered_map<uint64_t, id<MTLBuffer>> mtlBuffers;
    std::unordered_map<uint64_t, uint32_t> windowRefs;

    static int64_t nowMs() noexcept {
        struct timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    }

    HostPresentState() {
        sender.setBufferReleaseCallback([this](uint64_t cookie, void*, size_t) {
            id<MTLBuffer> stale = nil;
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                auto it = mtlBuffers.find(cookie);
                if (it != mtlBuffers.end()) {
                    stale = it->second;
                    mtlBuffers.erase(it);
                }
            }
            (void)stale;
        });
    }

    ~HostPresentState() {
        sender.disconnect();
        std::unordered_map<uint64_t, id<MTLBuffer>> leftover;
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            leftover.swap(mtlBuffers);
        }
    }

    bool ensureConnected(const char* path) {
        if (!path || !*path) return false;
        std::lock_guard<std::mutex> lock(connectMutex);
        if (sender.isConnected() && socketPath == path) return true;
        if (failedPath == path && nowMs() < nextRetryMs) return false;
        sender.disconnect();
        socketPath = path;
        if (sender.connect(path) == 0) {
            failedPath.clear();
            nextRetryMs = 0;
            return true;
        }
        failedPath = path;
        nextRetryMs = nowMs() + 250;
        return false;
    }

    id<MTLBuffer> bufferForLease(id<MTLDevice> device, const umeshu_display::MacosSlotLease& lease) {
        if (!device || !lease.valid() || !lease.buffer_cookie || lease.retired()) return nil;
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto it = mtlBuffers.find(lease.buffer_cookie);
            if (it != mtlBuffers.end() && it->second.device == device) return it->second;
        }
        auto backing = lease.backing;
        id<MTLBuffer> buf = [device newBufferWithBytesNoCopy:lease.data
                                                      length:lease.map_size
                                                     options:MTLResourceStorageModeShared
                                                 deallocator:^(void*, NSUInteger) {
                                                     (void)backing;
                                                 }];
        if (!buf) return nil;
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (!lease.retired()) {
            auto [it, inserted] = mtlBuffers.emplace(lease.buffer_cookie, buf);
            if (!inserted && it->second.device == device) return it->second;
        }
        return buf;
    }

    void retainWindow(uint64_t wid) {
        if (!wid) return;
        std::lock_guard<std::mutex> lock(cacheMutex);
        ++windowRefs[wid];
    }

    void releaseWindow(uint64_t wid) {
        if (!wid) return;
        bool shouldForget = false;
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto it = windowRefs.find(wid);
            if (it != windowRefs.end()) {
                if (it->second <= 1) {
                    windowRefs.erase(it);
                    shouldForget = true;
                } else {
                    --it->second;
                }
            }
        }
        if (shouldForget) {
            sender.forgetWindow(wid, 200);
            if (sender.isConnected()) {
                (void)sender.sendProducerSwitch(wid, UMESHU_BACKEND_GDI_SURFACE, 200);
            }
        }
    }
};

struct HostWindow final : WindowOwnerBase {
    uint64_t hwnd = 0;
    uint64_t windowId = 0;
    std::weak_ptr<HostPresentState> state;

    bool isHost() const override { return true; }

    void updateWindowId(uint64_t nextId) {
        if (windowId == nextId) return;
        if (auto st = state.lock()) {
            if (windowId) st->releaseWindow(windowId);
            windowId = nextId;
            if (windowId) st->retainWindow(windowId);
        } else {
            windowId = nextId;
        }
    }

    ~HostWindow() override {
        updateWindowId(0);
    }
};

class MetalRenderer final : public Renderer {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> rgbaPipeline, bgraPipeline, blitPipeline, rgbaBlitPipeline;
    id<MTLTexture> scanout;
    id<MTLTexture> hostScanout;
    std::string label;
    std::mutex presentMutex;
    std::shared_ptr<HostPresentState> hostState = std::make_shared<HostPresentState>();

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

    // Offscreen RGBA8888 scanout texture for macOS host mode.
    // Prefers an offscreen IOSurface-backed RGBA8 texture; falls back cleanly to a regular
    // offscreen Metal texture if IOSurface creation is restricted or rejects 'RGBA'.
    id<MTLTexture> hostScanoutTexture(uint32_t width, uint32_t height) {
        require(width && height && width <= 16384 && height <= 16384);
        auto* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                     width:width height:height mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;

        id<MTLTexture> result = nil;
        NSDictionary* props = @{
            (id)kIOSurfaceWidth: @(width),
            (id)kIOSurfaceHeight: @(height),
            (id)kIOSurfaceBytesPerElement: @4,
            (id)kIOSurfacePixelFormat: @(0x52474241u) /* 'RGBA' */
        };
        IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (surface) {
            result = [device newTextureWithDescriptor:d iosurface:surface plane:0];
            CFRelease(surface);
        }
        if (!result) {
            result = [device newTextureWithDescriptor:d];
        }
        require(result != nil);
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

    void blitWithPipeline(id<MTLCommandBuffer> cmd, id<MTLTexture> src, id<MTLTexture> dst,
                          id<MTLRenderPipelineState> pso) {
        auto enc = [cmd renderCommandEncoderWithDescriptor:pass(dst, MTLLoadActionDontCare)];
        require(enc != nil);
        [enc setRenderPipelineState:pso];
        [enc setFragmentTexture:src atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }

    void blit(id<MTLCommandBuffer> cmd, id<MTLTexture> src, id<MTLTexture> dst) {
        blitWithPipeline(cmd, src, dst, blitPipeline);
    }

    void presentHostMode(RenderTarget src, uint64_t hwnd, std::shared_ptr<void>& owner,
                         const char* hostSocket) {
        if (!hostScanout || hostScanout.width != src.width || hostScanout.height != src.height) {
            hostScanout = hostScanoutTexture(src.width, src.height);
        }
        auto image = texture(src, true);
        auto cmd = [queue commandBuffer];
        require(cmd != nil);
        blitWithPipeline(cmd, image, hostScanout, rgbaBlitPipeline);

        bool usedDriver = false;
        const uint64_t windowId = umeshu_display::resolveMacosHostWindowId(hwnd, &usedDriver);

        if (owner) {
            auto* base = static_cast<WindowOwnerBase*>(owner.get());
            if (!base->isHost() || static_cast<HostWindow*>(base)->hwnd != hwnd) {
                owner.reset();
            }
        }
        if (!owner) {
            auto hw = std::make_shared<HostWindow>();
            hw->hwnd = hwnd;
            hw->state = hostState;
            owner = hw;
        }
        auto* hw = static_cast<HostWindow*>(owner.get());
        hw->updateWindowId(windowId);

        if (!windowId || !hostState->ensureConnected(hostSocket)) {
            finish(cmd);
            ++completedPresents;
            return;
        }

        umeshu_display::MacosSlotLease lease{};
        if (hostState->sender.acquireSlot(windowId, src.width, src.height, lease) != 0) {
            finish(cmd);
            ++completedPresents;
            return;
        }

        struct SlotLeaseGuard {
            umeshu_display::MacosFrameSender& sender;
            const umeshu_display::MacosSlotLease& lease;
            bool active = true;
            ~SlotLeaseGuard() {
                if (active) sender.cancelSlot(lease);
            }
        } leaseGuard{hostState->sender, lease};

        id<MTLBuffer> sharedBuf = hostState->bufferForLease(device, lease);
        if (sharedBuf) {
            id<MTLBlitCommandEncoder> blitEnc = [cmd blitCommandEncoder];
            require(blitEnc != nil);
            [blitEnc copyFromTexture:hostScanout
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(src.width, src.height, 1)
                            toBuffer:sharedBuf
                   destinationOffset:0
              destinationBytesPerRow:lease.bytes_per_row
            destinationBytesPerImage:lease.image_bytes];
            [blitEnc endEncoding];
        }

        finish(cmd);

        if (lease.retired()) {
            ++completedPresents;
            return;
        }

        if (!sharedBuf) {
            [hostScanout getBytes:lease.data
                      bytesPerRow:lease.bytes_per_row
                       fromRegion:MTLRegionMake2D(0, 0, src.width, src.height)
                      mipmapLevel:0];
        }

        leaseGuard.active = false;
        if (hostState->sender.presentSlot(lease, nullptr, 0, nullptr) == 0) {
            ++completedHostPresents;
            if (sharedBuf) ++completedHostZeroCopyPresents;
        }
        ++completedPresents;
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
        rgbaBlitPipeline = pipeline(library, MTLPixelFormatRGBA8Unorm, true);
        return queue && rgbaPipeline && bgraPipeline && blitPipeline && rgbaBlitPipeline;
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
            if (const char* hostSocket = umeshu_display::macosHostSocketPath()) {
                presentHostMode(src, hwnd, owner, hostSocket);
                return;
            }
            if (!scanout || scanout.width != src.width || scanout.height != src.height)
                scanout = texture(src, false, true);
            auto image = texture(src, true);
            auto cmd = [queue commandBuffer];
            blit(cmd, image, scanout);
            const auto* api = macdrvMetal();
            if (api && hwnd) {
                if (owner) {
                    auto* base = static_cast<WindowOwnerBase*>(owner.get());
                    if (base->isHost() || static_cast<TraditionalWindow*>(base)->hwnd != hwnd) {
                        owner.reset();
                    }
                }
                if (!owner) {
                    auto window = std::make_shared<TraditionalWindow>();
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
                auto* window = static_cast<TraditionalWindow*>(owner.get());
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
uint64_t completedMetalHostPresents() { return completedHostPresents.load(); }
uint64_t completedMetalHostZeroCopyPresents() { return completedHostZeroCopyPresents.load(); }
} // namespace umeshu::dxmt_native

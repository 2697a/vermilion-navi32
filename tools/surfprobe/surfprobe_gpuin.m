// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Vermilion contributors
//
// surfprobe_gpuin: the single-plane fallback of NVMTL_SURFACE_GPU_IN, end to end in this process. A BGRA8 surface
// whose row is 32 B aligned but not on the 256 B linear pitch alignment (1800x1136, row 7232 - a size WindowServer
// really composes) has no host alias; with the knob on, the plugin imports its pages and fills the private image with
// a GPU copy in the consuming command buffer (nvmtl_surface_in_for_cb) instead of the synchronous CPU upload. This
// probe, through the real plugin bundle:
//
// 1. creates the surface, fills its pages with pattern A (bytes: x*13 + y*7 + add, one byte per texel byte);
// 2. newTextureWithDescriptor:iosurface:plane:0 - the branch logs its verdict to /tmp/nvmtl.log (pid-prefixed):
//      "no linear alias, GPU-copied in the command buffer per use (single-plane)"   the fallback took
//      "-> its own pages (host import, no copies)"                                   an alias was found (unexpected)
//    and, knob off, the old "a private image" CPU path;
// 3. binds the texture in a COMPUTE encoder (setTexture, outside any render pass - the branch skips in_rp binds)
//    on a committed command buffer, waits, and getBytes: must equal pattern A (the GPU copy ran);
// 4. writes pattern B into the pages (new seed), binds the texture on a command buffer that is NEVER committed
//    (its recorded GPU copy never runs, yet the bind marks the image current), and getBytes again: must equal
//    pattern B - the forced upload (nvmtlSurfaceInForce:) keeps a CPU reader correct across an abandoned buffer.
//
// Pattern A catching also proves the GPU copy actually ran: without it the private image would hold zeros.
//
//   surfprobe_gpuin [--plugin <bundle executable>] [--system] [--w N] [--h N] [--row B] [--off]
//
// --off leaves NVMTL_SURFACE_GPU_IN unset (the control: item-7 private image, patterns still pass through the CPU
// path). Defaults: the live plugin WindowServer loads, 1800x1136 row 7232. Needs NVMTL_ENABLE=1 in the environment
// (the allow-list gate) unless the binary name is a known test one - this probe is not; run it with the env.
// Exit: 0 both patterns read back, 1 no device, 2 no IOSurface, 3 texture nil, 4 pattern A, 5 pattern B, 64 usage.
#import "../../tests/plugin/test_metal_device.h"
#include <objc/message.h>
#import <IOSurface/IOSurface.h>

static const char *DEFAULT_PLUGIN =
    "/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver";

static IOSurfaceRef make_bgra(uint32_t w, uint32_t h, size_t row)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int iw = (int)w, ih = (int)h, ir = (int)row, ib = 4;
    uint32_t pf = 'BGRA';
    CFNumberRef nw = CFNumberCreate(NULL, kCFNumberSInt32Type, &iw);
    CFNumberRef nh = CFNumberCreate(NULL, kCFNumberSInt32Type, &ih);
    CFNumberRef nr = CFNumberCreate(NULL, kCFNumberSInt32Type, &ir);
    CFNumberRef nb = CFNumberCreate(NULL, kCFNumberSInt32Type, &ib);
    CFNumberRef npf = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf);
    CFDictionarySetValue(d, CFSTR("IOSurfaceWidth"), nw);
    CFDictionarySetValue(d, CFSTR("IOSurfaceHeight"), nh);
    CFDictionarySetValue(d, CFSTR("IOSurfaceBytesPerRow"), nr);
    CFDictionarySetValue(d, CFSTR("IOSurfaceBytesPerElement"), nb);
    CFDictionarySetValue(d, CFSTR("IOSurfacePixelFormat"), npf);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(nw); CFRelease(nh); CFRelease(nr); CFRelease(nb); CFRelease(npf); CFRelease(d);
    return s;
}

static void fill_pattern(IOSurfaceRef surf, uint32_t w, uint32_t h, unsigned add)
{
    IOSurfaceLock(surf, 0, NULL);
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
    const size_t row = IOSurfaceGetBytesPerRow(surf), n = (size_t)w * 4;
    for (uint32_t y = 0; y < h; y++)
        for (size_t x = 0; x < n; x++) base[y * row + x] = (uint8_t)(x * 13 + y * 7 + add);
    IOSurfaceUnlock(surf, 0, NULL);
}

static int check_pattern(const uint8_t *buf, size_t brow, uint32_t w, uint32_t h, unsigned add, const char *tag)
{
    const size_t n = (size_t)w * 4;
    size_t bad = 0, bx = 0, by = 0;
    for (uint32_t y = 0; y < h; y++)
        for (size_t x = 0; x < n; x++)
            if (buf[y * brow + x] != (uint8_t)(x * 13 + y * 7 + add)) {
                if (!bad) { bx = x; by = y; }
                bad++;
            }
    printf("%s: %s (%zu of %zu bytes differ)\n", tag, bad ? "MISMATCH" : "ok", bad, (size_t)w * 4 * h);
    if (bad) printf("  first difference at row %zu byte %zu\n", by, bx);
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *plugin = DEFAULT_PLUGIN;
    uint32_t w = 1800, h = 1136;
    size_t row = 0;
    int off = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--plugin") && i + 1 < argc) plugin = argv[++i];
        else if (!strcmp(argv[i], "--system")) plugin = NULL;
        else if (!strcmp(argv[i], "--w") && i + 1 < argc) w = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--h") && i + 1 < argc) h = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--row") && i + 1 < argc) row = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--off")) off = 1;
        else { fprintf(stderr, "usage: surfprobe_gpuin [--plugin <bundle executable>] [--system] [--w N] [--h N] [--row B] [--off]\n"); return 64; }
    }
    if (!row) row = ((size_t)w * 4 + 31) & ~(size_t)31;   // 32-aligned, and %256==0 only by accident of w
    if (!off && !getenv("NVMTL_SURFACE_GPU_IN")) setenv("NVMTL_SURFACE_GPU_IN", "1", 0);
    printf("surfprobe_gpuin: pid %d, plugin %s, NVMTL_SURFACE_GPU_IN %s, NVMTL_ENABLE %s\n", getpid(),
           plugin ? plugin : "(system default)", getenv("NVMTL_SURFACE_GPU_IN") ? getenv("NVMTL_SURFACE_GPU_IN") : "(unset)",
           getenv("NVMTL_ENABLE") ? getenv("NVMTL_ENABLE") : "(unset)");

    id<MTLDevice> dev = openDevice(plugin);
    if (!dev) { fprintf(stderr, "no Metal device (plugin %s)\n", plugin ? plugin : "system"); return 1; }
    printf("device: %s\n", [[dev name] UTF8String]);

    IOSurfaceRef surf = make_bgra(w, h, row);
    if (!surf) { fprintf(stderr, "IOSurfaceCreate refused %ux%u BGRA row %zu\n", w, h, row); return 2; }
    printf("surface id %u: %ux%u, %zu plane(s), row %zu, alloc %zu, seed %u\n", IOSurfaceGetID(surf), w, h,
           IOSurfaceGetPlaneCount(surf), IOSurfaceGetBytesPerRow(surf), IOSurfaceGetAllocSize(surf), IOSurfaceGetSeed(surf));
    fill_pattern(surf, w, h, 0);
    printf("pages: pattern A written, seed %u\n", IOSurfaceGetSeed(surf));

    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d iosurface:surf plane:0];
    if (!t) { fprintf(stderr, "texture nil (plane 0)\n"); return 3; }

    id<MTLCommandQueue> q = [dev newCommandQueue];
    if (!q) { fprintf(stderr, "no command queue\n"); return 3; }
    id<MTLCommandBuffer> cb1 = [q commandBuffer];
    id<MTLComputeCommandEncoder> enc1 = [cb1 computeCommandEncoder];
    [enc1 setTexture:t atIndex:0];
    [enc1 endEncoding];
    [cb1 commit];
    [cb1 waitUntilCompleted];
    printf("cb1 (committed): status %ld\n", (long)cb1.status);

    const size_t brow = (size_t)w * 4;
    uint8_t *rb1 = calloc(brow, h);
    [t getBytes:rb1 bytesPerRow:brow fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    const int failA = check_pattern(rb1, brow, w, h, 0, "readback after the committed bind (pattern A)");

    fill_pattern(surf, w, h, 101);
    printf("pages: pattern B written, seed %u\n", IOSurfaceGetSeed(surf));
    id<MTLCommandBuffer> cb2 = [q commandBuffer];
    id<MTLComputeCommandEncoder> enc2 = [cb2 computeCommandEncoder];
    [enc2 setTexture:t atIndex:0];
    [enc2 endEncoding];
    printf("cb2: bind recorded, buffer abandoned (never committed)\n");

    uint8_t *rb2 = calloc(brow, h);
    [t getBytes:rb2 bytesPerRow:brow fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    int fail2 = check_pattern(rb2, brow, w, h, 101, "readback after the abandoned bind (pattern B)");

    printf("plugin log lines: grep the pid %d in /tmp/nvmtl.log (or: log show --last 1m --predicate 'process == "
           "\"surfprobe_gpuin\"')\n", getpid());
    free(rb1); free(rb2);
    CFRelease(surf);
    if (failA) { printf("RESULT: FAIL\n"); return 4; }
    if (fail2) { printf("RESULT: FAIL\n"); return 5; }
    printf("RESULT: PASS\n");
    return 0;
}

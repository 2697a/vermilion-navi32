// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Vermilion contributors
//
// surfprobe_metal: the in-process twin of surfprobe (tools/surfprobe/surfprobe.c). IOSurfaceLookup by ID is a
// process-local name on this macOS (26.x): a plain process cannot resolve WindowServer's surfaces (surfprobe --scan
// finds none of ids 1..2048, while its own IOSurfaceCreate self-lookup works). So the wallpaper surface's planes
// cannot be probed from outside; this tool asks the plugin's own multi-plane branch, in this process, about a
// surface this process owns:
//
// 1. create a biplanar 4K '420v' IOSurface (plane 0 w x h at --row0 bytes, plane 1 w/2 x h/2 at --row1 bytes);
// 2. newTextureWithDescriptor:iosurface:plane: for both planes through the real plugin bundle (the same
//    NVMTLDriver WindowServer loads, or a staged one with --plugin), which runs nvmtl_surface_image_create's
//    multi-plane host-import branch when NVMTL_SURFACE_HOST_PLANES=1 is in this process's environment;
// 3. the branch logs its verdict to /tmp/nvmtl.log (pid-prefixed) and syslog:
//      "-> its own pages (host import of a multi-plane surface)"            alias took the plane's own pages (zero copy)
//      "multi-plane host import refused at the precondition/import/alias step" (+ plane pitch/offset/alloc details)
//      "plane ... -> a private image, copied in and out (more than one plane)"   the old CPU path
//
// Nothing is drawn and nothing is written to the surface's pages: the textures are created and let go. Launch with
// NVMTL_SURFACE_HOST_PLANES=1 in the environment (env wins over /Library/GPUBundles/nvmtl/nvrm610.conf, and only this
// process is affected - WindowServer is not touched).
//
//   surfprobe_metal [--plugin <bundle executable>] [--system] [--w N] [--h N] [--row0 B] [--row1 B]
//
// Defaults: the live plugin the system loads, /System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/
// NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver (phxboot installs it; the /Library/Application Support copy is the
// release baseline and does not log to /tmp/nvmtl.log), 3840x2160, both plane rows tight (row0 3840, row1 3840).
// Exit: 0 both textures created, 1 no device, 2 no IOSurface, 3 a plane's texture came back nil, 64 usage.
#import "../../tests/plugin/test_metal_device.h"
#import <IOSurface/IOSurface.h>

static const char *DEFAULT_PLUGIN =
    "/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver";

static IOSurfaceRef make_biplanar(uint32_t w, uint32_t h, size_t row0, size_t row1)
{
    CFMutableDictionaryRef planes[2];
    for (int i = 0; i < 2; i++) planes[i] = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int pw[2] = { (int)w, (int)(w / 2) }, ph[2] = { (int)h, (int)(h / 2) };
    const int bpe[2] = { 1, 2 };
    const size_t rows[2] = { row0, row1 };
    for (int i = 0; i < 2; i++) {
        CFNumberRef nw = CFNumberCreate(NULL, kCFNumberSInt32Type, &pw[i]);
        CFNumberRef nh = CFNumberCreate(NULL, kCFNumberSInt32Type, &ph[i]);
        CFNumberRef nb = CFNumberCreate(NULL, kCFNumberSInt32Type, &bpe[i]);
        int r = (int)rows[i];
        CFNumberRef nr = CFNumberCreate(NULL, kCFNumberSInt32Type, &r);
        CFDictionarySetValue(planes[i], CFSTR("IOSurfacePlaneWidth"), nw);
        CFDictionarySetValue(planes[i], CFSTR("IOSurfacePlaneHeight"), nh);
        CFDictionarySetValue(planes[i], CFSTR("IOSurfacePlaneBytesPerElement"), nb);
        CFDictionarySetValue(planes[i], CFSTR("IOSurfacePlaneBytesPerRow"), nr);
        CFRelease(nw); CFRelease(nh); CFRelease(nb); CFRelease(nr);
    }
    CFArrayRef info = CFArrayCreate(NULL, (const void **)planes, 2, &kCFTypeArrayCallBacks);
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int iw = (int)w, ih = (int)h;
    CFNumberRef nw = CFNumberCreate(NULL, kCFNumberSInt32Type, &iw);
    CFNumberRef nh = CFNumberCreate(NULL, kCFNumberSInt32Type, &ih);
    uint32_t pf = '420v';
    CFNumberRef npf = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf);
    CFDictionarySetValue(d, CFSTR("IOSurfaceWidth"), nw);
    CFDictionarySetValue(d, CFSTR("IOSurfaceHeight"), nh);
    CFDictionarySetValue(d, CFSTR("IOSurfacePixelFormat"), npf);
    CFDictionarySetValue(d, CFSTR("IOSurfacePlaneInfo"), info);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(nw); CFRelease(nh); CFRelease(npf); CFRelease(info);
    for (int i = 0; i < 2; i++) CFRelease(planes[i]);
    CFRelease(d);
    return s;
}

int main(int argc, char **argv)
{
    const char *plugin = DEFAULT_PLUGIN;
    uint32_t w = 3840, h = 2160;
    size_t row0 = 0, row1 = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--plugin") && i + 1 < argc) plugin = argv[++i];
        else if (!strcmp(argv[i], "--system")) plugin = NULL;
        else if (!strcmp(argv[i], "--w") && i + 1 < argc) w = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--h") && i + 1 < argc) h = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--row0") && i + 1 < argc) row0 = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--row1") && i + 1 < argc) row1 = strtoul(argv[++i], NULL, 0);
        else { fprintf(stderr, "usage: surfprobe_metal [--plugin <bundle executable>] [--system] [--w N] [--h N] [--row0 B] [--row1 B]\n"); return 64; }
    }
    if (!row0) row0 = w;
    if (!row1) row1 = w;
    printf("surfprobe_metal: pid %d, plugin %s, host_planes env %s\n", getpid(), plugin ? plugin : "(system default)",
           getenv("NVMTL_SURFACE_HOST_PLANES") ? getenv("NVMTL_SURFACE_HOST_PLANES") : "(unset)");

    id<MTLDevice> dev = openDevice(plugin);
    if (!dev) { fprintf(stderr, "no Metal device (plugin %s)\n", plugin ? plugin : "system"); return 1; }
    printf("device: %s\n", [[dev name] UTF8String]);

    IOSurfaceRef surf = make_biplanar(w, h, row0, row1);
    if (!surf) { fprintf(stderr, "IOSurfaceCreate refused the %ux%u 2-plane 420v surface (rows %zu/%zu)\n", w, h, row0, row1); return 2; }
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
    printf("surface id %u: %zux%zu, %zu plane(s), alloc %zu\n", IOSurfaceGetID(surf), IOSurfaceGetWidth(surf),
           IOSurfaceGetHeight(surf), IOSurfaceGetPlaneCount(surf), IOSurfaceGetAllocSize(surf));
    for (uint32_t p = 0; p < IOSurfaceGetPlaneCount(surf); p++) {
        uint8_t *pb = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, p);
        printf("  plane %u: %zux%zu, row %zu, offset +%zu\n", p, IOSurfaceGetWidthOfPlane(surf, p),
               IOSurfaceGetHeightOfPlane(surf, p), IOSurfaceGetBytesPerRowOfPlane(surf, p),
               base && pb >= base ? (size_t)(pb - base) : (size_t)-1);
    }

    int rc = 0;
    struct { MTLPixelFormat f; uint32_t w, h; const char *name; } planes[2] = {
        { MTLPixelFormatR8Unorm, w, h, "R8Unorm" },
        { MTLPixelFormatRG8Unorm, w / 2, h / 2, "RG8Unorm" },
    };
    for (int p = 0; p < 2; p++) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:planes[p].f
                                                                                    width:planes[p].w
                                                                                   height:planes[p].h
                                                                                 mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> t = [dev newTextureWithDescriptor:d iosurface:surf plane:(NSUInteger)p];
        printf("plane %d as %ux%u %s: texture %s\n", p, planes[p].w, planes[p].h, planes[p].name,
               t ? "created" : "NIL");
        if (!t) rc = 3;
    }
    printf("plugin branch lines: grep the pid %d in /tmp/nvmtl.log (or syslog), or run 'log show --last 1m --predicate "
           "'process == \\\"surfprobe_metal\\\"'\"\n", getpid());
    CFRelease(surf);
    return rc;
}

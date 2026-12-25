// SPDX-License-Identifier: MIT
// Run with a candidate NVMTLDriver executable. Test each setting in a fresh process.
#import "test_metal_device.h"
#import <IOSurface/IOSurface.h>
#include <unistd.h>

@protocol SharedTextureProperties <MTLDevice>
- (NSString *)vendorName;
- (NSMutableDictionary *)copyIOSurfaceSharedTextureProperties:(MTLTextureDescriptor *)descriptor;
@end

static int check(id<SharedTextureProperties> device, MTLPixelFormat format, size_t w, size_t h, size_t pitch)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
    NSDictionary *p = [device copyIOSurfaceSharedTextureProperties:d];
    size_t row = [p[(__bridge NSString *)kIOSurfaceBytesPerRow] unsignedLongLongValue];
    size_t alloc = [p[(__bridge NSString *)kIOSurfaceAllocSize] unsignedLongLongValue];
    size_t want = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, pitch);
    if (row != want || alloc != IOSurfaceAlignProperty(kIOSurfaceAllocSize, want * h)) {
        fprintf(stderr, "%zux%zu fmt %lu: got row %zu alloc %zu, expected row %zu and matching allocation\n",
                w, h, (unsigned long)format, row, alloc, want);
        return 1;
    }
    IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)p);
    if (!surface) return 1;
    int failed = IOSurfaceGetWidth(surface) != w || IOSurfaceGetHeight(surface) != h ||
                 IOSurfaceGetBytesPerElement(surface) != 4 || IOSurfaceGetBytesPerRow(surface) != want ||
                 IOSurfaceGetAllocSize(surface) < want * h;
    CFRelease(surface);
    return failed;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) return 2;
    @autoreleasepool {
        id<SharedTextureProperties> device = (id)openDevice(argv[1]);
        if (!device) return 1;
        if (argc == 2 ? unsetenv("NVMTL_HIDPI_PITCH") : setenv("NVMTL_HIDPI_PITCH", argv[2], 1)) return 1;
        BOOL enabled = argc == 3 && !strcmp(argv[2], "1") && [[device vendorName] isEqualToString:@"AMD"];
        int errors = check(device, MTLPixelFormatBGRA8Unorm, 2644, 1534, enabled ? 10752 : 10576);
        errors += check(device, MTLPixelFormatBGRA8Unorm_sRGB, 1000, 1000, enabled ? 4096 : 4000);
        errors += check(device, MTLPixelFormatBGRA8Unorm, 1000, 999, 4000);
        errors += check(device, MTLPixelFormatBGRA8Unorm, 303, 64, 1212);
        errors += check(device, MTLPixelFormatBGRA8Unorm, 3200, 1534, 12800);
        errors += check(device, MTLPixelFormatRGBA8Unorm, 2644, 1534, 10576);
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                    width:2644 height:1534 mipmapped:YES];
        errors += [device copyIOSurfaceSharedTextureProperties:d] != nil;
        printf("NVMTL_HIDPI_PITCH=%s (%s), %d failures\n", argc == 2 ? "unset" : argv[2], device.vendorName.UTF8String, errors);
        if (errors) return 1;
    }
    if (argc == 3) return 0;
    fflush(stdout);
    execlp(argv[0], argv[0], argv[1], "1", (char *)NULL);
    perror("exec");
    return 1;
}

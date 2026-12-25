// SPDX-License-Identifier: MIT
// A discarded GPU import must not stamp its backing as current.
#include "test_metal_device.h"
#import <IOSurface/IOSurface.h>
#include <unistd.h>

@protocol ProbeVendor
- (NSString *)vendorName;
@end

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"line %d: %s\n",__LINE__,#c); exit(1); } } while (0)
int main(int argc, char **argv) { @autoreleasepool {
    alarm(30);
    CHECK(argc==2);
    setenv("NVMTL_SURFACE_GPU_IN","1",1);
    id<MTLDevice> dev=openDevice(argv[1]); CHECK(dev);
    if (![[(id<ProbeVendor>)dev vendorName] isEqualToString:@"AMD"]) return 0;
    id<MTLCommandQueue> q=[dev newCommandQueue]; CHECK(q);
    IOSurfaceRef s=IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@2644, (id)kIOSurfaceHeight:@1534,
        (id)kIOSurfaceBytesPerElement:@4, (id)kIOSurfaceBytesPerRow:@10624,
        (id)kIOSurfacePixelFormat:@(0x42475241u)});
    CHECK(s && IOSurfaceGetBytesPerRow(s)==10624);
    MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:2644 height:1534 mipmapped:NO];
    d.storageMode=MTLStorageModeShared;
    d.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
    id<MTLTexture> t=[dev newTextureWithDescriptor:d iosurface:s plane:0]; CHECK(t);
    id<MTLBuffer> bytes=[dev newBufferWithLength:256 options:MTLResourceStorageModeShared];
    CHECK(bytes && bytes.contents);
    for (int i=0;i<3;++i) @autoreleasepool {
        CHECK(IOSurfaceLock(s,0,NULL)==0);
        memset(IOSurfaceGetBaseAddress(s),0x31+i,10624*1534);
        CHECK(IOSurfaceUnlock(s,0,NULL)==0);
        if(i) @autoreleasepool {
            id<MTLCommandBuffer> discarded=[q commandBuffer];
            MTLRenderPassDescriptor *p=[MTLRenderPassDescriptor renderPassDescriptor];
            p.colorAttachments[0].texture=t;
            p.colorAttachments[0].loadAction=MTLLoadActionLoad;
            p.colorAttachments[0].storeAction=MTLStoreActionStore;
            id<MTLRenderCommandEncoder> enc=[discarded renderCommandEncoderWithDescriptor:p];
            CHECK(enc); [enc endEncoding];
        }
        memset(bytes.contents,0xa0+i,256);
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLBlitCommandEncoder> e=[cb blitCommandEncoder]; CHECK(e);
        [e copyFromBuffer:bytes sourceOffset:0 sourceBytesPerRow:256 sourceBytesPerImage:256
            sourceSize:MTLSizeMake(16,1,1) toTexture:t destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
        [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
        CHECK(cb.status==MTLCommandBufferStatusCompleted);
        CHECK(IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL)==0);
        const uint8_t *p=IOSurfaceGetBaseAddress(s);
        CHECK(p && p[0]==0xa0+i && p[63]==0xa0+i && p[64]==0x31+i && p[10624*1534-1]==0x31+i);
        CHECK(IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL)==0);
    }
    CFRelease(s);
    puts("discarded IOSurface import passed");
    return 0;
} }

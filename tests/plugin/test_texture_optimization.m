// SPDX-License-Identifier: MIT
#import "test_metal_device.h"
static int failures,checks;
static void check(id<MTLTexture> t,BOOL value,const char *label){
    if (!t) { fprintf(stderr,"missing %s\n",label);exit(2); }
    checks++;
    if(t.allowGPUOptimizedContents!=value) {
        failures++;
        fprintf(stderr,"%s expected %d, got %d\n",label,value,t.allowGPUOptimizedContents);
    }
}
int main(int argc,const char **argv){ @autoreleasepool {
    if(argc!=2)return 2;
    id<MTLDevice> dev=openDevice(argv[1]);
    if(!dev)return 2;
    for(int j=0;j<3;j++){
        BOOL value=j!=1;
        MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:32 height:32 mipmapped:YES];
        d.storageMode=MTLStorageModeManaged;
        d.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
        if(j)d.allowGPUOptimizedContents=value;
        if(d.allowGPUOptimizedContents!=value)return 2;
        id<MTLTexture> t=[dev newTextureWithDescriptor:d];
        d.allowGPUOptimizedContents=!value;
        check(t,value,"2D after descriptor mutation");
        id<MTLTexture> v=[t newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Uint];
        check(v,value,"format view");
        id<MTLTexture> u=[v newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Uint textureType:MTLTextureType2D levels:NSMakeRange(1,1) slices:NSMakeRange(0,1)];
        check(u,value,"nested mip view");
        id<MTLBuffer> b=[dev newBufferWithLength:1024 options:MTLResourceStorageModeShared];
        d=[MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatR32Uint width:64 resourceOptions:MTLResourceStorageModeShared usage:MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView];
        d.allowGPUOptimizedContents=value;
        id<MTLTexture> bt=[b newTextureWithDescriptor:d offset:256 bytesPerRow:256];
        id<MTLTexture> direct=[dev newTextureWithDescriptor:d];
        d.allowGPUOptimizedContents=!value;
        check(bt,value,"buffer");
        check(direct,value,"device texture buffer");
        check([bt newTextureViewWithPixelFormat:MTLPixelFormatR32Float],value,"buffer view");
    }
    printf("texture optimization metadata checks=%d failures=%d\n",checks,failures);
    return failures?1:0;
}}

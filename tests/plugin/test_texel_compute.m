// SPDX-License-Identifier: MIT
// Exercise Metal's texture-buffer convenience APIs on both sides of a GPU dispatch.
#import "test_metal_device.h"
#include <stdint.h>
#include <unistd.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"failed line %d: %s\n",__LINE__,#x);return 2; } } while (0)
int main(int argc,const char **argv) { @autoreleasepool {
    CHECK(argc==2);alarm(70);
    id<MTLDevice> d=openDevice(argv[1]); CHECK(d);
    NSString *code=@"#include <metal_stdlib>\nusing namespace metal;\n"
    "kernel void transform(texture_buffer<uint, access::read> src [[texture(0)]],"
    " device uint *dst [[buffer(0)]], uint i [[thread_position_in_grid]]) { "
    "dst[i]=(src.read(i).x ^ 0x5a17bcceu) + i*17u; }";
    NSError *err=nil;
    id<MTLLibrary> lib=[d newLibraryWithSource:code options:nil error:&err];
    if(err)NSLog(@"library %@",err); CHECK(lib);
    id<MTLFunction> fn=[lib newFunctionWithName:@"transform"]; CHECK(fn);
    id<MTLComputePipelineState> ps=[d newComputePipelineStateWithFunction:fn error:&err];
    if(err)NSLog(@"pipeline %@",err); CHECK(ps);
    id<MTLCommandQueue> q=[d newCommandQueue];CHECK(q);
    unsigned cases=0,fail=0,guards=0;
    for(unsigned mode=0;mode<2;++mode)for(unsigned offset=0;offset<1024;offset+=256)@autoreleasepool{
        MTLResourceOptions opts=mode?MTLResourceStorageModeManaged:MTLResourceStorageModeShared;
        MTLTextureDescriptor *desc=[MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatR32Uint width:64 resourceOptions:opts usage:MTLTextureUsageShaderRead];
        id<MTLBuffer> src=[d newBufferWithLength:1024 options:opts], dst=[d newBufferWithLength:1024 options:opts];
        CHECK(src.contents && dst.contents);
        id<MTLTexture> view=[src newTextureWithDescriptor:desc offset:offset bytesPerRow:256];
        id<MTLTexture> result=[dst newTextureWithDescriptor:desc offset:offset bytesPerRow:256];
        CHECK(view && result);
        memset(src.contents,0x55,1024);memset(dst.contents,0xad,1024);
        if(mode){[src didModifyRange:NSMakeRange(0,1024)];[dst didModifyRange:NSMakeRange(0,1024)];}
        uint32_t input[64];
        for(unsigned k=0;k<6;k++)@autoreleasepool{
            unsigned x=k?7*k:0,n=k?13:64;
            for(unsigned j=x;j<x+n;j++)input[j]=0xc0310000u+1327*k+j+offset;
            [view replaceRegion:MTLRegionMake1D(x,n) mipmapLevel:0 withBytes:input+x bytesPerRow:0];
            id<MTLCommandBuffer> cb=[q commandBuffer];CHECK(cb);
            id<MTLComputeCommandEncoder> enc=[cb computeCommandEncoder];CHECK(enc);
            [enc setComputePipelineState:ps];[enc setTexture:view atIndex:0];
            [enc setBuffer:dst offset:offset atIndex:0];
            [enc dispatchThreads:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
            [enc endEncoding];
            if(mode){id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder]; CHECK(blit);[blit synchronizeResource:dst];[blit endEncoding];}
            [cb commit];[cb waitUntilCompleted];if(cb.error)NSLog(@"command %@",cb.error);
            CHECK(cb.status==MTLCommandBufferStatusCompleted && !cb.error);
            uint32_t out[66];memset(out,0x66,sizeof out);
            [result getBytes:out+1 bytesPerRow:256 fromRegion:MTLRegionMake1D(0,64) mipmapLevel:0];
            BOOL mismatch=NO;
            for(unsigned j=0;j<64;j++){
                uint32_t want=(input[j]^0x5a17bcceu)+j*17u;
                uint32_t stored=((const uint32_t *)dst.contents)[offset/4+j];
                if(out[j+1]!=want || stored!=want){
                    if(!mismatch && k==0)fprintf(stderr,"mode=%u offset=%u index=%u want=%08x gpu=%08x read=%08x\n",mode,offset,j,want,stored,out[j+1]);
                    mismatch=YES;
                }
            }
            if(out[0]!=0x66666666 || out[65]!=0x66666666)guards++;
            for(unsigned j=0;j<1024;j++)if(j<offset || j>=offset+256){
                if(((uint8_t *)dst.contents)[j]!=0xad || ((uint8_t *)src.contents)[j]!=0x55)guards++;
            }
            cases++;fail+=mismatch;
        }
    }
    printf("GPU dispatches=%u texels=%u mismatched_dispatches=%u guard_errors=%u\n",cases,cases*64,fail,guards);
    return fail || guards ? 1:0;
}}

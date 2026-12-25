/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "NVMTLRegion.h"
// Only an already recorded, self-contained stream can be partitioned. Never
// join encoders or move work past another pass. Reject any unknown operation.
static BOOL nvl_shader(NVMTLFunction *fn, BOOL frag) {
    if (![fn isKindOfClass:[NVMTLFunction class]] || fn->_needsLink || fn->_embedded.count) return NO;
    NSData *code=fn->_spirv;
    if(code.length<20 || (code.length&3) || code.length>16384) return NO;
    const uint32_t *s=code.bytes;
    if(s[0]!=0x07230203 || !s[3] || s[3]>1024) return NO;
    uint8_t output[1024]={0};
    unsigned entries=0,functions=0,samples=0,stores=0;
    for(size_t i=5;i<code.length/4;) {
        const uint32_t *a=s+i;
        const unsigned n=*a>>16,op=*a&65535;
        if(!n || n>code.length/4-i)return NO;
        switch(op){
        case 15: if(n<4 || a[1]!=(frag?4u:0u))return NO; entries++; break;
        case 54: functions++; break;
        case 59: // Input, output, sampler/image or a read-only address table.
            if(n!=4 || a[2]>=s[3] || (a[3]!=1 && a[3]!=3 && !(frag && (a[3]==0 || a[3]==12))))return NO;
            output[a[2]]=a[3]==3;break;
        case 62: // No writes via storage buffers or pointers computed by the shader.
            if(n!=3 || a[1]>=s[3] || !output[a[1]])return NO;
            stores++;break;
        case 87: if(!frag)return NO; samples++;break;
        case 71: if(n<3 || (a[2]==11 && (n!=4 || (frag ? a[3]!=15 : a[3]!=0 && a[3]!=42))))return NO;break;
        // Straight-line scalar/vector arithmetic, declarations and read-only loads.
        // No calls, branches, subgroups, atomics, image writes or framebuffer reads.
        case 1:case 3:case 5:case 10:case 14:case 16:case 17:case 19:case 21:case 22:
        case 23:case 25:case 26:case 27:case 29:case 30:case 32:case 33:case 43:case 44:
        case 46:case 56:case 61:case 65:case 72:case 80:case 81:case 82:case 86:case 112:
        case 129:case 131:case 133:case 196:case 199:case 248:case 253:break;
        default:return NO;
        }
        i+=n;
    }
    return entries==1 && functions==1 && stores && samples==(frag?1:0);
}
static BOOL nvl_surface(NVMTLTexture *t) {
    return [t isKindOfClass:[NVMTLTexture class]] && t->_surf && t->_hostOn &&
        !t->_plane && !t->_parent && !t->_viewParent && !t->_scanTiled && !t->_scanOn &&
        !t->_drawTiled && !t->_vramOn && !t->_backBuf && !t->_aliased &&
        t.pixelFormat==MTLPixelFormatBGRA8Unorm && t.textureType==MTLTextureType2D &&
        t.mipmapLevelCount==1 && t.sampleCount==1 && IOSurfaceGetPlaneCount(t->_surf)<=1;
}
static BOOL nvl_layers(NVMTLDeferredRenderCommandEncoder *s, NVMTLRenderCommandEncoder *real,
                       MTLRenderPassDescriptor *pass) {
    static dispatch_once_t once;static BOOL enabled;
    dispatch_once(&once, ^{ const char *e=getenv("NVMTL_LAYER_TILES");enabled=e && !strcmp(e,"1"); });
    if(!enabled || !s->_ended || !real || real->_refused || s->_ncmd<7 || s->_ncmd>96 ||
       s->_inv.count!=1 || [(NSInvocation *)s->_inv.firstObject selector]!=@selector(endEncoding) ||
       s->_cmds[s->_ncmd-1].kind!=NVP_INV)return NO;
    MTLRenderPassColorAttachmentDescriptor *a=pass.colorAttachments[0];
    NVMTLTexture *dst=(NVMTLTexture *)a.texture;
    if(!nvl_surface(dst) || dst!=real->_target || a.level || a.slice || a.depthPlane || a.resolveTexture ||
       a.loadAction!=MTLLoadActionLoad || a.storeAction!=MTLStoreActionStore ||
       pass.visibilityResultBuffer || pass.depthAttachment.texture || pass.stencilAttachment.texture ||
       pass.renderTargetArrayLength>1 || pass.rasterizationRateMap || pass.renderTargetWidth || pass.renderTargetHeight)return NO;
    for(unsigned i=1;i<8;i++)if(pass.colorAttachments[i].texture)return NO;
    for(unsigned i=0;i<4;i++)if(pass.sampleBufferAttachments[i].sampleBuffer)return NO;
    const uint32_t w=(uint32_t)dst.width,h=(uint32_t)dst.height;
    if((uint64_t)w*h<3840ull*2160 || w>8192 || h>8192)return NO;
    NVMTLRenderPipelineState *pipe=nil;
    NVMTLTexture *src=nil;
    MTLViewport viewport={0}, views[NVL_MAX];
    double maxArea=0;
    NVLRect r={0},regions[NVL_MAX];unsigned count=0;
    for(unsigned i=0;i+1<s->_ncmd;i++){
        const nvp_cmd *c=s->_cmds+i;
        switch(c->kind){
        case NVP_PIPE:
            if(pipe || !c->o0)return NO;
            pipe=(__bridge id)c->o0;
            if(![pipe isKindOfClass:[NVMTLRenderPipelineState class]])return NO;
            break;
        case NVP_FTEX:
            if(src || c->u1 || !c->o0)return NO;
            src=(__bridge id)c->o0;
            if(!nvl_surface(src) || IOSurfaceGetID(src->_surf)==IOSurfaceGetID(dst->_surf))return NO;
            break;
        case NVP_VIEWPORT:
            if(!(c->f0>=0 && c->f1>=0 && c->f2>0 && c->f3>0 &&
               c->f0+c->f2<=w && c->f1+c->f3<=h && c->f4==0 && c->f5==1))return NO;
            viewport=(MTLViewport){c->f0,c->f1,c->f2,c->f3,c->f4,c->f5};break;
        case NVP_SCISSOR:
            if(c->u0>=w || c->u1>=h || !c->u2 || !c->u3 || c->u2>w-c->u0 || c->u3>h-c->u1)return NO;
            r=(NVLRect){c->u0,c->u1,c->u2,c->u3};break;
        case NVP_DRAW3:
            if(!pipe || !src || !r.w || !viewport.width || count==NVL_MAX ||
               c->i0!=MTLPrimitiveTypeTriangle || c->u0 || c->u1!=3)return NO;
            views[count]=viewport;
            if(viewport.width*viewport.height>maxArea)maxArea=viewport.width*viewport.height;
            regions[count++]=r;break;
        default:return NO;
        }
    }
    NVLPlan plan;
    if(!nvl_plan(regions,count,w,h,&plan) || maxArea<2000000)return NO;
    MTLRenderPipelineDescriptor *pd=pipe->_descriptor;
    // The descriptor may contain a default, empty vertex layout. Check the
    // actual pipeline input mask and both resolved shader modules instead.
    if(!pd || pipe->_p.vin_mask ||
       pipe->_p.tess || pipe->_p.skip_draws || pipe->_a8mask || pd.rasterSampleCount!=1 ||
       !pd.colorAttachments[0].blendingEnabled || pd.colorAttachments[0].pixelFormat!=MTLPixelFormatBGRA8Unorm ||
       !nvl_shader(pipe->_linkedVert,NO) ||
       !nvl_shader(pipe->_linkedFrag,YES))return NO;
    // No fallbacks after the first command. Keep the original viewport,
    // original layer order and exact scissor intersection for each pixel.
    [real setRenderPipelineState:pipe];
    [real setFragmentTexture:src atIndex:0];
    // Binding can arm a per-draw generation check, handoff accounting or
    // composition tracing. Preserve the original whole draws in that case.
    // The pipeline and source are already bound, so do not bind them twice.
    if(real->_readyBlock || real->_readyWatch || real->_readyLarge ||
       real->_ctMask || real->_wsMask || real->_selfTex){
        for(unsigned j=0;j<count;j++){
            [real setViewport:views[j]];
            [real setScissorRect:(MTLScissorRect){regions[j].x,regions[j].y,regions[j].w,regions[j].h}];
            [real drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        return YES;
    }
    MTLViewport current={0};
    NVLRect box=plan.bounds;
    for(uint32_t y=box.y;y<box.y+box.h;y+=NVL_H)
    for(uint32_t x=box.x;x<box.x+box.w;x+=NVL_W){
        NVLRect last={0};
        for(unsigned j=0;j<count;j++){
            NVLRect cut;
            if(!nvl_clip(regions[j],(NVLRect){x,y,NVL_W,NVL_H},&cut))continue;
            if(memcmp(&current,&views[j],sizeof current)){
                current=views[j];
                [real setViewport:current];
            }
            if(cut.x!=last.x || cut.y!=last.y || cut.w!=last.w || cut.h!=last.h){
                [real setScissorRect:(MTLScissorRect){cut.x,cut.y,cut.w,cut.h}];last=cut;
            }
            [real drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
    }
    static _Atomic unsigned hits;
    if(atomic_fetch_add(&hits,1)<4) nvlog("layer tiles: %u draws %ux%u",count,box.w,box.h);
    return YES;
}

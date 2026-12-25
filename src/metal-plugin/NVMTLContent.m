// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Included by NVMTLDevice.m. No pixel logging or lookup of foreign IOSurfaces.
#include "nvmtl_content_trace.h"
#include "nvmtl_ready_record.h"
static inline BOOL nvct_reader(NVMTLTexture *t,NVMTLTexture *r){
    return r->_planeHostOn && !r->_plane && !r->_planeOff && !r->_vramOn && !r->_hostOn &&
        !r->_scanOn && !r->_scanTiled && !r->_drawTiled && !t->_drawable && !r->_drawable &&
        !r->_aliased && !r->_heap && !r->_fbo && !r->_wsPlaced && !r->_wsRecycled &&
        (t->_usage & MTLTextureUsageShaderRead) &&
        !(t->_usage & (MTLTextureUsageShaderWrite|MTLTextureUsageRenderTarget)) &&
        (t->_fmt==MTLPixelFormatBGRA8Unorm || t->_fmt==MTLPixelFormatBGRA8Unorm_sRGB) &&
        r->_surf && IOSurfaceGetPlaneCount(r->_surf)<=1 && IOSurfaceGetPixelFormat(r->_surf)==0x42475241;
}
static inline nvct_stamp nvct_producer(NVMTLTexture *r){
    nvmtl_busy_tag t;
    if(nvmtl_busy_read(r->_surf,r->_plane,&t) && t.pid>1 && t.pid!=getpid() && t.seq && (t.done<=1 || (t.pad==NVR_FAMILY && t.done==2))){
        uint64_t now=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        if(t.done || (t.stamp_ns<=now && now-t.stamp_ns<=NVMTL_BUSY_STALE_NS))
            return (nvct_stamp){t.pid,t.seq,t.done};
    }
    return (nvct_stamp){0};
}
static inline void nvct_written(NVMTLCommandBuffer *cb,NVMTLTexture *r,BOOL eligible,nvct_stamp p){
    r->_ctStamp=eligible?p:(nvct_stamp){0};
    if(!eligible)return;
    if(!cb->_surfBatch)cb->_surfBatch=[NSObject new];
    r->_ctOwner=cb->_surfBatch;
}
static inline int nvct_observe(NVMTLTexture *r,unsigned want){
    if(!r || !r->_surf || r->_plane || r->_i.w<512 || r->_i.h<384 ||
       r->_i.w>4096 || r->_i.h>2304 || r->_i.bpp!=4)return 0;
    unsigned role=nvct_role();
    if(!role || (want==3 ? role!=3 : role==3))return 0;
    return os_log_type_enabled(nvct_channel(),OS_LOG_TYPE_INFO) && IOSurfaceGetPlaneCount(r->_surf)<=1;
}
static inline nvct_event nvct_meta(NVMTLTexture *r){
    nvct_event e={0};
    e.role=nvct_role(); e.sid=IOSurfaceGetID(r->_surf);
    e.w=r->_i.w; e.h=r->_i.h; e.seed=IOSurfaceGetSeed(r->_surf);
    e.generation=nvmtl_vram_gen(r->_surf,r->_plane);
    return e;
}
static inline void nvct_write_event(NVMTLTexture *r,uint64_t serial,unsigned kind){
    if(!nvct_observe(r,1))return;
    uint64_t at=nvct_now();
    nvct_event e=nvct_meta(r);
    e.kind=kind;e.serial=e.writer=serial;e.producer=(unsigned)getpid();e.finish=at;
    e.ready=kind==NVCT_COMPLETE;
    nvct_emit(e);
}
static void nvct_relay(NVMTLTexture *r,nvct_event row){
    if(row.role!=3 || r->_plane)return;
    nvr_record x;
    if(!nvr_read(r->_surf,&x) || x.pid!=row.producer || x.seq!=row.writer ||
       x.sid!=row.sid || x.w!=row.w || x.h!=row.h || !x.start || !x.end ||
       x.start>x.end || x.end>nvct_now() || (x.publish && (x.publish<x.start || x.publish>x.end)))return;
    nvct_event a={0};
    a.role=3;a.kind=NVCT_RELAY;a.producer=x.pid;a.writer=x.seq;a.serial=row.serial;
    a.w=x.w;a.h=x.h;a.sid=x.sid;a.seed=x.seed;a.generation=x.gen;a.ready=x.result;
    a.start=x.start;a.submit=x.publish;a.finish=x.end;
    nvct_emit(a);
}
static inline void nvct_bind(NVMTLRenderCommandEncoder *e,NVMTLTexture *r,unsigned slot,void *view,unsigned path,uint64_t start){
    NVMTLCommandBuffer *cb=e->_cb;
    uint64_t now=nvct_now();
    if(!cb || slot>=32)return;
    if(!cb->_ctReads) {
        static _Atomic uint64_t number;
        cb->_ctBatch=atomic_fetch_add(&number,1)+1;
        cb->_ctReads=[NSMutableData dataWithCapacity:4*sizeof(nvct_event)];
    }
    NSUInteger index=cb->_ctReads.length/sizeof(nvct_event);
    if(index>NVCT_READS){
        nvct_event *all=cb->_ctReads.mutableBytes;
        if(all[NVCT_READS].draws<UINT32_MAX)all[NVCT_READS].draws++;
        return;
    }
    nvct_event row=nvct_meta(r);
    row.serial=cb->_ctBatch;row.kind=NVCT_SAMPLE;row.start=start;row.bound=now;
    if(index==NVCT_READS){
        row.kind=NVCT_OVERFLOW;row.draws=1;
        [cb->_ctReads appendBytes:&row length:sizeof row];return;
    }
    nvct_stamp p=nvct_producer(r);
    row.producer=(unsigned)p.pid;row.writer=p.seq;row.ready=p.ready;
    row.slot=slot;row.path=path;
    if(p.pid && p.seq)nvct_relay(r,row);
    [cb->_ctReads appendBytes:&row length:sizeof row];
    e->_wsViews[slot]=view;e->_ctIndex[slot]=(uint8_t)index;e->_ctMask|=1u<<slot;
}
// Only record metadata for a binding already selected by the existing trace.
// Constant blend alpha is not a CALayer opacity or a sampled pixel.
static inline void nvct_layer(NVMTLRenderCommandEncoder *e,NVMTLRenderPipelineState *ps,BOOL allowed,BOOL known){
    NVMTLCommandBuffer *cb=e->_cb;
    uint32_t used=(known?(e->_wsDirect|e->_wsTable):UINT32_MAX)&e->_ctMask&~e->_selfTex;
    if(!used || !cb->_ctReads)return;
    NVMTLTexture *t=e->_target;
    if(t && t->_parent)t=t->_parent;
    if(!t || !t->_surf)return;
    nvly_info z={0};z.when=nvct_now();z.dst=IOSurfaceGetID(t->_surf);
    z.load=e->_layerLoad;z.store=e->_layerStore;z.clear=e->_layerClear;
    z.constant=e->_layerHasConstant?e->_layerConstant:0;
    if(e->_layerHasConstant)z.flags|=NVLY_CONSTANT;
    if(!known)z.flags|=NVLY_UNKNOWN;
    z.action=allowed?1:cb->_readyCut?3:2;
    nvly_clip(&z,t->_i.w,t->_i.h,e->_hasVP?e->_vp:NULL,e->_hasSC?e->_sc:NULL);
    MTLRenderPipelineColorAttachmentDescriptor *a=ps->_descriptor.colorAttachments[0];
    if(a){
        z.mask=(uint32_t)a.writeMask;
        if(a.blendingEnabled){
            z.flags|=NVLY_BLEND;
            z.blend=((uint32_t)a.sourceRGBBlendFactor&31u) |
                (((uint32_t)a.destinationRGBBlendFactor&31u)<<5) |
                (((uint32_t)a.sourceAlphaBlendFactor&31u)<<10) |
                (((uint32_t)a.destinationAlphaBlendFactor&31u)<<15) |
                (((uint32_t)a.rgbBlendOperation&7u)<<20) |
                (((uint32_t)a.alphaBlendOperation&7u)<<23);
        }
    }else z.flags|=NVLY_UNKNOWN;
    nvct_event *rows=cb->_ctReads.mutableBytes;
    for(uint32_t m=used;m;m&=m-1){
        unsigned i=__builtin_ctz(m),ix=e->_ctIndex[i];
        if(ix>=cb->_ctReads.length/sizeof(*rows))continue;
        if(allowed && !nvmtl_ws_slot_matches(&cb->_c,i,e->_wsViews[i],!(e->_wsDirect&(1u<<i))))continue;
        nvly_info *v=&rows[ix].layer;
        if(!v->when)*v=z;
        else{
            v->flags|=NVLY_REPEAT;
            if(v->dst!=z.dst || v->action!=z.action || v->blend!=z.blend || v->constant!=z.constant ||
               v->mask!=z.mask || v->x!=z.x || v->y!=z.y || v->w!=z.w || v->h!=z.h)v->flags|=NVLY_MIXED;
        }
    }
}
static inline void nvct_draw(NVMTLRenderCommandEncoder *e){
    NVMTLCommandBuffer *cb=e->_cb;
    if(!cb || cb->_c.nobind || !cb->_ctReads)return;
    uint32_t mask=e->_ctMask & ~e->_selfTex & (e->_wsDirect | e->_wsTable);
    nvct_event *rows=cb->_ctReads.mutableBytes;
    for(uint32_t m=mask;m;m&=m-1){
        unsigned slot=__builtin_ctz(m),i=e->_ctIndex[slot];
        if(i>=cb->_ctReads.length/sizeof(*rows) ||
           !nvmtl_ws_slot_matches(&cb->_c,slot,e->_wsViews[slot],!(e->_wsDirect&(1u<<slot))))continue;
        if(!rows[i].draws++){
            rows[i].draw=nvct_now();
            NVMTLTexture *t=e->_target;
            if(t && t->_parent)t=t->_parent;
            if(t && t->_surf)rows[i].target=IOSurfaceGetID(t->_surf);
        }
    }
}
static void nvct_commit(NVMTLCommandBuffer *cb){
    if(!cb->_ctReads)return;
    nvct_event *rows=cb->_ctReads.mutableBytes;uint64_t now=nvct_now();
    for(NSUInteger i=0;i<cb->_ctReads.length/sizeof(*rows);i++){rows[i].submit=now;rows[i].display=cb->_ctCD;}
}
static void nvct_finish(NVMTLCommandBuffer *cb,BOOL failed){
    if(!cb->_ctReads)return;
    uint64_t now=nvct_now();
    nvct_event *rows=cb->_ctReads.mutableBytes;
    for(NSUInteger i=0;i<cb->_ctReads.length/sizeof(*rows);i++){
        nvct_event f=rows[i]; f.finish=now;
        if(failed && f.kind==NVCT_SAMPLE)f.kind=NVCT_SAMPLE_ERROR;
        f.finalSeed=UINT32_MAX;
        for(NVMTLTexture *r in cb->_surfReadHolds)if(r->_surf && IOSurfaceGetID(r->_surf)==f.sid){
            f.finalSeed=IOSurfaceGetSeed(r->_surf);break;
        }
        if(f.kind==NVCT_SAMPLE && f.producer && f.writer && !f.ready){
            for(NVMTLTexture *r in cb->_surfReadHolds)if(r->_surf && IOSurfaceGetID(r->_surf)==f.sid){
                nvct_relay(r,f);break;
            }
        }
        nvct_emit(f);
    }
    cb->_ctReads=nil;
}

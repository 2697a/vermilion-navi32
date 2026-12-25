// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Only the tagged producer's read-only BGRA fragment bindings participate.
// The stamp is never a credential and never identifies another image to bind.
static BOOL nvr_foreign(NVMTLTexture *r,nvmtl_busy_tag *v){
    return nvmtl_busy_read(r->_surf,0,v) && v->pad==NVR_FAMILY &&
        v->pid>1 && v->pid!=getpid() && v->seq;
}
static unsigned nvr_fragment(NVMTLRenderCommandEncoder *e,NVMTLTexture *t,NVMTLTexture *r,unsigned slot){
    NVMTLCommandBuffer *cb=e->_cb;
    nvmtl_busy_tag v;
    if(!cb || !r->_surf || r->_plane || t->_drawable || r->_drawable || r->_scanOn ||
       r->_scanTiled || r->_drawTiled || r->_wsPlaced || r->_wsRecycled || r->_vramOn ||
       !(t->_usage&MTLTextureUsageShaderRead) || (t->_usage&(MTLTextureUsageShaderWrite|MTLTextureUsageRenderTarget)) ||
       r->_i.w<512 || r->_i.h<384 || !nvr_scope(r->_surf) || !nvr_foreign(r,&v) ||
       [cb->_surfOverwrites containsObject:r] || nvmtl_surface_pending_write(cb,r))
        return nvmtl_surface_in_for_cb(cb,t);
    nvmtl_hold_import(cb,t,r);
    // The private snapshot belongs to this surface, not necessarily the
    // last composed window. Rotating buffers can otherwise revive an older
    // picture during streamed updates. Use the guarded, bounded path below.
    const int windowInput=slot==3 && r->_i.w>=1024 && r->_i.w<3840 &&
                          r->_i.h>=960 && r->_i.h<2160;
    // A retired private image is a fallback only while the producer is
    // actually pending. Failed and invalid publications must reach the
    // normal rejection path, which records the producer for the blocked draw.
    if(!v.done && !windowInput && nvct_reader(t,r)){
        @synchronized(nvmtl_surface_sync(r)){
            uint64_t now=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            if(v.stamp_ns<=now && now-v.stamp_ns<=NVMTL_BUSY_STALE_NS &&
               r->_ctStamp.pid==v.pid && r->_ctStamp.ready==1 &&
               nvct_preserve(1,r->_ctStable && r->_surfSynced,
                   r->_surfRecording!=nil || r->_ctOwner!=nil,1,[cb->_surfGpuIn containsObject:r]))
                return NVCT_KEEP;
        }
    }
    // Never wait under the texture monitor. One absolute deadline across
    // the command buffer. A failed, abandoned or superseded tag is terminal.
    const int32_t pid=v.pid;
    const uint64_t seq=v.seq;
    if(!e->_readySlots)e->_readySlots=[NSMutableDictionary new];
    e->_readySlots[@(slot)]=@[r,@(pid),@(seq)];
    const uint32_t sid=IOSurfaceGetID(r->_surf);
    uint64_t limit=0,first=0;
    int repeat=0;
    while(!v.done){
        uint64_t now=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        if(v.stamp_ns>now || now-v.stamp_ns>NVMTL_BUSY_STALE_NS)return NVCT_REJECT;
        // Share a single shorter polling budget. Consecutive unready blocks
        // from the same producer converge quickly so WindowServer is not
        // stalled across cascading drag frames. Never reset for another bind.
        if(!limit){
            first=now;
            repeat=nx_repeat((uint32_t)pid,sid,seq,now);
            uint32_t streak=nx_streak_count((uint32_t)pid,now);
            if(!cb->_readyWaitUntil)cb->_readyWaitUntil=now+nx_budget_streak(now,v.stamp_ns,0,streak);
            limit=now+nx_budget_streak(now,v.stamp_ns,repeat,streak);
            if(limit>cb->_readyWaitUntil)limit=cb->_readyWaitUntil;
        }
        if(now>=limit){
            if(now-first>=1000000ull)nx_expired((uint32_t)pid,sid,seq,now);
            nvr_block_mark(r->_surf,(uint32_t)pid,seq,now);
            return repeat?NVCT_RETRY_PENDING:NVCT_PENDING;
        }
        usleep((useconds_t)nx_min(50u,(uint32_t)((limit-now+999)/1000)));
        if(!nvr_foreign(r,&v) || v.pid!=pid || v.seq!=seq)return NVCT_CHANGED;
    }
    if(v.done!=1)return NVCT_REJECT;
    // Recheck the same publication after importing and before its first draw.
    uint32_t seed=IOSurfaceGetSeed(r->_surf), gen=nvmtl_vram_gen(r->_surf,0);
    unsigned path=nvmtl_surface_import(cb,t,YES);
    if(!nvr_foreign(r,&v) || v.pid!=pid || v.seq!=seq || v.done!=1 ||
        IOSurfaceGetSeed(r->_surf)!=seed || nvmtl_vram_gen(r->_surf,0)!=gen)return NVCT_CHANGED;
    nx_streak_clear((uint32_t)pid);
    e->_readySlots[@(slot)]=@[r,@(pid),@(seq),@(seed),@(gen)];
    e->_readyWatch|=1u<<slot;
    return path;
}
static BOOL nvr_draw(NVMTLRenderCommandEncoder *e,BOOL known){
    NVMTLCommandBuffer *cb=e->_cb;
    uint32_t used=(known?(e->_wsDirect|e->_wsTable):UINT32_MAX) & ~e->_selfTex;
    uint32_t blocked=e->_readyBlock & used;
    for(uint32_t m=e->_readyWatch & used;m;m&=m-1){
        unsigned slot=__builtin_ctz(m);
        NSArray *a=e->_readySlots[@(slot)];
        NVMTLTexture *r=a[0];nvmtl_busy_tag v;
        if(!nvr_foreign(r,&v) || v.done!=1 || v.pid!=[a[1] intValue] ||
           v.seq!=[a[2] unsignedLongLongValue] || IOSurfaceGetSeed(r->_surf)!=[a[3] unsignedIntValue] ||
           nvmtl_vram_gen(r->_surf,0)!=[a[4] unsignedIntValue]){
            blocked|=1u<<slot;
            if(e->_ctMask&(1u<<slot)){
                nvct_event *rows=cb->_ctReads.mutableBytes;
                if(rows)rows[e->_ctIndex[slot]].path=NVCT_CHANGED;
            }
        }
    }
    NVMTLTexture *t=e->_target;
    if(t && t->_parent)t=t->_parent;
    IOSurfaceRef target=t?t->_surf:NULL;
    if(blocked){
        cb->_readyBlocked=YES;
        for(uint32_t m=blocked;m;m&=m-1){
            NSArray *a=e->_readySlots[@((unsigned)__builtin_ctz(m))];
            nvr_step(cb,target,NVR_BLOCK,NULL,[a[1] intValue],[a[2] unsignedLongLongValue]);
            if(__builtin_ctz(m)==3 && a.count>=3){
                NVMTLTexture *r=a[0];
                if(r->_i.w>=1024 && r->_i.h>=960)
                    nx_record(cb,target,NULL,(nx_note){NX_BLOCK,[a[1] unsignedIntValue],r->_i.w,r->_i.h,{0}});
            }
        }
        return NO;
    }
    if(!target || nvct_role()!=3)return YES;
    if(e->_readyLoad && (e->_readyLarge & used)==1 && !(e->_readyWatch & used) &&
       !nvr_has_edges(cb) && [cb->_queue.label hasPrefix:@"com.apple.CoreDisplay"] &&
       nvmtl_ws_slot_matches(&cb->_c,0,e->_wsViews[0],!(e->_wsDirect&1u))){
        NVMTLTexture *input=e->_readySlots[@0][0];
        if(nvr_secondary(input->_surf,target)){
            uint32_t sid=IOSurfaceGetID(target);
            if(cb->_cdCutSID && cb->_cdCutSID!=sid)cb->_cdAmbiguous=YES;
            cb->_cdCutSID=sid;
            cb->_readyCut=YES;
            nx_record(cb,target,input->_surf,(nx_note){.op=NX_SKIP});
            return NO;
        }
    }
    for(uint32_t m=(e->_readyLarge|e->_readyWatch) & used;m;m&=m-1){
        unsigned slot=__builtin_ctz(m);
        if(!nvmtl_ws_slot_matches(&cb->_c,slot,e->_wsViews[slot],!(e->_wsDirect&(1u<<slot))))continue;
        NSArray *a=e->_readySlots[@(slot)];
        NVMTLTexture *r=a[0];
        if(e->_readyLarge & (1u<<slot)){
            BOOL full=(!e->_hasSC || (!e->_sc[0] && !e->_sc[1] &&
                e->_sc[2]>=t->_i.w && e->_sc[3]>=t->_i.h)) &&
                (!e->_hasVP || (e->_vp[0]==0 && e->_vp[1]==0 &&
                e->_vp[2]>=t->_i.w && e->_vp[3]>=t->_i.h));
            unsigned op=NVR_READ;
            if(full && slot==0)op=NVR_PRIMARY;
            if(full && slot==3 && !e->_readyLoad && !(e->_readyWatch&(1u<<slot)))op=NVR_BACKGROUND;
            nvr_step(cb,target,op,r->_surf,0,0);
        }
        if(e->_readyWatch & (1u<<slot))
            nvr_step(cb,target,NVR_REPAIR,NULL,[a[1] intValue],[a[2] unsignedLongLongValue]);
    }
    return YES;
}
// Observe actual nonempty draws independently of logging. A full-sized
// scissor alone is not a redraw. Require the corresponding bound source,
// matching target, emitted draw, load/store and all colour channels.
static inline void nx_drawn(NVMTLRenderCommandEncoder *e){
    const uint32_t bit=1u<<3;
    if(!((e->_readyWatch|e->_readyLarge)&bit) || !((e->_wsDirect|e->_wsTable)&bit) ||
        (e->_selfTex&bit) || e->_cb->_c.nobind || !e->_readyLoad || e->_layerStore!=MTLStoreActionStore ||
        !e->_ps || e->_ps->_descriptor.colorAttachments[0].writeMask!=MTLColorWriteMaskAll)return;
    NVMTLTexture *t=e->_target;
    if(t && t->_parent)t=t->_parent;
    if(!t || !t->_surf || t->_i.w!=3840 || t->_i.h!=2160 ||
       !nvmtl_ws_slot_matches(&e->_cb->_c,3,e->_wsViews[3],!(e->_wsDirect&bit)))return;
    NSArray *a=e->_readySlots[@3];
    NVMTLTexture *r=a.firstObject;
    if(!r || !r->_surf || r->_surf==t->_surf)return;
    nvly_info z={0};
    nvly_clip(&z,3840,2160,e->_hasVP?e->_vp:NULL,e->_hasSC?e->_sc:NULL);
    nx_note v={.w=r->_i.w,.h=r->_i.h,.clip={z.x,z.y,z.w,z.h}};
    if(!nx_valid(v.clip) || (z.flags&NVLY_INVALID))return;
    if((e->_readyWatch&bit) && a.count==5 && v.w>=1024 && v.h>=960 && v.w<3840 && v.h<2160){
        v.op=NX_APP;v.pid=[a[1] unsignedIntValue];
    }else if(a.count==1 && v.w==3840 && v.h==2160 && z.w==3840 && z.h==2160 &&
             IOSurfaceGetWidth(r->_surf)==3840 && IOSurfaceGetHeight(r->_surf)==2160){
        v.op=NX_BACK;
    }else return;
    nx_record(e->_cb,t->_surf,r->_surf,v);
}

// Ready7: diagnostic only. Sample *metadata* for window-server slot 3.
// No query allocation, no scissor changes, no extra draws or readback.
// A match here is not proof of coverage. It has no route back to readiness.
#include "nvmtl_bg_observe.h"
#include <os/log.h>
static void nx_background_info(NVMTLRenderCommandEncoder *e,NSUInteger type,NSUInteger count,
                                NSUInteger instances){
    if(!(e->_readyLarge&8u) || nvct_role()!=3)return;
    NVMTLTexture *t=e->_target;
    if(t && t->_parent)t=t->_parent;
    if(!t || !t->_surf || t->_i.w!=3840 || t->_i.h!=2160)return;
    static os_log_t log;
    static dispatch_once_t once;
    dispatch_once(&once,^{log=os_log_create("local.vermilion.exposure","background");});
    if(!os_log_type_enabled(log,OS_LOG_TYPE_INFO))return;
    NSArray *slot=e->_readySlots[@3];
    NVMTLTexture *r=slot.firstObject;
    if(!r || !r->_surf || r->_i.w!=3840 || r->_i.h!=2160)return;
    unsigned flags=0;
    if(!e->_readyLoad || (e->_readyWatch&8u))flags|=1;
    if(e->_visBuf || e->_visActive || e->_visPending)flags|=2;
    if(instances!=1 || !((type==MTLPrimitiveTypeTriangle && (count==3 || count==6)) ||
       (type==MTLPrimitiveTypeTriangleStrip && (count==3 || count==4))))flags|=4;
    if(!e->_ps || e->_layerStore!=MTLStoreActionStore ||
       e->_ps->_descriptor.colorAttachments[0].writeMask!=MTLColorWriteMaskAll)flags|=8;
    if(e->_hasSC && (e->_sc[0] || e->_sc[1] || e->_sc[2]!=3840 || e->_sc[3]!=2160))flags|=16;
    if(e->_hasVP && (e->_vp[0]!=0 || e->_vp[1]!=0 || e->_vp[2]!=3840 || e->_vp[3]!=2160))flags|=32;
    nvk_cmdbuf *c=&e->_cb->_c;
    if(!c->in_rp || c->nobind)flags|=64;
    if((e->_selfTex&8u) || !(8u&(e->_wsDirect|e->_wsTable)) ||
       !nvmtl_ws_slot_matches(c,3,e->_wsViews[3],!(e->_wsDirect&8u)))flags|=128;
    if(slot.count!=1 || r->_surf==t->_surf || IOSurfaceGetWidth(r->_surf)!=3840 ||
       IOSurfaceGetHeight(r->_surf)!=2160)flags|=256;
    unsigned raw=t->_i.samples,publicCount=(unsigned)[t sampleCount];
    unsigned old=flags|(raw!=1?512u:0u);
    unsigned norm=flags|(nx_sample_reason(raw,publicCount)?512u:0u);
    os_log_info(log,"NX7 %{public}llu %{public}u %{public}u %{public}u %{public}u %{public}u %{public}u %{public}u",
        (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW),
        IOSurfaceGetID(t->_surf),IOSurfaceGetID(r->_surf),raw,publicCount,(unsigned)t->_hostOn,old,norm);
}

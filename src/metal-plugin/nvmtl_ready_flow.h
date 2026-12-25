// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "nvmtl_exposure.h"
// Draw order matters. Collect the actual sampled input and its own output,
// not a cross-product of all the textures bound in a command buffer.
enum { NVR_CLEAR, NVR_BLOCK, NVR_READ, NVR_REPAIR, NVR_PRIMARY, NVR_BACKGROUND };
static inline uint64_t nvr_deadline(uint64_t now,uint64_t stamp){
    return now+nx_budget(now,stamp,0);
}
static inline void nvr_step(NVMTLCommandBuffer *cb,IOSurfaceRef dst,unsigned op,
                            IOSurfaceRef src,int pid,uint64_t seq){
    if(!dst || IOSurfaceGetWidth(dst)<1920 || IOSurfaceGetHeight(dst)<1080)return;
    if(src && (IOSurfaceGetID(src)==IOSurfaceGetID(dst) ||
       IOSurfaceGetWidth(src)<1920 || IOSurfaceGetHeight(src)<1080))return;
    if(!cb->_readyFlow)cb->_readyFlow=[NSMutableArray new];
    [cb->_readyFlow addObject:@[(__bridge id)dst,@(op),src?(__bridge id)src:NSNull.null,@(pid),@(seq)]];
}
// Only the WindowServer commit lock touches this ledger. A record is tied
// to the actual IOSurface lifetime, never an app-provided surface ID.
// Each dependency denotes a producer and its last missing publication.
static NSMutableDictionary *nvr_ledger;
// Keep only a small set of original handles alive. If more surfaces rotate
// than fit, keep the missing sequence but drop the strong ref. ID reuse in
// that case can cause an extra block, never an early release.
static NSMutableOrderedSet *nvr_recent;
static uint64_t nvr_last_block;
static void nvr_remove(NSNumber *out){
    [nvr_ledger removeObjectForKey:out];
    [nvr_recent removeObject:out];
}
static void nvr_insert(NSNumber *out,id surface,NSMutableDictionary *deps){
    if(!nvr_recent)nvr_recent=[NSMutableOrderedSet new];
    if(nvr_recent.count>=8){
        NSNumber *prior=nvr_recent.firstObject;
        nvr_ledger[prior]=@[NSNull.null,nvr_ledger[prior][1]];
        [nvr_recent removeObjectAtIndex:0];
    }
    [nvr_recent addObject:out];
    nvr_ledger[out]=@[surface,deps];
}
#include "nvmtl_exposure_flow.h"
static BOOL nvr_missing(uint32_t sid){return nvr_ledger.count && nvr_ledger[@(sid)]!=nil;}
// A geometry observation is not a write or a missed publication.
static inline BOOL nvr_has_edges(NVMTLCommandBuffer *cb){
    for(NSArray *edge in cb->_readyFlow)
        if([edge[1] unsignedIntValue]!=NX_NOTE)return YES;
    return NO;
}
// A load-preserving secondary patch must not poison a clean backing.
// Commit-time flow is still authoritative for draws encoded before the
// producer committed. A rejected draw emits no read edge and no flip.
static BOOL nvr_secondary(IOSurfaceRef src,IOSurfaceRef dst){
    if(!src || !dst || IOSurfaceGetWidth(src)!=IOSurfaceGetWidth(dst) ||
        IOSurfaceGetHeight(src)!=IOSurfaceGetHeight(dst))return NO;
    @synchronized([NVMTLCommandBuffer class]){
        return nvr_missing(IOSurfaceGetID(src));
    }
}
static void nvr_apply(NVMTLCommandBuffer *cb,BOOL primary){
    if(!cb->_readyFlow.count)return;
    ++nx_batch;
    if(!nvr_ledger)nvr_ledger=[NSMutableDictionary new];
    uint64_t now=nvct_now();
    if(cb->_readyBlocked)nvr_last_block=now;
    for(NSArray *edge in cb->_readyFlow){
        IOSurfaceRef dst=(__bridge IOSurfaceRef)edge[0];
        NSNumber *out=@(IOSurfaceGetID(dst));
        unsigned op=[edge[1] unsignedIntValue];
        if(op==NX_NOTE){nx_apply_note(edge,dst);continue;}
        NSMutableDictionary *deps=nvr_ledger[out][1];
        if(op==NVR_CLEAR){
            nx_cell *a=nx_target(dst,NO);
            if(a)*a=(nx_cell){.flags=NX_CLEAR|(a->gap.w?NX_RECOVER:0)};
            nvr_remove(out);continue;
        }
        if(op==NVR_REPAIR){
            NSNumber *missing=deps[edge[3]];
            if(missing && [edge[4] unsignedLongLongValue]>=missing.unsignedLongLongValue){
                [deps removeObjectForKey:edge[3]];
                if(!deps.count)nvr_remove(out);
            }
            continue;
        }
        NSDictionary *src;
        if(op==NVR_BLOCK)src=@{edge[3]:edge[4]};
        else {
            IOSurfaceRef in=(__bridge IOSurfaceRef)edge[2];
            src=nvr_ledger[@(IOSurfaceGetID(in))][1];
            BOOL replace=primary && op==NVR_PRIMARY && !src.count &&
                IOSurfaceGetWidth(in)==3840 && IOSurfaceGetHeight(in)==2160 &&
                IOSurfaceGetWidth(dst)==2560 && IOSurfaceGetHeight(dst)==1440;
            nx_copy(dst,in,replace);
            if(!src.count){
                // A new full backing replaces the primary 3:2 composition.
                // A waited, same-size or incidental read is only a patch.
                // If the window was closed, a fresh full-size background
                // redraw after a quiet period can replace abandoned content.
                // Time alone, a patch or a dirty input never clears a mark.
                if(op==NVR_BACKGROUND && now-nvr_last_block>500000000ull &&
                   IOSurfaceGetWidth(in)==IOSurfaceGetWidth(dst) &&
                   IOSurfaceGetHeight(in)==IOSurfaceGetHeight(dst))nvr_remove(out);
                if(primary && op==NVR_PRIMARY &&
                   2*IOSurfaceGetWidth(in)==3*IOSurfaceGetWidth(dst) &&
                   2*IOSurfaceGetHeight(in)==3*IOSurfaceGetHeight(dst))
                    nvr_remove(out);
                continue;
            }
        }
        if(!deps){
            deps=[NSMutableDictionary new];
            nvr_insert(out,edge[0],deps);
        }
        for(NSNumber *pid in src)if(!deps[pid] ||
             [src[pid] unsignedLongLongValue]>[deps[pid] unsignedLongLongValue])deps[pid]=src[pid];
    }
}

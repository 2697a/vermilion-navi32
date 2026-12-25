// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "nvmtl_exposure.h"
// Commit-ordered metadata only. No retained surface, lookup by foreign ID,
// window-server call, extra texture or readback. Only 1080 HiDPI trial sizes.
enum { NX_NOTE=90, NX_APP, NX_BLOCK, NX_BACK, NX_SKIP };
typedef struct { uint32_t op,pid,w,h; nx_rect clip; } nx_note;
static uint64_t nx_batch;
static struct {uint32_t sid,w,h;uint64_t age;nx_cell cell;} nx_targets[32];
// Expire old observations even if both targets continue to be used.
// No expiry modifies producer tracking, readiness, or any pixel data.
static inline void nx_age(nx_cell *a){
    if(!a->gap.w){a->expires=0;return;}
    if(!a->expires)a->expires=nx_batch+48;
    else if(nx_batch>=a->expires)*a=(nx_cell){0};
}
static nx_cell *nx_target(IOSurfaceRef sf,int create){
    uint32_t sid=IOSurfaceGetID(sf),w=(uint32_t)IOSurfaceGetWidth(sf),h=(uint32_t)IOSurfaceGetHeight(sf);
    if(!sid || !((w==3840 && h==2160)||(w==2560 && h==1440)))return NULL;
    unsigned pos=32;
    for(unsigned j=0;j<32;j++){
        if(nx_targets[j].sid==sid){
            if(nx_targets[j].w==w && nx_targets[j].h==h){
                nx_age(&nx_targets[j].cell);nx_targets[j].age=nx_batch;return &nx_targets[j].cell;
            }
            pos=j;break;
        }
        if( (pos==32 || nx_targets[j].age<nx_targets[pos].age))pos=j;
    }
    if(!create || pos==32)return NULL;
    nx_targets[pos].sid=sid;nx_targets[pos].w=w;nx_targets[pos].h=h;nx_targets[pos].age=nx_batch;
    nx_targets[pos].cell=(nx_cell){0};return &nx_targets[pos].cell;
}
static void nx_record(NVMTLCommandBuffer *cb,IOSurfaceRef dst,IOSurfaceRef src,nx_note e){
    if(!dst || IOSurfaceGetWidth(dst)!=3840 || IOSurfaceGetHeight(dst)!=2160)return;
    if(!cb->_readyFlow)cb->_readyFlow=[NSMutableArray new];
    [cb->_readyFlow addObject:@[(__bridge id)dst,@(NX_NOTE),src?(__bridge id)src:NSNull.null,
        [NSData dataWithBytes:&e length:sizeof e]]];
}
static void nx_apply_note(NSArray *edge,IOSurfaceRef dst){
    nx_note e;[edge[3] getBytes:&e length:sizeof e];
    nx_cell *a=nx_target(dst,YES);if(!a)return;
    IOSurfaceRef src=edge[2]==NSNull.null?NULL:(__bridge IOSurfaceRef)edge[2];
    if(e.op==NX_SKIP){
        nx_cancel(a,src?nx_target(src,NO):NULL);
    }else if(e.op==NX_BLOCK){
        nx_block(a,e.pid,e.w,e.h);
        for(unsigned i=0;i<32;i++){
            if(nx_targets[i].w!=3840 || nx_targets[i].h!=2160 ||
               nx_batch-nx_targets[i].age>48)continue;
            nx_observe(&nx_targets[i].cell,a,e.pid,e.w,e.h,nx_batch);
        }
    }else if(e.op==NX_BACK){
        // Clip alone does not establish that the background was repainted.
        a->flags|=NX_BACKGROUND;
    }else if(e.op==NX_APP){
        if(a->pid && (a->pid!=e.pid || (e.clip.w==e.w && e.clip.h==e.h &&
           (a->prior.x!=e.clip.x || a->prior.y!=e.clip.y))))*a=(nx_cell){0};
        nx_app(a,e.pid,e.w,e.h,e.clip,nx_batch,0);
    }
    nx_age(a);
}
static void nx_copy(IOSurfaceRef dst,IOSurfaceRef src,BOOL primary){
    if(!primary)return;
    nx_cell *s=nx_target(src,NO);
    nx_cell *t=nx_target(dst,YES);
    if(!t || t==s)return;
    *t=(nx_cell){.origin=IOSurfaceGetID(src)};
    if(s){
        t->gap=s->gap;t->expires=s->expires;t->flags=s->flags;
        s->flags=0;
    }
}

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include <stdint.h>
#include <pthread.h>

#include "nvmtl_coverage.h"
// gap is the trace envelope only. Keep exact strips on each surface.
static uint64_t nx_version;
enum { NX_CUT=1, NX_SHRINK=2, NX_RECOVER=4, NX_INHERIT=8, NX_HOLD=16,
       NX_BACKGROUND=32, NX_CLEAR=64, NX_UNCONFIRMED=128 };
typedef struct {
    nx_rect prior,gap,cover;
    nx_region debt;
    uint64_t version,possible,armed,reported,expires;
    unsigned coarse;uint64_t offer,measuring;
    uint64_t coverBatch;
    uint64_t pulseBatch;
    uint32_t pulsePid,pulseW,pulseH;
    uint32_t pid,hintPid,hintW,hintH,cut,flags,origin;
} nx_cell;
static inline void nx_add(nx_cell *a,nx_rect r){
    if(!nx_valid(r))return;
    for(unsigned i=0;i<a->debt.n;i++)if(nx_contains(a->debt.r[i],r))return;
    nx_region v=a->debt;
    if(!nx_sub(&v,r) || !nx_push(&v,r)){
        // Retain a conservative envelope on fragmentation. Never request
        // a redraw of this envelope or turn overflow into proof.
        v=(nx_region){.r={nx_union(a->gap,r)},.n=1};a->coarse=1;
    }
    a->possible=a->offer=0;
    a->version=++nx_version;
    a->armed=0;
    a->debt=v;a->gap=nx_bounds(&v);
}
// Only verified coverage may call this function. A clipped draw by itself
// is never proof. Other canvases own independent copies of the strips.
static inline void nx_background(nx_cell *a,nx_rect r,uint64_t batch){
    if(!nx_valid(r))return;
    a->coverBatch=batch;a->cover=r;a->flags|=NX_BACKGROUND;
    if(!a->gap.w || !nx_sub(&a->debt,r))return;
    a->gap=nx_bounds(&a->debt);
    if(!a->gap.w){
        a->flags|=NX_RECOVER;a->possible=a->armed=0;a->coarse=0;
    }
}
static inline int nx_result(nx_cell *a,nx_probe q){
    if(!a || !a->gap.w || !q.version || a->version!=q.version ||
       !q.token || a->armed!=q.token || !nx_valid(q.r) || q.samples!=(uint64_t)q.r.w*q.r.h)return 0;
    nx_background(a,q.r,0);return 1;
}
static inline void nx_shrink(nx_cell *a,uint32_t w,uint32_t h,uint64_t batch){
    nx_rect p=a->prior;
    if(!nx_valid(p) || !w || !h || (w>=p.w && h>=p.h))return;
    a->flags|=NX_SHRINK;
    nx_rect right={p.x+w,p.y,p.w>w?p.w-w:0,p.h};
    nx_rect bottom={p.x,p.y+h,nx_min(p.w,w),p.h>h?p.h-h:0};
    if(!batch || batch!=a->coverBatch || !nx_contains(a->cover,right))nx_add(a,right);
    if(!batch || batch!=a->coverBatch || !nx_contains(a->cover,bottom))nx_add(a,bottom);
}
static inline void nx_block(nx_cell *a,uint32_t pid,uint32_t w,uint32_t h){
    a->hintPid=pid;a->hintW=w;a->hintH=h;
}
// A blocked publication is evidence of a transition, not evidence of
// damage by itself. Do not copy one canvas' entire gap onto the other.
static inline int nx_peers(const nx_cell *a,const nx_cell *b){
    return b && a->pid && b->pid==a->pid && nx_valid(a->prior) && nx_valid(b->prior) &&
           a->prior.x==b->prior.x && a->prior.y==b->prior.y;
}
static inline void nx_observe(nx_cell *a,const nx_cell *src,uint32_t pid,uint32_t w,uint32_t h,uint64_t batch){
    if(!nx_peers(a,src) || a->pid!=pid || !w || !h || w>a->prior.w || h>a->prior.h ||
        (w==a->prior.w && h==a->prior.h))return;
    a->pulseBatch=batch;a->pulsePid=pid;a->pulseW=w;a->pulseH=h;
}
static inline void nx_cancel(nx_cell *a,const nx_cell *b){
    // A missed patch only exposes this window if the corresponding
    // producer was actually blocked on the other canvas.
    if(!a->pid || !b)return;
    if(a->pid!=b->hintPid){
        // The producer may already have finished on the skipped canvas.
        // A new texture does not repair the pixels outside its bounds.
        if(nx_peers(a,b) && b->gap.w && b->prior.w<=a->prior.w && b->prior.h<=a->prior.h &&
           (b->prior.w<a->prior.w || b->prior.h<a->prior.h)){
            a->cut=1;a->flags|=NX_CUT|NX_INHERIT;
            nx_shrink(a,b->prior.w,b->prior.h,0);
        }
        return;
    }
    a->cut=1;a->flags|=NX_CUT;
    nx_shrink(a,b->hintW,b->hintH,0);
}
static inline void nx_app(nx_cell *a,uint32_t pid,uint32_t w,uint32_t h,nx_rect clip,uint64_t batch,int partial){
    if(!pid || !nx_valid(clip))return;
    int exact=!partial && clip.w==w && clip.h==h;
    if(a->pulsePid){
        if(a->pulsePid==pid && a->pid==pid && batch>=a->pulseBatch && batch-a->pulseBatch<=12 &&
           w==a->pulseW && h==a->pulseH && a->coverBatch<a->pulseBatch &&
           clip.x>=a->prior.x && clip.y>=a->prior.y &&
           clip.x+clip.w<=a->prior.x+w && clip.y+clip.h<=a->prior.y+h){
            nx_shrink(a,w,h,batch);
            if(a->gap.w)a->flags|=NX_INHERIT;
        }
        a->pulsePid=0;
    }
    if(a->pid==pid && nx_valid(a->prior)){
        // A later window expansion can put fresh application pixels back
        // on a strip being measured. Invalidate the earlier fence result.
        if(a->gap.w && nx_inter(clip,a->gap).w && (w>a->prior.w || h>a->prior.h)){
            a->version=++nx_version;a->armed=a->possible=a->offer=0;
        }
        if(exact && (clip.x!=a->prior.x || clip.y!=a->prior.y)){
            // A move alone is outside this trial. Do not forgive old debt.
            if(a->cut && (w<a->prior.w || h<a->prior.h))nx_add(a,a->prior);
        }else if(exact || a->cut){
            // Ordinary partial composition can already include a valid
            // desktop patch. Do not synthesize missing coverage from a
            // size difference alone. Keep accumulating outstanding gaps.
            if(w<a->prior.w || h<a->prior.h)a->flags|=NX_SHRINK;
            if(a->cut || a->gap.w)nx_shrink(a,w,h,batch);
        }
        if(a->cut && !exact && w<=3840-a->prior.x && h<=2160-a->prior.y){
            a->prior.w=w;a->prior.h=h;
        }
        a->cut=0;
    }
    if(exact){a->pid=pid;a->prior=clip;a->cut=0;}
    if(a->hintPid==pid)a->hintPid=0;
}
static inline void nx_transfer(nx_cell *dst,const nx_cell *src,int replace){
    if(src==dst)return;
    if(replace){
        if(dst->gap.w && !src->gap.w)dst->flags|=NX_RECOVER;
        dst->gap=src->gap;dst->debt=src->debt;dst->version=src->version;
        dst->coarse=src->coarse;dst->possible=src->possible;dst->armed=0;
    }else for(unsigned i=0;i<src->debt.n;i++)nx_add(dst,src->debt.r[i]);
    if(src->gap.w)dst->flags|=NX_INHERIT;
}
// A second poll for the very same writer gets a short budget. Never reuse
// the result of an earlier poll. No lock is held during import or sleep.
typedef struct{uint32_t pid,sid;uint64_t seq,at;} nx_wait;
typedef struct{uint32_t pid,count;uint64_t at;} nx_streak_slot;
static pthread_mutex_t nx_wait_lock=PTHREAD_MUTEX_INITIALIZER;
static nx_wait nx_recent[32];
static nx_streak_slot nx_streaks[16];
#define NX_STREAK_WINDOW_NS (60000000ull)
static inline int nx_repeat(uint32_t pid,uint32_t sid,uint64_t seq,uint64_t now){
    pthread_mutex_lock(&nx_wait_lock);
    nx_wait a=nx_recent[sid%32];
    pthread_mutex_unlock(&nx_wait_lock);
    return a.at && a.pid==pid && a.sid==sid && a.seq==seq && now>=a.at && now-a.at<8500000ull;
}
static inline uint32_t nx_streak_count(uint32_t pid,uint64_t now){
    pthread_mutex_lock(&nx_wait_lock);
    nx_streak_slot s=nx_streaks[pid%16];
    pthread_mutex_unlock(&nx_wait_lock);
    return (s.at && s.pid==pid && now>=s.at && now-s.at<NX_STREAK_WINDOW_NS)?s.count:0u;
}
static inline void nx_streak_clear(uint32_t pid){
    pthread_mutex_lock(&nx_wait_lock);
    if(nx_streaks[pid%16].pid==pid)nx_streaks[pid%16]=(nx_streak_slot){0};
    pthread_mutex_unlock(&nx_wait_lock);
}
static inline void nx_expired(uint32_t pid,uint32_t sid,uint64_t seq,uint64_t now){
    pthread_mutex_lock(&nx_wait_lock);
    nx_recent[sid%32]=(nx_wait){pid,sid,seq,now};
    nx_streak_slot *s=&nx_streaks[pid%16];
    if(s->at && s->pid==pid && now>=s->at && now-s->at<NX_STREAK_WINDOW_NS){
        if(s->count<16u)s->count++;
        s->at=now;
    }else{
        *s=(nx_streak_slot){pid,1u,now};
    }
    pthread_mutex_unlock(&nx_wait_lock);
}
// Metadata never changes the real producer's polling budget.
static inline uint64_t nx_budget(uint64_t now,uint64_t stamp,int repeat){
    if(now-stamp>=80000000ull)return 100000ull;
    return repeat?4500000ull:8500000ull;
}
// Anti-cascade budget: prevent consecutive unready hits from stalling
// WindowServer's main thread for 10x 8.5 ms during rapid resize drags.
static inline uint64_t nx_budget_streak(uint64_t now,uint64_t stamp,int repeat,uint32_t streak){
    if(now-stamp>=80000000ull)return 100000ull;
    if(streak>=2u)return 1500000ull;
    return repeat?3000000ull:8500000ull;
}

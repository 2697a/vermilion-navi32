// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// proof 0 is a normal write. Only 1 may retain the previous write ID.
// Other values identify why a cancelled draw was not a proven no-op.
enum { NVCD_WRITE=0, NVCD_UNCHANGED=1, NVCD_UNCERTAIN, NVCD_ENCODERS,
       NVCD_SURFACES, NVCD_BACKING, NVCD_STORED, NVCD_DREW, NVCD_FLOW };
/* One scanout plane. Sequence follows command-buffer commit order, NOT
 * completion order. A newer writer invalidates only its own surface. */
enum { NVCD_CAP=32, NVCD_RING=512 };
enum { NVCD_OK=0, NVCD_OLDER, NVCD_REWRITTEN, NVCD_EVICTED, NVCD_RESET,
       NVCD_GPU_ERROR, NVCD_INACTIVE, NVCD_HEAD, NVCD_GEOM, NVCD_BUSY,
       NVCD_OFF, NVCD_REFUSED, NVCD_NO_COPY, NVCD_INVALID, NVCD_UNREADY,
       NVCD_LATCH_BUSY, NVCD_COALESCED, NVCD_SLOT_CHANGED, NVCD_DEFER, NVCD_CUT };
#define NVCD_LATCH_V2 1
static inline unsigned nvcd_slot_action(uint32_t front,uint32_t pending,uint32_t k,
                                        unsigned used,unsigned flags,int late){
    if(k>=3 || front==k || pending==k || !used || (flags&7u)!=4u)return NVCD_SLOT_CHANGED;
    if(pending!=UINT32_MAX)return late?NVCD_LATCH_BUSY:NVCD_DEFER;
    return NVCD_OK;
}
typedef struct {
    uint64_t seq, commit, done, enter, locked, copy, ready, flip, end;
    uint64_t vbl, presents, latched, replaced, event;
    uint64_t generation, writer, prior_writer, prior_accepted, flip_predecessor;
    uint32_t proof,canvas,exposure,ex,ey,ew,eh;
    uint32_t sid, waited, reason, front, pending, slot, width, height, held, deferred, pending_at_flip;
} nvcd_frame;
typedef struct {
    uint64_t next, accepted, reset, last_ok, generation, latest_write;
    nvcd_frame candidate;
    struct {uint64_t last,generation; uint32_t sid;} at[NVCD_CAP];
} nvcd_book;
static inline nvcd_frame nvcd_begin_mode(nvcd_book *s,uint32_t sid,int waited,uint64_t now,unsigned proof) {
    unsigned pos=0;
    for(unsigned i=0;i<NVCD_CAP;i++){
        if(s->at[i].last && s->at[i].sid==sid){pos=i;break;}
        if(s->at[i].last<s->at[pos].last)pos=i;
    }
    nvcd_frame f={0};
    f.sid=sid; f.seq=++s->next; f.waited=!!waited; f.commit=now;
    f.front=f.pending=f.slot=f.pending_at_flip=UINT32_MAX;
    f.proof=proof;f.prior_accepted=s->accepted;
    if(s->at[pos].sid==sid && s->at[pos].last>s->reset){
        f.prior_writer=s->at[pos].last;
        f.generation=s->at[pos].generation;
    }
    if(proof==NVCD_UNCHANGED){
        f.writer=f.prior_writer;
        return f; // do not allocate, evict, supersede or arm a copy
    }
    f.writer=s->latest_write=f.seq;
    f.generation=++s->generation;
    s->at[pos].sid=sid;s->at[pos].last=f.seq;s->at[pos].generation=f.generation;
    return f;
}
static inline nvcd_frame nvcd_begin(nvcd_book *s,uint32_t sid,int waited,uint64_t now){
    return nvcd_begin_mode(s,sid,waited,now,NVCD_WRITE);
}
static inline unsigned nvcd_check(const nvcd_book *s,const nvcd_frame *f) {
    if(!f->seq || !f->sid || !f->generation || f->writer!=f->seq)return NVCD_INVALID;
    if(f->seq<=s->reset)return NVCD_RESET;
    if(f->seq<=s->accepted)return NVCD_OLDER;
    for(unsigned i=0;i<NVCD_CAP;i++)if(s->at[i].sid==f->sid)
        return s->at[i].generation==f->generation && s->at[i].last==f->writer ? NVCD_OK : NVCD_REWRITTEN;
    return NVCD_EVICTED;
}
static inline void nvcd_result(nvcd_book *s,const nvcd_frame *f,int rc) {
    if(!rc && f->writer==f->seq && f->seq>s->accepted){s->accepted=f->seq;s->last_ok=f->end;}
}
static inline void nvcd_invalidate(nvcd_book *s){s->reset=s->next;s->last_ok=0;}
static inline void nvcd_eligible(nvcd_book *s,const nvcd_frame *f,unsigned w,unsigned h){
    s->candidate=*f;s->candidate.width=w;s->candidate.height=h;
}
// Drop speculative work only inside one 100 Hz interval of a successful
// handoff. Never sacrifice a final frame to an incomplete or stale successor.
static inline int nvcd_skip_copy(const nvcd_book *s,const nvcd_frame *f,uint64_t now){
    const nvcd_frame *n=&s->candidate;
    return s->last_ok && now>=s->last_ok && now-s->last_ok<10000000ull &&
        n->seq>f->seq && n->sid!=f->sid && n->width==f->width && n->height==f->height &&
        n->seq==s->latest_write && nvcd_check(s,n)==NVCD_OK;
}
typedef struct {
    uint64_t serial,lost;
    unsigned start,count;
    nvcd_frame items[NVCD_RING];
} nvcd_ring;
static inline void nvcd_push(nvcd_ring *r,nvcd_frame f){
    if(r->count==NVCD_RING){r->start=(r->start+1)%NVCD_RING; r->count--; r->lost++;}
    f.event=++r->serial;
    r->items[(r->start+r->count++)%NVCD_RING]=f;
}
static inline int nvcd_pop(nvcd_ring *r,nvcd_frame *f){
    if(!r->count)return 0;
    *f=r->items[r->start]; r->start=(r->start+1)%NVCD_RING; r->count--;return 1;
}

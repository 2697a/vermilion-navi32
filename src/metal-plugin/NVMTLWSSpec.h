/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "NVMTLWSCache.h"
#include <stdio.h>
enum { WSSpecCap=512 };
typedef struct {
    WSKey key;
    uint64_t seen,shorts,cold,large,backoff,rebuild,probe,tries,newImages,hits,miss,
             parked,clean,scrub_fail,scrubs,us,max_us,wait_us,max_wait_us,
             once,multi,mature,draw,hit_draw,busy,full,limited,revoked_take;
} WSSpec;
typedef struct { WSSpec entries[WSSpecCap+1]; unsigned count; } WSSpecTable;
// Independent of the 32-entry prediction LRU. Overflow has width zero.
// The caller holds wsHistoryLock. No pointers to textures or surfaces.
static inline WSSpec *ws_spec(WSSpecTable *t,WSKey k) {
    unsigned hash=k.shape.w*2654435761u+k.shape.h*103u+k.shape.row*31u+
                  k.shape.format*13u+k.shape.usage*7u+(unsigned)k.options+k.storage;
    for (unsigned i=0;i<WSSpecCap;i++) {
        WSSpec *s=&t->entries[(hash+i)%WSSpecCap];
        if (!s->key.shape.w) {s->key=k; ++t->count; return s;}
        if (ws_same_key(k,s->key)) return s;
    }
    t->count=WSSpecCap+1;
    return &t->entries[WSSpecCap];
}
static inline uint64_t ws_elapsed_us(uint64_t start,uint64_t end) {
    return end>start ? 1+(end-start-1)/1000 : 0;
}
static inline void ws_duration(WSSpec *s,uint64_t queued,uint64_t begin,uint64_t end,int ok) {
    uint64_t wait=ws_elapsed_us(queued,begin),us=ws_elapsed_us(begin,end);
    ++s->scrubs;s->scrub_fail+=!ok;
    s->us+=us;s->wait_us+=wait;
    if (us>s->max_us) s->max_us=us;
    if (wait>s->max_wait_us) s->max_wait_us=wait;
}
// Called on the serial retirement worker only, after the table is detached.
static inline void ws_emit_specs(FILE *f,const WSSpecTable *t,int pid,uint64_t batch) {
    fprintf(f,"pid %d NVMTL: ws174 cache spec_begin batch=%llu count=%u\n",pid,batch,t->count);
    for (unsigned i=0;i<=WSSpecCap;i++) {
        const WSSpec *s=t->entries+i; WSKey k=s->key;
        if (!k.shape.w && !(i==WSSpecCap && t->count>WSSpecCap)) continue;
        fprintf(f,"pid %d NVMTL: ws174 cache spec batch=%llu w=%u h=%u row=%u fmt=%u usage=%u opt=%llu storage=%u"
                " seen=%llu short=%llu cold=%llu large=%llu backoff=%llu rebuild=%llu probe=%llu"
                " tries=%llu new=%llu hits=%llu miss=%llu parked=%llu clean=%llu scrub_fail=%llu"
                " scrubs=%llu us=%llu max_us=%llu wait_us=%llu max_wait_us=%llu"
                " once=%llu multi=%llu mature=%llu draw=%llu hit_draw=%llu busy=%llu full=%llu limited=%llu revoked_take=%llu\n",
                pid,batch,k.shape.w,k.shape.h,k.shape.row,k.shape.format,k.shape.usage,k.options,k.storage,
                s->seen,s->shorts,s->cold,s->large,s->backoff,s->rebuild,s->probe,
                s->tries,s->newImages,s->hits,s->miss,s->parked,s->clean,s->scrub_fail,
                s->scrubs,s->us,s->max_us,s->wait_us,s->max_wait_us,
                s->once,s->multi,s->mature,s->draw,s->hit_draw,s->busy,s->full,s->limited,s->revoked_take);
    }
    fprintf(f,"pid %d NVMTL: ws174 cache spec_end batch=%llu count=%u\n",pid,batch,t->count);
}

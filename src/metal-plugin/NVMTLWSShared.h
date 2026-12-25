// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "NVMTLWSSerial.h"
// Trusted participants, one host ABI. The coordinator initializes once
// before handing out the descriptor, never resizes or resets a live page.
// No pointers, locks private to a process, pixel bytes, or PID liveness tests.
#define N35_MAGIC UINT64_C(0x4e564d544c350001)
#define N35_WRITER (UINT64_C(1)<<63)
typedef struct {
    uint32_t surface,reserved;
    _Atomic uint64_t state;
    uint64_t last;
    N27Version version;
} N35Gate;
typedef struct {
    uint64_t magic,session;
    uint32_t count,bytes;
    N35Gate gates[N27_LIMIT];
} N35Page;
typedef struct {
    uint64_t magic,session,screen,generation,acquire,batch,pass;
    uint32_t count,width,height,format;
    N27Version prior;
} N35Header;
typedef struct {N30Layout layout;N30Quad command;N31Triangles triangles;} N35Item;
static inline int n35_stamp(N27Version v){
    return !v.backing&&v.owner&&v.seq&&v.surface&&v.ready==1;
}
static inline int n35_same(N27Version v,N27Version w){
    return n35_stamp(v)&&n35_stamp(w)&&v.owner==w.owner&&v.seq==w.seq&&
           v.seed==w.seed&&v.gen==w.gen&&v.surface==w.surface;
}
static inline int n35_init(N35Page *p,uint64_t session,const N27Version *v,size_t count){
    if(!p||!v||!count||count>N27_LIMIT||!session||p->magic||
       !atomic_is_lock_free(&p->gates[0].state))return 0;
    for(unsigned i=0;i<count;i++){
        if(!n35_stamp(v[i])||(i&&v[i-1].surface>=v[i].surface))return 0;
        N35Gate *g=p->gates+i;
        g->surface=v[i].surface;g->version=v[i];g->last=0;atomic_init(&g->state,0);
    }
    p->session=session;p->count=(uint32_t)count;p->bytes=sizeof *p;p->magic=N35_MAGIC;
    return 1;
}
static inline N35Gate *n35_find(N35Page *p,uint64_t session,uint32_t surface){
    if(!p||p->magic!=N35_MAGIC||!session||p->session!=session||p->bytes!=sizeof *p)return NULL;
    unsigned n=p->count,lo=0,hi=n;
    if(!n||n>N27_LIMIT)return NULL;
    while(lo<hi){
        unsigned mid=(lo+hi)/2;
        if(p->gates[mid].surface<surface)lo=mid+1;else hi=mid;
    }
    return lo<n&&p->gates[lo].surface==surface?p->gates+lo:NULL;
}
// Each successful read is owned by one local receipt until its single
// terminal transition. A crashed reader keeps the count, never auto-unlocks.
static inline void n35_drop(N35Gate *g){atomic_fetch_sub(&g->state,1);}
static inline int n35_read(N35Gate *g,N27Version v){
    if(!g||g->surface!=v.surface)return 0;
    uint64_t old=atomic_load(&g->state);
    if(old>=UINT32_MAX||!atomic_compare_exchange_strong(&g->state,&old,old+1))return 0;
    if(n35_same(g->version,v))return 1;
    n35_drop(g);return 0;
}
static inline uint64_t n35_write(N35Gate *g,N27Version v){
    uint64_t zero=0;
    if(!g||g->surface!=v.surface||!atomic_compare_exchange_strong(&g->state,&zero,N35_WRITER))return 0;
    if(g->last>=INT32_MAX||!n35_same(g->version,v)){atomic_store(&g->state,0);return 0;}
    uint64_t ticket=(++g->last<<32)|g->surface;
    atomic_store(&g->state,N35_WRITER|ticket);
    return ticket;
}
// Abort is legal only when no bytes changed and no work was submitted.
static inline int n35_abort(N35Gate *g,uint64_t ticket){
    uint64_t expected=N35_WRITER|ticket;
    return g&&ticket&&ticket<N35_WRITER&&atomic_compare_exchange_strong(&g->state,&expected,0);
}
static inline int n35_finish(N35Gate *g,uint64_t ticket,N27Version v){
    uint64_t expected=N35_WRITER|ticket;
    if(!g||!ticket||ticket>=N35_WRITER||!n35_stamp(v)||g->surface!=v.surface||
       !atomic_compare_exchange_strong(&g->state,&expected,N35_WRITER))return 0;
    if(v.owner!=g->version.owner||v.seq<=g->version.seq){
        atomic_store(&g->state,expected);return 0;
    }
    g->version=v;atomic_store(&g->state,0);return 1;
}

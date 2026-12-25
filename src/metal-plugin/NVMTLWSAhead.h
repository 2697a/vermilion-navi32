// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "NVMTLWSShared.h"
// One trusted producer, one display lane per mapping. Logical transaction
// and ordinal exist before the encoder. Never transport process-local IDs.
#define N36_MAGIC UINT64_C(0x4e564d544c360001)
typedef struct {uint64_t frame,ordinal,next;} N36Key;
typedef struct {
    N35Page shared;
    uint64_t magic,bytes;
    _Atomic uint64_t state;
    uint64_t lastLease;uint32_t surface;
    N36Key key;
    N35Header h;
    N35Item items[N27_LIMIT];
} N36Lane;
enum {N36_EMPTY,N36_BUILDING,N36_READY,N36_READING};
static inline int n36_init(N36Lane *p,uint64_t session,const N27Version *v,size_t n){
    if(!p||p->magic||!atomic_is_lock_free(&p->state)||!n35_init(&p->shared,session,v,n))return 0;
    atomic_init(&p->state,N36_EMPTY);
    p->lastLease=0;p->surface=0;p->bytes=sizeof *p;p->magic=N36_MAGIC;return 1;
}
static inline int n36_valid(N36Lane *p,uint64_t session){
    return p&&session&&p->magic==N36_MAGIC&&p->bytes==sizeof *p&&
        p->shared.magic==N35_MAGIC&&p->shared.session==session&&
        atomic_is_lock_free(&p->state);
}
static inline int n36_change(N36Lane *p,uint64_t from,uint64_t to){
    return atomic_compare_exchange_strong(&p->state,&from,to);
}
// Only the producer can revoke a not-yet-claimed frame. A late or
// concurrent producer cannot reclaim a reader's storage. Single producer.
static inline int n36_revoke(N36Lane *p,uint64_t session,N36Key k){
    if(!n36_valid(p,session)||!n36_change(p,N36_READY,N36_BUILDING))return 0;
    int ok=k.frame==p->key.frame&&k.ordinal==p->key.ordinal&&k.next==p->key.next;
    atomic_store(&p->state,ok?N36_EMPTY:N36_READY);return ok;
}

/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "NVMTLWSReuse.h"
#include "nvmtl_vk.h"
enum { WSClasses=32, WSIdleSlots=16, WSIdleMS=1500, WSStableMS=80, WSChurnMS=1000 };
#define WSMaxBytes (352ull << 20)
#define WSMaxSingleBytes (32ull << 20)
typedef struct { WSShape shape; uint64_t options; uint32_t storage; } WSKey;
enum { WSRecentCount=6 };
typedef struct { uint64_t when,cb; unsigned repeat; } WSRecent;
typedef struct {
    WSKey key;
    uint64_t last,warm,bytes,shortUntil,retryAt,shortAt;
    unsigned shorts,failures;
    uint64_t probeAt,allocateAt;
    WSRecent recent[WSRecentCount];
    unsigned nextRecent;
} WSClass;
typedef struct { WSClass entries[WSClasses]; } WSPolicy;
enum { WSCold,WSAllow,WSLarge,WSShort,WSBackoff };
static inline int ws_same_key(WSKey a, WSKey b) {
    return a.options==b.options && a.storage==b.storage && a.shape.w==b.shape.w &&
        a.shape.h==b.shape.h && a.shape.row==b.shape.row && a.shape.format==b.shape.format &&
        a.shape.usage==b.shape.usage;
}
static inline uint64_t ws_charge(uint64_t n) {
    return n>WSMaxBytes ? UINT64_MAX : (n+65535ull)&~65535ull;
}
static inline int ws_fits(uint64_t bytes) {return bytes && ws_charge(bytes)<=WSMaxSingleBytes;}
static inline int ws_room(uint64_t outstanding,uint64_t bytes) {
    return ws_fits(bytes) && outstanding<=WSMaxBytes-ws_charge(bytes);
}
static inline WSClass *ws_class(WSPolicy *p,WSKey k,uint64_t now) {
    WSClass *old=p->entries;
    for (unsigned i=0;i<WSClasses;i++) {
        WSClass *v=p->entries+i;
        if (v->key.shape.w && ws_same_key(v->key,k)) {v->last=now;return v;}
        if (!v->key.shape.w || v->last<old->last) old=v;
    }
    *old=(WSClass){.key=k,.last=now};return old;
}
static inline int ws_mature(const WSTrace *tr,uint64_t now) {
    return tr->token && tr->reads>=WSReuseReads && now>=tr->first &&
           now-tr->first>=WSStableMS && now-tr->first<=WSReuseSpanMS;
}
static inline int ws_admit(const WSClass *v,uint64_t now,int stale) {
    if (now<v->retryAt) return WSBackoff;
    if (now<v->shortUntil) return WSShort;
    if (stale || !v->warm || now<v->warm || now-v->warm>WSHistoryMS || !v->bytes) return WSCold;
    return ws_fits(v->bytes) ? WSAllow : WSLarge;
}
static inline void ws_short(WSClass *v,uint64_t now) {
    if (now<v->shortUntil) return;
    if (now<v->shortAt || now-v->shortAt>WSChurnMS) v->shorts=0;
    v->shortAt=now;
    if (++v->shorts>=3) {v->shortUntil=now+WSChurnMS;v->shorts=0;v->warm=0;}
}
static inline void ws_result(WSClass *v,uint64_t now,int ok) {
    if (ok) {v->failures=0;v->retryAt=0;return;}
    if (v->failures<5) ++v->failures;
    if (v->failures>=2) v->retryAt=now+(500u<<(v->failures-2));
}
// The cache owns complete images. Move ownership only under wsHistoryLock.
// Cleaning slots are never handed out or destroyed by the expiry task.
enum { WSEmpty,WSCleaning,WSReady,WSDiscard };
typedef struct { WSKey key; uint64_t born,queuedNS; unsigned state; nvk_image image; } WSIdle;
typedef struct { WSIdle slot[WSIdleSlots]; } WSCache;
static inline int ws_matches_image(WSKey k,const nvk_image *im) {
    return im->img && im->view && im->mem && !im->placed && !im->sysmem && !im->up_token &&
        ws_fits(im->alloc) && im->w==k.shape.w && im->h==k.shape.h && im->fmt==k.shape.format &&
        im->bpp==4 && im->mtl_type==2 && im->mips==1 && im->layers==1 &&
        im->samples<=1 && im->storage==k.storage;
}
static inline int ws_park(WSCache *c,WSKey k,nvk_image *src,uint64_t now,int owner) {
    if (!owner || !ws_matches_image(k,src)) return -1;
    for (int i=0;i<WSIdleSlots;i++) if (!c->slot[i].state) {
        c->slot[i]=(WSIdle){.key=k,.born=now,.state=WSCleaning,.image=*src};
        *src=(nvk_image){0};return i;
    }
    return -1;
}
static inline int ws_stale(const WSIdle *s,uint64_t now) {
    return now<s->born || now-s->born>=WSIdleMS;
}
static inline void ws_remove(WSIdle *s,nvk_image *out) {
    *out=s->image;*s=(WSIdle){0};
}
static inline int ws_clean_done(WSCache *c,unsigned i,uint64_t now,int ok,nvk_image *evicted) {
    if (i>=WSIdleSlots) return 0;
    WSIdle *s=&c->slot[i];
    if (s->state==WSCleaning && ok && !ws_stale(s,now)) {s->state=WSReady;return 1;}
    if (s->state==WSCleaning || s->state==WSDiscard) ws_remove(s,evicted);
    return 0;
}
static inline int ws_eject(WSCache *c,unsigned i,uint64_t now,int owner,nvk_image *out) {
    if (i>=WSIdleSlots || out->img) return 0;
    WSIdle *s=&c->slot[i];
    if (owner && !ws_stale(s,now)) return 0;
    if (s->state==WSCleaning) s->state=WSDiscard;
    if (s->state!=WSReady) return 0;
    ws_remove(s,out);return 1;
}
static inline int ws_take(WSCache *c,WSKey k,uint64_t now,int owner,nvk_image *out) {
    if (!owner || out->img) return 0;
    for (unsigned i=0;i<WSIdleSlots;i++) {
        WSIdle *s=&c->slot[i];
        if (s->state==WSReady && !ws_stale(s,now) && ws_same_key(k,s->key) &&
            ws_matches_image(k,&s->image)) {ws_remove(s,out);return 1;}
    }
    return 0;
}

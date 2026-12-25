// SPDX-License-Identifier: MIT
#ifndef NVMTL_WS_REUSE_H
#define NVMTL_WS_REUSE_H
#include <stdint.h>

// This table owns neither IOSurfaces nor Metal objects. Each backing has a
// fresh generation. Recycled pointers, surface IDs and slots cannot warm it.
enum { WSHistorySize=64, WSReuseReads=4, WSReuseSpanMS=1000, WSHistoryMS=3000 };
typedef struct { uint32_t w,h,row,format,usage; } WSShape;
typedef struct {
    WSShape shape;
    uint64_t token,first,hot,lastCB;
    uint32_t seed,reads;
} WSTrace;
typedef struct { uint64_t next; WSTrace entries[WSHistorySize]; } WSHistory;
static inline int ws_geometry(WSShape s) {
    return s.w>=256 && s.h>=256 && s.w<=8192 && s.h<=8192 &&
        s.w*s.h>=1000000 && s.w*s.h<=8388608 && s.row>=s.w*4 &&
        s.row<=s.w*4+255 && s.row%32==0 && s.row%256!=0;
}
static inline int ws_predict(const WSHistory *db, WSShape s, uint64_t now) {
    for (unsigned i=0;i<WSHistorySize;i++) {
        const WSTrace *p=&db->entries[i];
        if (p->hot && now>=p->hot && now-p->hot<=WSHistoryMS &&
            s.w==p->shape.w && s.h==p->shape.h && s.row==p->shape.row &&
            s.format==p->shape.format && s.usage==p->shape.usage) return 1;
    }
    return 0;
}
static inline uint64_t ws_track(WSHistory *db, WSShape s) {
    uint64_t t=++db->next;
    db->entries[t%WSHistorySize]=(WSTrace){.shape=s,.token=t};
    return t;
}
// Global CB numbers increase at the first relevant draw. Out-of-order
// encodings can undercount but never recount the same CB for this backing.
static inline int ws_note(WSHistory *db,uint64_t t,uint32_t seed,uint64_t cb,uint64_t now) {
    WSTrace *p=&db->entries[t%WSHistorySize];
    if (!t || t!=p->token || cb<=p->lastCB) return 0;
    p->lastCB=cb;
    if (!p->reads || seed!=p->seed || now<p->first || now-p->first>WSReuseSpanMS) {
        p->first=now; p->seed=seed; p->reads=0;
    }
    if (++p->reads>=WSReuseReads) p->hot=now;
    return p->reads==WSReuseReads;
}
#endif

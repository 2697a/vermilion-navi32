/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "NVMTLWSCache.h"

enum { WSRebuild=WSBackoff+1, WSProbe, WSRecentMS=400, WSProbeMS=500, WSRepeatMS=8 };
static inline int ws_selected(int reason) {
    return reason==WSAllow || reason==WSRebuild || reason==WSProbe;
}
// ws_note de-duplicates CBs and restarts reads on a seed change.
static inline int ws_repeat(const WSTrace *tr,uint64_t now) {
    return tr->token && tr->reads>=2 && now>=tr->first &&
        now-tr->first>=WSRepeatMS && now-tr->first<=WSReuseSpanMS;
}
// Each retired generation can contribute at most one observation. A set
// released together from one CB cannot manufacture a sequence of rebuilds.
static inline void ws_observe(WSClass *v,uint64_t now,uint64_t lifetime,uint64_t cb,
                              int drawn,int repeated,int mature) {
    if (mature) {
        v->shorts=0;
        // Do not extend stale evidence at destruction of a long-lived object.
        if (lifetime<=WSReuseSpanMS) {v->warm=now; v->shortUntil=0;}
        return;
    }
    if (lifetime>=WSIdleMS) return;
    if (repeated) v->shorts=0;
    else ws_short(v,now);
    if (!drawn || !cb) cb=0;
    if (cb) for (unsigned j=0;j<WSRecentCount;j++)
        if (v->recent[j].cb==cb) {
            // Duplicated positive evidence counts once. Each distinct weak
            // generation still occupies a position in the negative streak.
            if (repeated) return;
            cb=0;
            break;
        }
    v->recent[v->nextRecent++%WSRecentCount]=(WSRecent){now,cb,cb && repeated};
}
static inline int ws_choose(const WSClass *v,uint64_t now,int stale) {
    int base=ws_admit(v,now,stale);
    if (base==WSBackoff || base==WSAllow || base==WSLarge || !v->bytes) return base;
    unsigned count=0,multi=0,recentMulti=0;
    uint64_t first=now,last=0;
    for (unsigned j=0;j<WSRecentCount;j++) {
        const WSRecent *e=&v->recent[(v->nextRecent+WSRecentCount-1-j)%WSRecentCount];
        if (!e->cb || now<e->when || now-e->when>WSRecentMS) continue;
        if (e->when<first) first=e->when;
        if (e->when>last) last=e->when;
        count++;multi+=e->repeat;
        if (j<3) recentMulti+=e->repeat;
    }
    // Stale batches, single-use churn and a run of three weak generations
    // cannot re-open the fast path. Size and failure gates are unconditional.
    if (!recentMulti || !count || now-last>160 || last-first<24) return base;
    if (!ws_fits(v->bytes)) return WSLarge;
    if (multi>=3 && recentMulti>=2) return WSRebuild;
    if (count>=4 && multi>=2 && now>=v->probeAt) return WSProbe;
    return base;
}

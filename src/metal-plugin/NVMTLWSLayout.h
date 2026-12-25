// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "NVMTLWSLease.h"
// Private reference producer: integral flat quads, one texture, no other
// operations. The owner supplies its fixed replace and source-over pipelines
// and owns both arrays until return. No pipeline inference from Metal state.
typedef struct {
 N29Display display;
 N27Target target;
 uint64_t replace,over;
} N30Scene;
typedef struct {
 uint64_t layer,geometry;
 N27Version source;
 N27Rect local;
 int tx,ty,scale;
 unsigned effects,blend;
} N30Layout;
typedef struct {
 uint64_t layer,geometry,pipeline,serial;
 N27Version bound;
 N27Rect sc;
 int32_t x[4],y[4]; // actual TL TR BR BL in integral destination pixels
 unsigned slot,route;
} N30Quad;
typedef struct {N27Layer l[N27_LIMIT];N27Draw d[N27_LIMIT];} N30Snapshot;
static inline int n30_freeze(N30Scene s,const N30Layout *l,size_t n,
 const N30Quad *cmd,size_t m,N30Snapshot *out){
 if(!out||!l||!cmd||!n||n>N27_LIMIT||m!=n||s.target.count!=n||
    !s.replace||!s.over||s.over==s.replace||!s.target.w||!s.target.h||
    s.target.w>N27_EDGE||s.target.h>N27_EDGE||
    s.display.root!=s.target.target||s.display.surface!=s.target.surface||
    s.display.w!=s.target.w||s.display.h!=s.target.h||
    s.display.acquire!=s.target.lease||s.display.generation!=s.target.epoch)return 0;
 for(unsigned i=0;i<n;i++){
    N30Layout p=l[i];N30Quad q=cmd[i];
    if(p.effects||p.blend>1||q.slot>=32||q.x[0]!=q.x[3]||q.x[1]!=q.x[2]||
       q.y[0]!=q.y[1]||q.y[2]!=q.y[3]||q.x[0]>=q.x[1]||q.y[0]>=q.y[2])return 0;
    // Check every edge before clipping. A scissor can hide a geometry mismatch.
    if((p.scale!=1&&p.scale!=2)||
       (int64_t)p.local.l*p.scale+p.tx!=q.x[0]||(int64_t)p.local.r*p.scale+p.tx!=q.x[1]||
       (int64_t)p.local.t*p.scale+p.ty!=q.y[0]||(int64_t)p.local.b*p.scale+p.ty!=q.y[2])return 0;
    N27Rect actual={q.x[0],q.y[0],q.x[1],q.y[2]};
    if(actual.l<q.sc.l)actual.l=q.sc.l;
    if(actual.t<q.sc.t)actual.t=q.sc.t;
    if(actual.r>q.sc.r)actual.r=q.sc.r;
    if(actual.b>q.sc.b)actual.b=q.sc.b;
    // Replace overwrites all four channels regardless of the sampled alpha.
    // A source-over draw is never treated as an occluder.
    out->l[i]=(N27Layer){p.layer,p.geometry,i+1,s.target.lease,p.blend?s.over:s.replace,
        p.source,p.local,p.tx,p.ty,p.scale,N27_REQUIRED,q.slot,!p.blend};
    out->d[i]=(N27Draw){q.serial,q.layer,q.geometry,q.pipeline,s.target.lease,
        q.bound,q.bound,q.sc,actual,1u<<q.slot,q.route,N27_REQUIRED,q.pipeline==s.replace};
    if(!n27_accept(&s.target,out->l+i,out->d+i,i))return 0;
 }
 return 1;
}

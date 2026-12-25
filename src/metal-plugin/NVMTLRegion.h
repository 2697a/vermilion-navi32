/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint32_t x,y,w,h; } NVLRect;
typedef struct { NVLRect bounds; } NVLPlan;
enum { NVL_W=256, NVL_H=128, NVL_MAX=24 };
static int nvl_clip(NVLRect a,NVLRect b,NVLRect *out) {
    uint32_t x=a.x>b.x?a.x:b.x,y=a.y>b.y?a.y:b.y;
    uint64_t r=(uint64_t)a.x+a.w, t=(uint64_t)b.x+b.w;
    uint64_t d=(uint64_t)a.y+a.h, e=(uint64_t)b.y+b.h;
    if(t<r) r=t;
    if(e<d) d=e;
    if(r<=x || d<=y) return 0;
    *out=(NVLRect){x,y,(uint32_t)(r-x),(uint32_t)(d-y)};
    return 1;
}
static int nvl_plan(const NVLRect *a,unsigned n,uint32_t w,uint32_t h,NVLPlan *p) {
    if (!a || !p || n<2 || n>NVL_MAX || w>8192 || h>8192 || (uint64_t)w*h<3840ull*2160) return 0;
    uint32_t x=w,y=h,r=0,d=0;
    uint64_t area=0;
    for(unsigned k=0;k<n;k++) {
        NVLRect s=a[k];
        if(!s.w || !s.h || s.x>=w || s.y>=h || s.w>w-s.x || s.h>h-s.y) return 0;
        if(s.x<x)x=s.x;
        if(s.y<y)y=s.y;
        if(s.x+s.w>r)r=s.x+s.w;
        if(s.y+s.h>d)d=s.y+s.h;
        area+=(uint64_t)s.w*s.h;
    }
    uint64_t box=(uint64_t)(r-x)*(d-y);
    if(box<2000000 || area*2<box*3) return 0;
    // Bound emitted draws, accounting for small clips inside a large pass.
    unsigned draws=0;
    for(unsigned k=0;k<n;k++) {
        uint32_t u=a[k].x-x, v=a[k].y-y;
        draws+=((u+a[k].w-1)/NVL_W-u/NVL_W+1)*((v+a[k].h-1)/NVL_H-v/NVL_H+1);
        if(draws>2200)return 0;
    }
    p->bounds=(NVLRect){x,y,r-x,d-y};
    return 1;
}

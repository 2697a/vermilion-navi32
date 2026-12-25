// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include <stdint.h>
typedef struct { uint32_t x,y,w,h; } nx_rect;
enum { NX_CAP=24, NX_PROBES=4, NX_PIECES=24 };
typedef struct { nx_rect r[NX_CAP]; unsigned n; } nx_region;
typedef struct { nx_rect r; uint64_t version,samples,token; uint32_t sid,query; } nx_probe;
typedef struct { nx_rect r; unsigned probe; } nx_piece;
typedef struct { nx_piece pieces[NX_PIECES]; unsigned n,count; } nx_plan;
static inline uint32_t nx_min(uint32_t x,uint32_t y){return x<y?x:y;}
static inline uint32_t nx_max(uint32_t x,uint32_t y){return x>y?x:y;}
static inline int nx_valid(nx_rect a){
    return a.x<3840 && a.y<2160 && a.w && a.w<=3840-a.x && a.h && a.h<=2160-a.y;
}
static inline int nx_contains(nx_rect a,nx_rect b){
    return nx_valid(a) && nx_valid(b) && a.x<=b.x && a.y<=b.y &&
           a.x+a.w>=b.x+b.w && a.y+a.h>=b.y+b.h;
}
static inline nx_rect nx_union(nx_rect a,nx_rect b){
    if(!a.w)return b;
    if(!b.w)return a;
    uint32_t x=nx_min(a.x,b.x),y=nx_min(a.y,b.y);
    return (nx_rect){x,y,nx_max(a.x+a.w,b.x+b.w)-x,nx_max(a.y+a.h,b.y+b.h)-y};
}
static inline nx_rect nx_inter(nx_rect a,nx_rect b){
    uint32_t x=nx_max(a.x,b.x),y=nx_max(a.y,b.y);
    uint32_t r=nx_min(a.x+a.w,b.x+b.w),t=nx_min(a.y+a.h,b.y+b.h);
    return r>x && t>y?(nx_rect){x,y,r-x,t-y}:(nx_rect){0};
}
// At most four non-overlapping pieces. No allocation in submit or callback.
static inline unsigned nx_diff(nx_rect a,nx_rect b,nx_rect out[4]){
    nx_rect s=nx_inter(a,b);
    if(!s.w){out[0]=a;return 1;}
    unsigned n=0;
    uint32_t r=s.x+s.w,t=s.y+s.h;
    if(s.y>a.y)out[n++]=(nx_rect){a.x,a.y,a.w,s.y-a.y};
    if(t<a.y+a.h)out[n++]=(nx_rect){a.x,t,a.w,a.y+a.h-t};
    if(s.x>a.x)out[n++]=(nx_rect){a.x,s.y,s.x-a.x,s.h};
    if(r<a.x+a.w)out[n++]=(nx_rect){r,s.y,a.x+a.w-r,s.h};
    return n;
}
static inline int nx_push(nx_region *v,nx_rect r){
    for(unsigned i=0;i<v->n;i++){
        nx_rect p=v->r[i],u=nx_union(p,r);
        if(u.w*u.h==r.w*r.h+p.w*p.h && !nx_inter(p,r).w){v->r[i]=u;return 1;}
    }
    if(v->n==NX_CAP)return 0;
    v->r[v->n++]=r;return 1;
}
static inline int nx_sub(nx_region *v,nx_rect r){
    nx_region t={0};
    for(unsigned i=0;i<v->n;i++){
        nx_rect a[4]; unsigned n=nx_diff(v->r[i],r,a);
        for(unsigned k=0;k<n;k++)if(!nx_push(&t,a[k]))return 0;
    }
    *v=t;return 1;
}
static inline nx_rect nx_bounds(const nx_region *v){
    nx_rect r={0};
    for(unsigned i=0;i<v->n;i++)r=nx_union(r,v->r[i]);
    return r;
}
// Partition the original scissor exactly once. Probe up to two strips,
// splitting each into halves to retain partial progress on large edges.
static inline nx_plan nx_partition(const nx_region *debt,nx_rect clip){
    nx_plan plan={0};
    nx_region rest={.r={clip},.n=1};
    for(unsigned i=0;i<debt->n && i<2;i++){
        nx_rect a=nx_inter(clip,debt->r[i]);
        if(!a.w || !nx_sub(&rest,a))continue;
        nx_rect b=a;
        if(a.h>=a.w && a.h>=64){a.h/=2;b.y+=a.h;b.h-=a.h;}
        else if(a.w>=64){a.w/=2;b.x+=a.w;b.w-=a.w;}
        else b.w=0;
        plan.pieces[plan.n++]=(nx_piece){a,++plan.count};
        if(b.w)plan.pieces[plan.n++]=(nx_piece){b,++plan.count};
    }
    if(!plan.count || rest.n+plan.n>NX_PIECES)return (nx_plan){0};
    for(unsigned i=0;i<rest.n;i++)plan.pieces[plan.n++]=(nx_piece){rest.r[i],0};
    return plan;
}

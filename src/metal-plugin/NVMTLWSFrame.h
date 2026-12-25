// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// In-process, value-only records. No pointers, surface mappings or GPU calls.
// Only a producer controlling immutable geometry and all inputs can certify
// the lifetime through GPU completion. An imported surface stamp alone cannot.
#pragma once
#include <stdint.h>
#include <string.h>
enum { N27_LIMIT=1024,N27_EDGE=4096,N27_TILE=8,N27_WORDS=8,N27_DIRECT=1,N27_EMBEDDED=2 };
typedef struct {int32_t l,t,r,b;} N27Rect;
typedef struct {uint64_t backing,owner,seq;uint32_t seed,gen,ready,surface;} N27Version;
typedef struct {uint64_t batch,pass,target,epoch,lease;uint32_t w,h,count,surface;} N27Target;
enum { N27_FLAT=1u,N27_PURE=2u,N27_COLOR=4u,N27_NO_FEEDBACK=8u,N27_NO_QUERIES=16u,
       N27_NO_MASK=32u,N27_SINGLE_SAMPLE=64u,N27_IMMUTABLE=128u,N27_FULL_WRITE=256u,
       N27_NO_DISCARD=512u,N27_KNOWN_READS=1024u,N27_NO_BARRIER=2048u,
       N27_SINGLE_TARGET=4096u,N27_NO_DEPTH_STENCIL=8192u,N27_KNOWN_BLEND=16384u,
       N27_EXACT_GEOMETRY=32768u,N27_REQUIRED=65535u };
typedef struct {
 uint64_t layer,geometry,serial,lease,pipeline;
 N27Version source;
 N27Rect box;
 int32_t tx,ty,scale; // translation is already in destination pixels
 uint32_t flags,slot,opaque;
} N27Layer;
typedef struct {
 uint64_t serial,layer,geometry,pipeline,lease;
 N27Version bound,source; // recorded at bind and independently at draw
 N27Rect sc,actual; // sc is only a bound. actual needs separate proof.
 uint32_t readMask,route,flags,opaque;
} N27Draw;
typedef struct {union { uint64_t map[512][8]; uint16_t seen[3][2*N27_LIMIT]; };N27Rect visible[N27_LIMIT];uint8_t hidden[N27_LIMIT];} N27Work;
static inline int n27_equal(N27Rect a,N27Rect b){
 return a.l==b.l&&a.r==b.r&&a.t==b.t&&a.b==b.b;
}
static inline int n27_match(N27Version a,N27Version b){
 return a.ready==1&&b.ready==1&&a.backing&&a.owner&&a.seq&&a.surface&&
    a.backing==b.backing&&a.owner==b.owner&&a.seq==b.seq&&a.seed==b.seed&&
    a.gen==b.gen&&a.surface==b.surface;
}
static inline int n27_clip(uint32_t w,uint32_t h,const uint32_t *s,N27Rect *out){
 if(!out||!w||!h||w>N27_EDGE||h>N27_EDGE)return 0;
 if(!s){*out=(N27Rect){0,0,(int)w,(int)h};return 1;}
 if(s[0]>=w||s[1]>=h||!s[2]||!s[3]||s[2]>w-s[0]||s[3]>h-s[1])return 0;
 *out=(N27Rect){(int)s[0],(int)s[1],(int)(s[0]+s[2]),(int)(s[1]+s[3])};return 1;
}
static inline int n27_project(const N27Target *a,const N27Layer *p,N27Rect sc,N27Rect *o){
 if(sc.l<0||sc.t<0||sc.r>(int32_t)a->w||sc.b>(int32_t)a->h||sc.l>=sc.r||sc.t>=sc.b||
    (p->scale!=1&&p->scale!=2))return 0;
 int64_t l=(int64_t)p->box.l*p->scale+p->tx,t=(int64_t)p->box.t*p->scale+p->ty;
 int64_t r=(int64_t)p->box.r*p->scale+p->tx,b=(int64_t)p->box.b*p->scale+p->ty;
 if(l<sc.l)l=sc.l;
 if(r>sc.r)r=sc.r;
 if(t<sc.t)t=sc.t;
 if(b>sc.b)b=sc.b;
 if(l>=r||t>=b)return 0;
 *o=(N27Rect){(int)l,(int)t,(int)r,(int)b};return 1;
}
static inline int n27_accept(const N27Target*a,const N27Layer*l,const N27Draw*d,unsigned i){
 N27Rect box;
 return l->flags==N27_REQUIRED&&d->flags==N27_REQUIRED&&l->layer&&l->layer==d->layer&&
   l->geometry&&l->geometry==d->geometry&&l->serial==i+1&&d->serial==i+1&&
   a->lease==l->lease&&a->lease==d->lease&&l->pipeline&&l->pipeline==d->pipeline&&
   l->opaque<=1&&l->opaque==d->opaque&&l->slot<32&&d->readMask==(1u<<l->slot)&&
   (d->route==N27_DIRECT||d->route==N27_EMBEDDED)&&l->source.backing!=a->target&&l->source.surface!=a->surface&&
   n27_match(l->source,d->bound)&&n27_match(d->bound,d->source)&&
   n27_project(a,l,d->sc,&box)&&n27_equal(box,d->actual);
}
static inline uint64_t n27_range(int lo,int hi,int k){
 const int start=k*64;
 if(lo>=start+64||hi<=start||lo>=hi)return 0;
 int a=lo>start?lo-start:0,b=hi<start+64?hi-start:64;
 return (UINT64_MAX<<a)&(UINT64_MAX>>(64-b));
}
static inline uint64_t n27_key(const N27Layer *p,unsigned axis){
 return axis==0?p->source.backing:axis==1?p->source.surface:p->layer;
}
_Static_assert(N27_LIMIT==1024,"update 11-bit version index with capacity");
// Full pass preflight. One output scissor for each original command. No
// changes on failure, including a mismatch in the final draw. The producer
// and encoder snapshots must be immutable until the last command retires.
static inline int n27_preflight(const N27Target*a,const N27Target*b,const N27Layer*p,size_t np,
 const N27Draw*q,size_t nq,N27Work*work,size_t capacity){
 if(!a||!b||!p||!q||!work||!a->surface||a->surface!=b->surface||!a->batch||!a->pass||!a->target||!a->epoch||!a->lease||
    a->batch!=b->batch||a->pass!=b->pass||a->target!=b->target||a->epoch!=b->epoch||
    a->lease!=b->lease||a->w!=b->w||a->h!=b->h||a->count!=b->count||
    !a->w||!a->h||a->w>N27_EDGE||a->h>N27_EDGE||!a->count||a->count>N27_LIMIT||
    np!=a->count||nq!=np||capacity<np)return 0;
 // The same surface or backing cannot have two content versions during
 // one immutable lease. Reuse the tile scratch before generating any plan.
 memset(work->seen,0,sizeof work->seen);
 for(unsigned i=0;i<np;i++){
    if(!n27_accept(a,p+i,q+i,i))return 0;
    for(unsigned axis=0;axis<3;axis++){
       uint64_t key=n27_key(p+i,axis);
       unsigned k=(unsigned)((key*UINT64_C(11400714819323198485))>>53);
       while(work->seen[axis][k]){
          const N27Layer *prev=p+work->seen[axis][k]-1;
          if(n27_key(prev,axis)==key){
             if(axis==2 ? prev->geometry!=p[i].geometry : !n27_match(prev->source,p[i].source))return 0;
             break;
          }
          k=(k+1)%(2*N27_LIMIT);
       }
       work->seen[axis][k]=(uint16_t)(i+1);
    }
 }
 return 1;
}
// Merge only when the union is itself a solid rectangle. Never bridge
// a gap or infer a missing corner from the outer bounding box.
static inline N27Rect n31_cover(N27Rect a,N27Rect b){
 if(a.t==b.t&&a.b==b.b&&a.l<=b.r&&b.l<=a.r){
    if(a.l<b.l)b.l=a.l;
    if(a.r>b.r)b.r=a.r;
 }else if(a.l==b.l&&a.r==b.r&&a.t<=b.b&&b.t<=a.b){
    if(a.t<b.t)b.t=a.t;
    if(a.b>b.b)b.b=a.b;
 }
 return b;
}
static inline int n27_plan(const N27Target*a,const N27Target*b,const N27Layer*p,size_t np,
 const N27Draw*q,size_t nq,N27Work*work,N27Rect*out,size_t capacity){
 if(!out||!n27_preflight(a,b,p,np,q,nq,work,capacity))return 0;
 memset(work->map,0,((a->h+7)/8)*sizeof work->map[0]);
 // A single later exact opaque footprint is a full proof even on
 // non-aligned edges. If it contains this entire draw, the latter
 // contributes no additional covered tiles. Never combine partial tiles.
 N27Rect cover={0};
 for(unsigned i=a->count;i-->0;){
    N27Rect r=q[i].actual;work->hidden[i]=0;
    if(cover.l<=r.l&&cover.t<=r.t&&cover.r>=r.r&&cover.b>=r.b){
       work->hidden[i]=1;work->visible[i]=(N27Rect){r.l,r.t,r.l+1,r.t+1};
       continue;
    }
    N27Rect exact=cover;
    if(p[i].opaque)cover=n31_cover(cover,r);
    int left=r.l/8,right=(r.r+7)/8,top=r.t/8,bottom=(r.b+7)/8;
    int l=N27_EDGE,t=N27_EDGE,u=0,v=0;
    for(int k=left/64;k<=(right-1)/64;k++){
       uint64_t touched=n27_range(left,right,k),visible=0;
       uint64_t mark=p[i].opaque?n27_range((r.l+7)/8,r.r/8,k):0;
       for(int y=top;y<bottom;y++){
          uint64_t *row=&work->map[y][k];
          uint64_t bits=touched&~*row;
          if(bits){visible|=bits;if(y<t)t=y;if(y+1>v)v=y+1;}
          if(mark&&y>=(r.t+7)/8&&y<r.b/8)*row|=mark;
       }
       if(visible){
         int x=k*64+__builtin_ctzll(visible),end=k*64+64-__builtin_clzll(visible);
         if(x<l)l=x;
         if(end>u)u=end;
       }
    }
    if(!v){work->hidden[i]=1;r=(N27Rect){r.l,r.t,r.l+1,r.t+1};}
    else {
      if(l*8>r.l)r.l=l*8;
      if(t*8>r.t)r.t=t*8;
      if(u*8<r.r)r.r=u*8;
      if(v*8<r.b)r.b=v*8;
    }
    // A partial boundary tile can keep an entire occluded edge alive.
    // Only remove a strip if a solid later region spans its entire other
    // axis. Never round out a partial tile or bridge a gap.
    if(exact.t<=r.t&&exact.b>=r.b){
       if(exact.l<=r.l&&exact.r>r.l)r.l=exact.r<r.r?exact.r:r.r-1;
       else if(exact.r>=r.r&&exact.l<r.r)r.r=exact.l;
    }
    if(exact.l<=r.l&&exact.r>=r.r){
       if(exact.t<=r.t&&exact.b>r.t)r.t=exact.b<r.b?exact.b:r.b-1;
       else if(exact.b>=r.b&&exact.t<r.b)r.b=exact.t;
    }
    work->visible[i]=r;
 }
 memcpy(out,work->visible,a->count*sizeof *out);return 1;
}

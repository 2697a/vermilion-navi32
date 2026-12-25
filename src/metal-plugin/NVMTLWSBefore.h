// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Owner-only, before command zero. No IPC, driver lookup or frame history.
// One zero-initialized channel per retained target. The sole writer controls
// the source arrays through publish and pins the referenced inputs and target
// until cancel or confirmed retirement. Never feed borrowed surfaces to this.
#pragma once
#include "NVMTLWSFrame.h"
#include <stdatomic.h>
enum { N28_IDLE,N28_WRITING,N28_READY,N28_EXECUTING,N28_HELD };
typedef struct {
 N27Target dst;
 N27Draw draw[N27_LIMIT];  // Replay these values only. No caller pointers.
 N27Rect clip[N27_LIMIT];
 uint8_t hidden[N27_LIMIT];
} N28Batch;
typedef struct {
 _Atomic unsigned state;
 uint64_t last;
 N28Batch data;
} N28Channel;
// A one-pixel clip alone does not prove occlusion. Only the reverse
// coverage pass can grant this bit. Keep scissors inside the original
// scissor even when the quad and the reused pixel do not intersect.
static inline N27Rect n33_scissor(const N28Batch *b,unsigned i,N27Rect last){
 N27Rect sc=b->draw[i].sc,clip=b->clip[i];
 if(b->hidden[i]){
   if(last.r-last.l==1&&last.b-last.t==1&&last.l>=sc.l&&last.t>=sc.t&&
      last.r<=sc.r&&last.b<=sc.b)return last;
   return clip;
 }
 // For untouched quads the original geometry already constrains rasterization.
 return n27_equal(clip,b->draw[i].actual)?sc:clip;
}
static inline int n28_same(const N27Target *a,const N27Target *b){
 return a&&b&&a->batch==b->batch&&a->pass==b->pass&&a->target==b->target&&
 a->surface==b->surface&&a->epoch==b->epoch&&a->lease==b->lease&&
 a->w==b->w&&a->h==b->h&&a->count==b->count;
}
// All access to the shared payload requires exclusive ownership. In
// particular, two consumers cannot race cancellation or the next producer.
static inline int n28_take(N28Channel *c,unsigned state,unsigned next){
 return c&&atomic_compare_exchange_strong(&c->state,&state,next);
}
static inline int n28_publish(N28Channel*c,const N27Target*src,const N27Layer*l,size_t nl,
 const N27Target*dst,const N27Draw*d,size_t nd){
 if(!src||!dst||!l||!d||!nd||nd>N27_LIMIT||nd!=nl||!n28_take(c,N28_IDLE,N28_WRITING))return 0;
 int ok=0;
 if(src->lease>c->last && n28_same(src,dst)){
   c->data.dst=*dst;
   memcpy(c->data.draw,d,nd*sizeof *d);
   N27Work tmp;
   ok=n27_plan(src,&c->data.dst,l,nl,c->data.draw,nd,&tmp,c->data.clip,N27_LIMIT);
   if(ok){memcpy(c->data.hidden,tmp.hidden,nd);c->last=src->lease;}
 }
 atomic_store(&c->state,ok?N28_READY:N28_IDLE);
 return ok;
}
static inline int n28_transition(N28Channel*c,const N27Target*key,unsigned from,unsigned to){
 if(!key||!n28_take(c,from,N28_HELD))return 0;
 const int ok=n28_same(key,&c->data.dst);
 atomic_store(&c->state,ok?to:from);
 return ok;
}
// Called by the single issuer at the boundary before any drawing. Only
// that issuer can retire, after consuming the data and confirming completion.
static inline const N28Batch *n28_claim(N28Channel*c,const N27Target*key,uint64_t emitted){
 return !emitted&&n28_transition(c,key,N28_READY,N28_EXECUTING)?&c->data:NULL;
}
static inline int n28_cancel(N28Channel*c,const N27Target*key){
 return n28_transition(c,key,N28_READY,N28_IDLE);
}
static inline int n28_retire(N28Channel*c,const N27Target*key,int completed){
 return completed==1&&n28_transition(c,key,N28_EXECUTING,N28_IDLE);
}

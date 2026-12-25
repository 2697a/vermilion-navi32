// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// In-process retained producer only. All writers, including the display
// owner, must use this same book. No authority over foreign IOSurfaces.
#pragma once
#include "NVMTLWSBefore.h"
#include <pthread.h>
typedef struct {uint64_t screen,generation,root;uint32_t surface,w,h,format;uint64_t acquire;} N29Display;
typedef struct N29Read N29Read;
typedef struct {
 pthread_mutex_t lock;
 struct {N27Version v; unsigned readers,display;uint64_t writer;} src[N27_LIMIT];
 struct {N29Display id; N29Read *writer;int consumed;unsigned source;int reserved,finished;} dst[16];
 // One-based entries. Registered identities never change or disappear
 // during this owner's lifetime. Version publication leaves the key alone.
 uint16_t sourceIndex[2*N27_LIMIT];
 unsigned count,targets;uint64_t ticket;
} N29Book;
#define N29_BOOK_INIT {.lock=PTHREAD_MUTEX_INITIALIZER}
struct N29Read {
 N28Channel channel;
 const N28Batch *plan;
 N29Display display;
 unsigned refs[N27_LIMIT],n,index;
 N29Book *owner;
 int lost,discard;
};
static inline int n29_equal(N29Display a,N29Display b){
 return a.screen==b.screen&&a.generation==b.generation&&a.root==b.root&&a.surface==b.surface&&
 a.w==b.w&&a.h==b.h&&a.format==b.format&&a.acquire==b.acquire;
}
static inline unsigned n29_bucket(N29Book *b,uint32_t surface){
 _Static_assert(N27_LIMIT==1024,"adjust 11-bit index with source capacity");
 unsigned slot=(surface*2654435761u)>>21;
 while(b->sourceIndex[slot]&&b->src[b->sourceIndex[slot]-1].v.surface!=surface)
    slot=(slot+1)%(2*N27_LIMIT);
 return slot;
}
static inline int n29_add(N29Book*b,N27Version v){
 if(!b||!n27_match(v,v))return 0;
 pthread_mutex_lock(&b->lock);
 int ok=b->count<N27_LIMIT;
 for(unsigned i=0;ok&&i<b->count;i++)
    if(v.surface==b->src[i].v.surface||v.backing==b->src[i].v.backing)ok=0;
 for(unsigned i=0;ok&&i<b->targets;i++)
    if(v.surface==b->dst[i].id.surface||v.backing==b->dst[i].id.root)ok=0;
 if(ok){
    unsigned slot=n29_bucket(b,v.surface);
    b->src[b->count++].v=v;
    b->sourceIndex[slot]=(uint16_t)b->count;
 }
 pthread_mutex_unlock(&b->lock);
 return ok;
}
// All writes are copy-on-write replacements of an immutable value. Never
// edit the old backing in place before attempting this operation.
static inline int n29_update(N29Book*b,N27Version old,N27Version v){
 if(!b||!n27_match(v,v)||v.owner!=old.owner||v.backing!=old.backing||v.surface!=old.surface||v.seq<=old.seq)return 0;
 pthread_mutex_lock(&b->lock);
 int ok=0;
 for(unsigned i=0;i<b->count;i++)if(!b->src[i].display&&!b->src[i].writer&&!b->src[i].readers&&n27_match(b->src[i].v,old)){
   b->src[i].v=v;ok=1;break;
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
// A cooperating in-place writer must reserve before touching any bytes.
// Until it publishes a strictly newer ready version no reader can enter.
static inline uint64_t n29_write_begin(N29Book*b,N27Version old){
 if(!b)return 0;
 pthread_mutex_lock(&b->lock);uint64_t result=0;
 if(b->ticket!=UINT64_MAX)for(unsigned i=0;i<b->count;i++)
    if(!b->src[i].display&&!b->src[i].writer&&!b->src[i].readers&&n27_match(old,b->src[i].v)){
       result=b->src[i].writer=++b->ticket;break;
    }
 pthread_mutex_unlock(&b->lock);return result;
}
static inline int n29_write_end(N29Book*b,uint64_t ticket,N27Version v){
 if(!b||!ticket||!n27_match(v,v))return 0;
 pthread_mutex_lock(&b->lock);int ok=0;
 for(unsigned i=0;i<b->count;i++)if(b->src[i].writer==ticket){
    N27Version prev=b->src[i].v;
    if(prev.owner==v.owner&&prev.backing==v.backing&&prev.surface==v.surface&&v.seq>prev.seq){
       b->src[i].v=v;b->src[i].writer=0;ok=1;
    }
    break;
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
// Acquisitions are authoritative callbacks from the owner, never a
// largest-area heuristic. A changed identity needs a new generation.
static inline int n29_map(N29Book*b,N29Display d){
 if(!b||!d.screen||!d.generation||!d.root||!d.surface||!d.w||!d.h||!d.format||!d.acquire||
    d.w>N27_EDGE||d.h>N27_EDGE)return 0;
 pthread_mutex_lock(&b->lock);int ok=1;
 unsigned at=b->targets;
 for(unsigned i=0;i<b->count;i++)
    if(d.surface==b->src[i].v.surface||d.root==b->src[i].v.backing)ok=0;
 for(unsigned i=0;i<b->targets;i++){
    N29Display old=b->dst[i].id;
    if(d.root!=old.root&&d.surface!=old.surface)continue;
    if(at!=b->targets||b->dst[i].source||b->dst[i].writer||d.screen!=old.screen||d.acquire<=old.acquire||
       d.generation<old.generation)ok=0;
    old.acquire=d.acquire;
    if(d.generation==old.generation&&!n29_equal(old,d))ok=0;
    at=i;
 }
 if(at>=16)ok=0;
 if(ok){
    if(at==b->targets)b->targets++;
    b->dst[at].id=d;b->dst[at].consumed=0;
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
// A producer that owns both roles may reserve a previously readable
// surface *after* display release. No waits, retargeting, cross-owner
// publication, or identities inferred from dimensions. One-based links
// are permanent. Re-acquire requires a fresh token, even after cancellation.
static inline int n30_acquire(N29Book*b,N29Display d,N27Version old){
 if(!b||!d.screen||!d.generation||!d.acquire||!d.format||!d.w||!d.h||
    d.w>N27_EDGE||d.h>N27_EDGE||d.root!=old.backing||d.surface!=old.surface)return 0;
 pthread_mutex_lock(&b->lock);
 int ok=0;
 unsigned ref=b->sourceIndex[n29_bucket(b,d.surface)];
 if(!ref)goto done;
 unsigned i=ref-1;
 if(!n27_match(old,b->src[i].v)||b->src[i].readers||b->src[i].writer)goto done;
 unsigned slot=b->src[i].display,at;
 if(slot){
    at=slot-1;
    N29Display prev=b->dst[at].id;
    if(b->dst[at].reserved||b->dst[at].writer||d.acquire<=prev.acquire)goto done;
    prev.acquire=d.acquire;
    if(!n29_equal(prev,d))goto done;
 }else{
    if(b->targets>=16)goto done;
    // n29_add and n29_map ensure disjoint identities before pairing.
    at=b->targets++;
    b->src[i].display=at+1;b->dst[at].source=ref;
 }
 b->dst[at].id=d;b->dst[at].reserved=1;b->dst[at].consumed=b->dst[at].finished=0;
 ok=1;
done:
 pthread_mutex_unlock(&b->lock);return ok;
}
// GPU retirement and a newer producer stamp are separate requirements.
static inline int n30_publish(N29Book*b,N29Display d,N27Version old,N27Version v){
 if(!b||!n27_match(v,v)||v.owner!=old.owner||v.seq<=old.seq||
    v.backing!=old.backing||v.surface!=old.surface)return 0;
 pthread_mutex_lock(&b->lock);
 int ok=0;
 unsigned ref=b->sourceIndex[n29_bucket(b,d.surface)];
 if(ref && n27_match(b->src[ref-1].v,old)){
    unsigned slot=b->src[ref-1].display;
    if(slot){
       unsigned at=slot-1;
       if(n29_equal(b->dst[at].id,d)&&b->dst[at].reserved&&b->dst[at].finished&&
          !b->dst[at].writer&&b->dst[at].source==ref){
          b->src[ref-1].v=v;b->dst[at].reserved=0;ok=1;
       }
    }
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
static inline int n30_cancel(N29Book*b,N29Display d){
 if(!b)return 0;
 pthread_mutex_lock(&b->lock);int ok=0;
 for(unsigned k=0;k<b->targets;k++){
    if(b->dst[k].reserved&&!b->dst[k].consumed&&!b->dst[k].writer&&n29_equal(d,b->dst[k].id)){
       b->dst[k].reserved=0;b->dst[k].consumed=1;ok=1;break;
    }
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
// One retained issuer per zero-initialized N29Read. Never hold the book
// during geometry planning, GPU waits, release callbacks or allocation.
static inline int n29_start(N29Book*b,N29Read*r,N29Display id,const N27Target*a,const N27Layer*l,size_t nl,
 const N27Target*d,const N27Draw*q,size_t nq,uint64_t emitted){
 if(!b||!r||!a||!l||!q||!nq||nl!=nq||nq>N27_LIMIT||!n28_same(a,d)||a->count!=nl||
   emitted||id.root!=a->target||id.surface!=a->surface||id.generation!=a->epoch||
   id.w!=a->w||id.h!=a->h||id.acquire!=a->lease)return 0;
 pthread_mutex_lock(&b->lock);
 unsigned at=0;
 while(at<b->targets&&!n29_equal(id,b->dst[at].id))at++;
 if(at==b->targets||r->owner||r->lost||b->dst[at].writer||b->dst[at].consumed){
    pthread_mutex_unlock(&b->lock);return 0;
 }
 uint8_t seen[N27_LIMIT]={0};unsigned n=0,last=0;
 for(unsigned i=0;i<nl;i++){
    N27Version v=l[i].source;
    if(last>=b->count||!n27_match(v,b->src[last].v)){
       unsigned ref=b->sourceIndex[n29_bucket(b,v.surface)];
       if(!ref||!n27_match(v,b->src[ref-1].v)){pthread_mutex_unlock(&b->lock);return 0;}
       last=ref-1;
    }
    if(last==b->count||b->src[last].writer||
       (b->src[last].display&&b->dst[b->src[last].display-1].reserved)){pthread_mutex_unlock(&b->lock);return 0;}
    if(!seen[last]){seen[last]=1;r->refs[n++]=last;}
 }
 for(unsigned i=0;i<n;i++)b->src[r->refs[i]].readers++;
 r->n=n;r->index=at;r->owner=b;r->display=id;
 b->dst[at].writer=r;
 pthread_mutex_unlock(&b->lock);
 const N28Batch *plan=NULL;
 if(n28_publish(&r->channel,a,l,nl,d,q,nq))plan=n28_claim(&r->channel,d,0);
 pthread_mutex_lock(&b->lock);
 if(!plan){
    for(unsigned i=0;i<n;i++)b->src[r->refs[i]].readers--;
    b->dst[at].writer=NULL;r->owner=NULL;r->n=0;
 }else{r->plan=plan;b->dst[at].consumed=1;}
 pthread_mutex_unlock(&b->lock);
 return plan!=NULL;
}
// The completion owner must deliver the matching terminal receipt only
// after consuming the last planned draw. Unknown completion quarantines.
static inline int n30_retire(N29Book*b,N29Read*r,const N27Target*key,uint64_t batch,int status,int abandoned){
 if(!b||!r||!key||batch!=key->batch)return 0;
 pthread_mutex_lock(&b->lock);
 int ok=0;
 if(r->owner==b&&r->plan&&!r->lost&&b->dst[r->index].writer==r&&n28_same(key,&r->plan->dst)){
    if(status<0)r->lost=1;
    else if(status==1&&n28_retire(&r->channel,key,1)){
       for(unsigned i=0;i<r->n;i++)b->src[r->refs[i]].readers--;
       // Only a never-submitted encoding can restore the old readable version.
       if(b->dst[r->index].source){
          if(!abandoned)b->dst[r->index].finished=!r->discard;
          else b->dst[r->index].reserved=0;
       }
       b->dst[r->index].writer=NULL;r->owner=NULL;r->plan=NULL;r->n=0;ok=1;
    }
 }
 pthread_mutex_unlock(&b->lock);return ok;
}
static inline int n29_finish(N29Book*b,N29Read*r,const N27Target*key,uint64_t batch,int status){
 return n30_retire(b,r,key,batch,status,0);
}

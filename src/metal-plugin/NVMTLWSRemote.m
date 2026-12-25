// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Cooperative in-process receiver. Only descriptors from the producer's
// trusted coordinator are accepted by contract, never paths or IOSurface IDs.
#include <sys/stat.h>
#include "NVMTLWSAhead.h"
#include <sys/mman.h>
@interface NVMTLWSMapping : NSObject {
@public N35Page *page;uint64_t session;size_t length;
    NVMTLTexture *localRoot;N27Version local;void *image,*view;
}
@end
@implementation NVMTLWSMapping
- (void)dealloc {if(page)munmap(page,length);}
@end
static int n36_map(NVMTLWSOwner *o,int fd,uint64_t session,size_t length){
    struct stat info;
    if(!o||!o->issued||fd<0||!session||fstat(fd,&info)||!S_ISREG(info.st_mode)||
       info.st_size<(off_t)length)return 0;
    NVMTLWSMapping *m=[NVMTLWSMapping new];if(!m)return 0;
    void *base=mmap(NULL,length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(base==MAP_FAILED)return 0;
    m->page=base;m->session=session;m->length=length;
    if(length==sizeof(N36Lane)&&!n36_valid(base,session))return 0;
    N35Page *page=m->page;
    if(page->magic!=N35_MAGIC||page->session!=session||page->bytes!=sizeof *page||
       !page->count||page->count>N27_LIMIT||!atomic_is_lock_free(&page->gates[0].state))return 0;
    for(unsigned i=0;i<page->count;i++)
        if(!page->gates[i].surface||(i&&page->gates[i-1].surface>=page->gates[i].surface))return 0;
    // One-time setup precedes sharing the owner with encoders.
    @synchronized(o){
        if(o->domain||o->book.count||o->book.targets)return 0;
        o->domain=m;
    }
    return 1;
}

int n35_connect(NVMTLWSOwner *o,int fd,uint64_t session){
    return n36_map(o,fd,session,sizeof(N35Page));
}
int n36_connect(NVMTLWSOwner *o,int fd,uint64_t session){
    return n36_map(o,fd,session,sizeof(N36Lane));
}

@interface NVMTLWSRun : NSObject <NVMTLWSRetirement> {
@public
    NVMTLWSOwner *owner;
    N29Display display;
    N27Version prior;
    N35Gate *target,*inputs[N27_LIMIT];
    uint64_t ticket;
    unsigned n;
    BOOL retired,cancelled,published;
    uint64_t reserved,batch;N27Version landed;
    BOOL duplicate;
    NVMTLTexture *dst;void *image,*view;
}
@end
static int n36_prior(NVMTLWSRun *run,NVMTLCommandBuffer *cb);
@implementation NVMTLWSRun
- (BOOL)validBeforeSubmit:(NVMTLCommandBuffer *)cb {
    return !reserved||n36_prior(self,cb);
}
- (void)retireSharedInputs:(BOOL)abandoned {
    @synchronized(self){
        if(retired)return;
        while(n)n35_drop(inputs[--n]);
        cancelled=abandoned;
        if(abandoned&&ticket)n35_abort(target,ticket);
        retired=YES;
    }
}
@end

// Import a newer remotely published version only while the gate is held.
// Never change a pinned local version, backing identity or display role.
static int n35_import(N29Book *b,N27Version v){
    pthread_mutex_lock(&b->lock);
    unsigned ref=b->sourceIndex[n29_bucket(b,v.surface)];
    N27Version old=ref?b->src[ref-1].v:(N27Version){0};
    pthread_mutex_unlock(&b->lock);
    if(!ref)return n29_add(b,v);
    return n27_match(old,v)||n29_update(b,old,v);
}
static NVMTLWSList *n35_prepare(NVMTLWSRun *run,NVMTLRenderCommandEncoder *e,N30Scene scene,
 const N35Item *item,NSArray *states,NSArray *textures,NVMTLBuffer *index){
    NVMTLWSMapping *map=run->owner->domain;
    unsigned n=scene.target.count;
    NSMutableData *layouts=[NSMutableData dataWithLength:n*sizeof(N30Layout)];
    NSMutableData *commands=[NSMutableData dataWithLength:n*sizeof(N30Quad)];
    NSMutableData *shapes=[NSMutableData dataWithLength:n*sizeof(N31Triangles)];
    if(!layouts||!commands||!shapes)return nil;
    N30Layout *l=layouts.mutableBytes;
    N30Quad *q=commands.mutableBytes;
    N31Triangles *tri=shapes.mutableBytes;
    uint8_t held[N27_LIMIT]={0};
    N34Seen seen[16]={0};
    for(unsigned i=0;i<n;i++){
        l[i]=item[i].layout;q[i]=item[i].command;tri[i]=item[i].triangles;
        N27Version wire=l[i].source;
        if(!n35_same(wire,q[i].bound)||q[i].pipeline||q[i].route!=N27_DIRECT||
           ![states[i] isKindOfClass:NVMTLRenderPipelineState.class]||
           ![textures[i] isKindOfClass:NVMTLTexture.class])return nil;
        N35Gate *g=n35_find(map->page,map->session,wire.surface);
        if(!g||g==run->target)return nil;
        size_t at=g-map->page->gates;
        if(!held[at]){
            if(!n35_read(g,wire))return nil;
            run->inputs[run->n++]=g;held[at]=1;
        }else if(!n35_same(g->version,wire))return nil;
        NVMTLTexture *r=textures[i];
        if(r->_parent)return nil;
        wire.backing=nvmtl_global_trace_id(r);
        int check=n34_verify(seen,e->_cb,r,wire);
        if(!check||(check==1&&!n35_import(&run->owner->book,wire)))return nil;
        l[i].source=q[i].bound=wire;
        q[i].pipeline=nvmtl_global_trace_id(states[i]);
    }
    NVMTLWSList *w=[NVMTLWSList new];if(!w)return nil;
    w->state=N32Sealing;w->encoder=e;w->scene=scene;w->owner=run->owner;w->index=index;
    if(!n33_freeze(w,layouts,commands,shapes,states,textures))return nil;
    w->state=N32Ready;return w;
}

NVMTLWSRun *n35_deliver(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N30Scene scene,
 NSData *message,NSArray *states,NSArray *textures,NVMTLBuffer *index){
    N27Target key;
    unsigned n=scene.target.count;
    if(!o||!o->issued||!o->domain||!n||n>N27_LIMIT||!n33_target(e,&key)||
       (index&&![index isKindOfClass:NVMTLBuffer.class])||
       message.length!=sizeof(N35Header)+n*sizeof(N35Item))return nil;
    NSData *bytes=[message copy];states=[states copy];textures=[textures copy];
    if(!bytes||bytes.length!=sizeof(N35Header)+n*sizeof(N35Item)||
       states.count!=n||textures.count!=n)return nil;
    N35Header h;memcpy(&h,bytes.bytes,sizeof h);
    N29Display d=scene.display;
    NVMTLWSMapping *map=o->domain;
    key.lease=d.acquire;key.epoch=d.generation;key.count=n;
    if(map->length!=sizeof(N35Page)||!n28_same(&key,&scene.target)||!n35_stamp(h.prior)||h.magic!=N35_MAGIC||
       h.session!=map->session||h.count!=n||h.batch!=key.batch||h.pass!=key.pass||
       h.screen!=d.screen||h.generation!=d.generation||h.acquire!=d.acquire||
       h.prior.surface!=d.surface||d.surface!=key.surface||d.root!=key.target||
       h.width!=d.w||h.height!=d.h||d.w!=key.w||d.h!=key.h||h.format!=d.format||
       d.format!=((NVMTLWSJournal *)e->_n27)->format)return nil;
    NVMTLWSRun *run=[NVMTLWSRun new];if(!run)return nil;
    run->owner=o;run->display=d;
    run->target=n35_find(map->page,h.session,d.surface);
    run->ticket=n35_write(run->target,h.prior);
    if(!run->ticket)return nil;
    if(!n34_resolve(e->_cb,e->_target,h.prior,&run->prior)||
       !n35_import(&o->book,run->prior)||!n30_acquire(&o->book,d,run->prior)){
        [run retireSharedInputs:YES];return nil;
    }
    const void *payload=(const uint8_t *)bytes.bytes+sizeof h;
    NVMTLWSList *w=NULL;
    if(!((uintptr_t)payload%_Alignof(N35Item)))
        w=n35_prepare(run,e,scene,payload,states,textures,index);
    if(!w){
        n30_cancel(&o->book,d);[run retireSharedInputs:YES];return nil;
    }
    NVMTLWSReceipt *pin=e->_cb->_readReceipts.lastObject;
    if(!pin||pin->seal!=w->seal){[run retireSharedInputs:YES];return nil;}
    pin->sharedRun=run;
    // On a prefix failure the owner MUST abandon the buffer. Its receipt
    // retains all gates even after this call returns nil.
    return n32_execute(w)?run:nil;
}

int n35_publish(NVMTLWSRun *run,NVMTLCommandBuffer *fresh,NVMTLTexture *dst,N27Version next){
    if(!run||run->reserved||!fresh||fresh->_committed||!dst||dst->_parent)return 0;
    @synchronized(run){
        if(!run->retired||run->cancelled||run->published||
           !n27_match(next,n27_observe(fresh,dst))||
           !n30_publish(&run->owner->book,run->display,run->prior,next))return 0;
        next.backing=0;
        if(!n35_finish(run->target,run->ticket,next))return 0;
        run->published=YES;return 1;
    }
}

#include "NVMTLWSAhead.m"

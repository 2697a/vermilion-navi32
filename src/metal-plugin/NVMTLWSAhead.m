// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One serial, cooperative display per lane. Only imported, verified normal
// surfaces can bootstrap it. A local display serial is never a foreign tag.
static int n36_locked(NVMTLWSRun *r){
    return r->ticket&&atomic_load(&r->target->state)==(N35_WRITER|r->ticket);
}
static int n36_sample(NVMTLWSRun *r,N27Version *v){
    NVMTLTexture *t=r->dst;
    if(!t||!t->_surf||t->_parent||t->_drawable||t->_plane||t->_aliased||t->_hasSwz||
       t->_tbView||t->_baseLevel||t->_baseSlice||t->_i.img!=r->image||t->_i.view!=r->view||
       t->_i.w!=r->display.w||t->_i.h!=r->display.h||nvmtl_global_trace_id(t)!=r->display.root||
       IOSurfaceGetID(t->_surf)!=r->display.surface||IOSurfaceGetWidth(t->_surf)!=r->display.w||
       IOSurfaceGetHeight(t->_surf)!=r->display.h||IOSurfaceGetPixelFormat(t->_surf)!=r->display.format||
       IOSurfaceGetPlaneCount(t->_surf)>1)return 0;
    @synchronized(nvmtl_surface_sync(t)){
        if(!t->_surfSynced||t->_surfRecording||t->_ctOwner||t->_hostOn||t->_vramOn||
           t->_scanOn||t->_drawTiled||t->_scanTiled)return 0;
        v->seed=t->_surfSeed;v->gen=t->_surfGen;
        if(v->seed!=IOSurfaceGetSeed(t->_surf)||v->gen!=nvmtl_vram_gen(t->_surf,0))return 0;
    }
    return 1;
}
static int n36_prior(NVMTLWSRun *r,NVMTLCommandBuffer *cb){
    if(!cb||[cb->_surfOverwrites containsObject:r->dst]||nvmtl_global_trace_id(cb)!=r->batch||!n36_locked(r)||
       nvmtl_surface_pending_write(cb,r->dst))return 0;
    NVMTLWSMapping *m=r->owner->domain;
    N27Version check=r->prior;
    if(!n36_sample(r,&check)||!n27_match(check,r->prior))return 0;
    // Only the initial acquisition uses a foreign ready stamp. After the
    // first local write, require this exact root's last confirmed receipt.
    if(!m->localRoot)return n27_match(check,n27_observe(cb,r->dst));
    return m->localRoot==r->dst&&m->image==r->image&&m->view==r->view&&n27_match(m->local,check);
}
// Called only on successful synchronous surface-out of the owning batch.
// A scheduled notification, deferred remark or changed seed alone cannot bless it.
static inline __attribute__((unused)) void n36_landed(NVMTLCommandBuffer *cb,NVMTLTexture *dst){
    if(!cb||!cb->_committed||!dst)return;
    for(NVMTLWSReceipt *pin in cb->_readReceipts){
        NVMTLWSRun *r=(NVMTLWSRun *)pin->sharedRun;
        if(!r||!r->reserved||r->dst!=dst||r->batch!=nvmtl_global_trace_id(cb))continue;
        @synchronized(r){
            if(r->retired||r->landed.ready||!pin->seal->accepted||!n36_locked(r)){
                r->duplicate=YES;continue;
            }
            N27Version v=r->prior;
            if(!n36_sample(r,&v)||v.seed==r->prior.seed){r->duplicate=YES;continue;}
            v.seq=r->reserved;r->landed=v;
        }
    }
}
int n36_publish(NVMTLWSRun *r,NVMTLCommandBuffer *fresh,NVMTLTexture *dst,N27Version *published){
    if(!r||!r->reserved||!fresh||fresh->_committed||!dst||r->dst!=dst||!published||
       [fresh->_surfOverwrites containsObject:dst]||nvmtl_surface_pending_write(fresh,dst))return 0;
    @synchronized(r){
        N27Version v=r->landed;
        if(!r->retired||r->cancelled||r->published||r->duplicate||!n36_locked(r)||
           !v.ready||v.seq!=r->reserved||!n36_sample(r,&v)||!n27_match(v,r->landed)||
           !n30_publish(&r->owner->book,r->display,r->prior,v))return 0;
        NVMTLWSMapping *m=r->owner->domain;
        m->localRoot=dst;m->local=v;m->image=r->image;m->view=r->view;
        v.backing=0;
        if(!n35_finish(r->target,r->ticket,v))return 0;
        *published=v;r->published=YES;return 1;
    }
}
// Reserve the old contents and match the logical transaction to a fresh
// local encoder. No producer round trip or payload copy in this section.
static NVMTLWSRun *n36_reserve(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N30Scene scene,
 N36Key expected,N36Lane *p){
    N27Target key;
    N35Header h=p->h;
    N29Display d=scene.display;
    NVMTLWSMapping *m=o->domain;
    if(!n33_target(e,&key)||!expected.frame||!expected.ordinal||
       expected.frame!=p->key.frame||expected.ordinal!=p->key.ordinal||expected.next!=p->key.next||
       expected.next<=h.prior.seq||h.batch!=expected.frame||h.pass!=expected.ordinal||
       h.session!=m->session||h.magic!=N35_MAGIC||!h.count||h.count>N27_LIMIT||
       !n35_stamp(h.prior)||h.screen!=d.screen||h.generation!=d.generation||h.acquire!=d.acquire||
       h.prior.surface!=p->surface||h.acquire!=p->lastLease||h.width!=d.w||h.height!=d.h||d.w!=key.w||d.h!=key.h||
       h.prior.surface!=d.surface||d.surface!=key.surface||d.root!=key.target||
       h.format!=d.format||d.format!=((NVMTLWSJournal *)e->_n27)->format)return nil;
    key.epoch=d.generation;key.lease=d.acquire;key.count=h.count;
    if(!n28_same(&key,&scene.target))return nil;
    NVMTLWSRun *r=[NVMTLWSRun new];if(!r)return nil;
    r->owner=o;r->display=d;r->batch=key.batch;r->reserved=expected.next;
    r->dst=e->_target;r->image=r->dst->_i.img;r->view=r->dst->_i.view;
    r->prior=h.prior;r->prior.backing=d.root;
    r->target=n35_find(&p->shared,h.session,d.surface);
    r->ticket=n35_write(r->target,h.prior);
    if(!r->ticket)return nil;
    if(!n36_prior(r,e->_cb)||!n35_import(&o->book,r->prior)||!n30_acquire(&o->book,d,r->prior)){
        [r retireSharedInputs:YES];return nil;
    }
    return r;
}
NVMTLWSRun *n36_deliver(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N30Scene scene,
 N36Key expected,NSArray *states,NSArray *textures,NVMTLBuffer *index){
    if(!o||!o->issued||!o->domain||!e||!e->_cb||e->_cb->_readReceipts.count||
       (index&&![index isKindOfClass:NVMTLBuffer.class]))return nil;
    NVMTLWSMapping *m=o->domain;
    N36Lane *p=(N36Lane *)m->page;
    if(m->length!=sizeof *p||!n36_valid(p,m->session)||!n36_change(p,N36_READY,N36_READING))return nil;
    NVMTLWSRun *r=n36_reserve(o,e,scene,expected,p);
    if(!r){atomic_store(&p->state,N36_EMPTY);return nil;}
    // The producer cannot recycle this slot before the private copy completes.
    states=[states copy];textures=[textures copy];
    NVMTLWSList *w=nil;
    if(states.count==p->h.count&&textures.count==p->h.count)
        w=n35_prepare(r,e,scene,p->items,states,textures,index);
    atomic_store(&p->state,N36_EMPTY);
    if(!w){
        n30_cancel(&o->book,scene.display);
        [r retireSharedInputs:YES];return nil;
    }
    NVMTLWSReceipt *pin=e->_cb->_readReceipts.lastObject;
    if(!pin||pin->seal!=w->seal){[r retireSharedInputs:YES];return nil;}
    pin->sharedRun=r;
    return n32_execute(w)?r:nil;
}

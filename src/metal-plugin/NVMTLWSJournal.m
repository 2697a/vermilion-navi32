// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compiled in the offline inspection variant only. Private to one encoder.
// No logging, exports, pixel reads, waits, command rewrites or disk writes.
#include "NVMTLWSSerial.h"
// A receipt owns this result independently of the encoder. It starts
// denied. Only an exact serial stream, closed once, may publish a version.
@interface NVMTLWSSeal : NSObject {
@public NSData *triangles;id index;BOOL accepted,closed,neverSubmitted;
    // A private replay arms exactly one ordinal before each draw.
    NSData *execution;
    unsigned armed,issued;
}
@end
@implementation NVMTLWSSeal @end
@interface NVMTLWSJournal : NSObject {
@public
    __weak NVMTLTexture *input[32];
    void *view[32];
    N27Version bound[32];
    uint32_t route[32];
    __weak NVMTLRenderPipelineState *selected;
    N27Target target;
    N27Draw last;
    NSMutableData *stream;
    uint64_t observed,stable,unknown,feedback;
    __weak NVMTLTexture *root;
    void *image,*attachment;
    uint32_t format;
    NVMTLWSSeal *seal;
    BOOL vertices,shape;
    NSData *early;
    N27Target expected;
    uint32_t invalid,mismatch,matchedAtEnd;
}
@end
@implementation NVMTLWSJournal @end
// A private, observational join for a retained, in-process producer.
// No scene can arrive from a previous pass or authorize a command rewrite.
// The producer remains responsible for releasing its own lease on completion.
static inline __attribute__((unused)) int n29_offer(NVMTLWSJournal *j,const N29Read *r,const N27Target *key){
    if(!j||j->invalid||!key||j->observed||j->target.count||j->early||
       !key->pass||key->pass!=j->target.pass||key->batch!=j->target.batch||
       key->surface!=j->target.surface||key->target!=j->target.target||
       key->w!=j->target.w||key->h!=j->target.h)return 0;
    // The issuer owns this read until handing off to the completion owner.
    // Surface identity and size alone never confer display authority.
    if(!r||!r->owner||r->lost||!r->plan||r->display.format!=j->format||
       !n28_same(&r->plan->dst,key))return 0;
    const N28Batch *b=r->plan;
    NSData *early=[NSData dataWithBytes:b->draw length:sizeof(N27Draw)*b->dst.count];
    if(!early){j->invalid=1;return 0;}
    j->expected=b->dst;j->early=early;j->mismatch=0;
    return 1;
}
static inline int n28_matched(NVMTLWSJournal *j){
    return j&&j->early&&!j->invalid&&!j->mismatch&&!j->unknown&&!j->feedback&&
        j->target.count==j->expected.count&&j->observed==j->stable&&j->stable==j->target.count;
}
static inline void n28_compare(NVMTLWSJournal *j,const N27Draw *d){
    if(!j->early||j->mismatch)return;
    if(!d->serial||d->serial>j->expected.count){j->mismatch=1;return;}
    N27Draw planned;
    memcpy(&planned,(const uint8_t*)j->early.bytes+(d->serial-1)*sizeof planned,sizeof planned);
    if(d->serial!=planned.serial||d->pipeline!=planned.pipeline||d->route!=planned.route||
       d->readMask!=planned.readMask||!n27_equal(d->sc,planned.sc)||
       !n27_match(d->source,planned.source)||!n27_match(d->bound,planned.bound))
       j->mismatch=1;
}
static inline void n28_exclude(NVMTLRenderCommandEncoder *e){
    NVMTLWSJournal *j=e->_n27;
    if(j)j->invalid=1;
}


static NVMTLWSJournal *n27_journal(NVMTLRenderCommandEncoder *e) {
    if(!e || !e->_cb || !e->_target || e->_pass.w!=3840 || e->_pass.h!=2160)return nil;
    if(!e->_n27 && nvmtl_ws_inspect_pipelines())e->_n27=[NVMTLWSJournal new];
    return e->_n27;
}
// Resolve the actual attachment. An equally sized intermediate, a
// remapped view, an array slice and a replacement root are not equivalent.
static int n29_attachment(NVMTLRenderCommandEncoder *e,NVMTLWSJournal *j){
    NVMTLTexture *t=e->_target;
    if(!t||!j)return 0;
    NVMTLTexture *r=t->_parent?:t;
    if(r!=j->root||r->_parent||!r->_surf||r->_plane||r->_aliased||t->_hasSwz||
       t->_baseLevel||t->_baseSlice||r->_i.samples>1||r->_i.layers>1||
       !j->format||!j->image||!j->attachment||!j->target.surface||
       e->_pass.col[0]!=&r->_i||r->_i.img!=j->image||r->_i.view!=j->attachment||
       e->_pass.colview[0]!=j->attachment||e->_pass.col_level[0]||e->_pass.col_layer[0]||
       r->_i.w!=j->target.w||r->_i.h!=j->target.h||
       e->_pass.colw[0]!=j->target.w||e->_pass.colh[0]!=j->target.h||
       e->_pass.w!=j->target.w||e->_pass.h!=j->target.h)return 0;
    return IOSurfaceGetID(r->_surf)==j->target.surface&&
       IOSurfaceGetWidth(r->_surf)==j->target.w&&IOSurfaceGetHeight(r->_surf)==j->target.h&&
       IOSurfaceGetPlaneCount(r->_surf)<=1&&IOSurfaceGetPixelFormat(r->_surf)==j->format;
}
static void n27_begin(NVMTLRenderCommandEncoder *e) {
    NVMTLWSJournal *j=n27_journal(e);
    if(!j)return;
    // Pass identifiers are unique across encoders sharing a command buffer.
    static _Atomic uint64_t nextPass;
    uint64_t pass=atomic_fetch_add_explicit(&nextPass,1,memory_order_relaxed)+1;
    const BOOL resumed=j->target.pass!=0;
    NVMTLTexture *dst=e->_target->_parent?:e->_target;
    j->target=(N27Target){.batch=nvmtl_global_trace_id(e->_cb),.pass=pass,
       .target=nvmtl_global_trace_id(dst),.surface=dst->_surf?IOSurfaceGetID(dst->_surf):0,.w=e->_pass.w,.h=e->_pass.h};
    j->root=dst;j->image=dst->_i.img;j->attachment=e->_pass.colview[0];
    j->format=dst->_surf?IOSurfaceGetPixelFormat(dst->_surf):0;
    j->last=(N27Draw){0};j->selected=nil;
    // An encoder may bind before begin_pass. Never inherit a previous
    // pass's metadata when an attachment reload starts a new pass.
    if(resumed)for(unsigned k=0;k<32;k++){j->input[k]=nil;j->view[k]=NULL;j->route[k]=0;}
    j->stream=nil;
    if(j->seal)j->seal->accepted=NO;
    j->seal=nil;j->vertices=j->shape=NO;
    j->early=nil;j->expected=(N27Target){0};
    j->observed=j->stable=j->unknown=j->feedback=j->mismatch=j->matchedAtEnd=0;
    j->invalid=!pass || !n29_attachment(e,j) || e->_pass.col_level[0] || e->_pass.col_layer[0] ||
       e->_pass.ds || e->_pass.dsview || e->_visBuf || e->_resolve || e->_pass.layers>1;
    for(unsigned k=1;k<NVMTL_NCOL;k++)if(e->_pass.col[k])j->invalid=1;
}
static N27Version n27_observe(NVMTLCommandBuffer *cb,NVMTLTexture *tex) {
    N27Version s={0};
    if(!tex)return s;
    NVMTLTexture *r=tex->_parent?:tex;
    s.backing=nvmtl_global_trace_id(r);
    if(!r->_surf||r->_plane||r->_parent||tex->_baseLevel||tex->_baseSlice||
       r->_aliased||r->_drawable||tex->_drawable||tex->_hasSwz||tex->_tbView)return s;
    s.surface=IOSurfaceGetID(r->_surf);
    if(!s.surface||[cb->_surfOverwrites containsObject:r]||nvmtl_surface_pending_write(cb,r))return s;
    nvmtl_busy_tag before={0},after={0};
    if(!nvr_foreign(r,&before)||before.done!=1)return s;
    @synchronized(nvmtl_surface_sync(r)){
        if(!r->_surfSynced || r->_surfRecording || r->_ctOwner || r->_hostOn || r->_vramOn ||
           r->_scanOn || r->_drawTiled || r->_scanTiled)return s;
        s.seed=r->_surfSeed;s.gen=r->_surfGen;
        if(IOSurfaceGetSeed(r->_surf)!=s.seed||nvmtl_vram_gen(r->_surf,0)!=s.gen||
           !r->_ctStable||r->_ctStamp.pid!=before.pid||r->_ctStamp.seq!=before.seq||
           r->_ctStamp.ready!=1)return s;
    }
    if(!nvr_foreign(r,&after)||after.pid!=before.pid||after.seq!=before.seq||
       after.done!=1||nvmtl_surface_pending_write(cb,r))return s;
    s.owner=(uint32_t)before.pid;s.seq=before.seq;s.ready=1;
    return s;
}
static void n27_note(NVMTLRenderCommandEncoder *e,NSUInteger k,NVMTLTexture *tex,void *view,unsigned route){
    if(!e||k>=32)return;
    NVMTLWSJournal *j=n27_journal(e);
    if(!j)return;
    j->input[k]=tex;
    j->view[k]=view;
    j->route[k]=tex&&view?route:0;
    j->bound[k]=tex&&view?n27_observe(e->_cb,tex):(N27Version){0};
}
static void n27_selected(NVMTLRenderCommandEncoder *e,NVMTLRenderPipelineState *ps){
    NVMTLWSJournal *j=e->_n27;
    if(j)j->selected=ps;
}
// The direct mask is a declaration, not evidence of a shader read.
// Stored inside the encoder only. A future issuer needs an independent
// immutable packet before encoding any command in this pass.
__attribute__((noinline,used))
static void n27_record(NVMTLRenderCommandEncoder *e){
    NVMTLWSJournal *j=e->_n27;
    if(!j)return;
    NVMTLRenderPipelineState *ps=j->selected;
    if(j->seal){
        if(j->seal->closed){j->seal->accepted=NO;j->invalid=1;}
        if(j->seal->triangles&&!j->shape)j->invalid=1;
        j->vertices=j->shape=NO;
    }
    N27Draw d={.serial=++j->target.count};
    // Recheck immediately before each observed draw of a supplied plan.
    if(j->early&&!n29_attachment(e,j))j->invalid=1;
    j->observed++;
    if(!ps||j->invalid||!j->target.pass||j->target.count>N27_LIMIT||
       !n27_clip(j->target.w,j->target.h,e->_hasSC?e->_sc:NULL,&d.sc)||
       e->_cb->_c.nobind||!e->_cb->_c.in_rp||!ps->_p.gmask_ok)goto reject;
    d.pipeline=nvmtl_global_trace_id(ps);
    d.readMask=(uint32_t)(ps->_p.gmask[1][0]>>32);
    if(!d.readMask||(d.readMask&(d.readMask-1)))goto reject;
    {
        unsigned k=(unsigned)__builtin_ctz(d.readMask);
        NVMTLTexture *t=j->input[k];
        if(!t||!j->route[k]||!nvmtl_ws_slot_matches(&e->_cb->_c,k,j->view[k],0))goto reject;
        NVMTLTexture *root=t->_parent?:t, *dst=e->_target->_parent?:e->_target;
        if(root==dst || (root->_surf && dst->_surf && IOSurfaceGetID(root->_surf)==IOSurfaceGetID(dst->_surf)) ||
           (root->_i.img && root->_i.img==dst->_i.img) || (root->_i.mem && root->_i.mem==dst->_i.mem)){
             j->feedback++;goto reject;
        }
        d.route=j->route[k];d.bound=j->bound[k];d.source=n27_observe(e->_cb,t);
        if(!n27_match(d.bound,d.source))goto reject;
    }
    // Keep observation separate from permission. No seed, stamp or scissor
    // supplies the exact footprint, pipeline purity or lifetime lease.
    if(ps->_p.gmask[1][1] || ps->_p.gmask[1][2] || ps->_p.gmask[1][3] ||
       ps->_p.fetch_mask||ps->_p.tbany||ps->_p.stex_hi[1])goto reject;
    j->stable++;
    goto publish;
reject:
    j->unknown++;
    // Preserve the upper bound but invalidate all ambiguous version matches.
    d.source.ready=0;
publish:
    n28_compare(j,&d);
    j->last=d;
    // Private replay already owns the frozen commands. Compare online
    // without appending a second audit log for each verified command.
    if(j->seal&&j->seal->execution)return;
    if(d.serial && d.serial<=N27_LIMIT){
        if(!j->stream)j->stream=[NSMutableData data];
        [j->stream appendBytes:&d length:sizeof d];
    } else {j->stream=nil;j->invalid=1;}
}

// Private integration for a cooperating retained owner only. The owner is
// authoritative for the mapping and must also mediate every input writer.
@interface NVMTLWSOwner : NSObject { @public N29Book book; BOOL initialized,issued; id domain; } @end
@implementation NVMTLWSOwner
-(instancetype)init {
    if((self=[super init])){if(pthread_mutex_init(&book.lock,NULL))return nil;initialized=YES;}
    return self;
}
-(void)dealloc {if(initialized)pthread_mutex_destroy(&book.lock);}
@end
@protocol NVMTLWSRetirement
- (BOOL)validBeforeSubmit:(NVMTLCommandBuffer *)cb;
- (void)retireSharedInputs:(BOOL)abandoned;
@end
@interface NVMTLWSReceipt : NSObject {
@public
    NVMTLWSOwner *owner;
    NSArray *inputs;
    id<NVMTLWSRetirement> sharedRun;
    NVMTLTexture *destination;
    void *image,*attachment;
    NVMTLWSSeal *seal;
    N29Read read;
}
@end
@implementation NVMTLWSReceipt @end

// One stack-local cache per validation sweep. The immutable input
// array pins all pointers. A collision simply falls back to observation.
// Never reuse a result across acquisition, replay, or commit boundaries.
typedef struct {const void *object;N27Version version;} N34Seen;
static inline int n34_verify(N34Seen *cache,NVMTLCommandBuffer *cb,NVMTLTexture *t,N27Version expected){
    N34Seen *entry=cache+(expected.surface&15);
    if(!t)return 0;
    const void *identity=(__bridge const void *)t;
    if(entry->object==identity)return n27_match(entry->version,expected)?2:0;
    if(![t isKindOfClass:NVMTLTexture.class])return 0;
    N27Version v=n27_observe(cb,t);
    if(!n27_match(v,expected))return 0;
    *entry=(N34Seen){identity,v};return 1;
}

// No transport from other processes. Offer before issuing any draw and
// retain the actual objects, not just their numeric identities.
static inline __attribute__((unused)) int n29_attach(NVMTLRenderCommandEncoder *e,NVMTLWSOwner *owner,N29Display mapping,
 const N27Target *src,const N27Layer *l,size_t nl,const N27Target *dst,const N27Draw *d,size_t nd,
 NSArray<NVMTLTexture *> *inputs){
    if(!e||!owner||!inputs||!nl||nl>N27_LIMIT||nl!=nd||!l||!d||!n28_same(src,dst))return 0;
    NVMTLWSJournal *j=e->_n27;
    NVMTLCommandBuffer *cb=e->_cb;
    if(!j||!j->root||!cb||j->early||j->observed||j->invalid||cb->_committed||!n29_attachment(e,j)||
       mapping.format!=j->format||j->target.pass!=dst->pass||j->target.batch!=dst->batch||
       j->target.target!=dst->target||j->target.surface!=dst->surface||
       j->target.w!=dst->w||j->target.h!=dst->h)return 0;
    NSArray<NVMTLTexture *> *pinned=[inputs copy];
    if(pinned.count!=nl)return 0;
    N34Seen seen[16]={0};
    for(unsigned k=0;k<nl;k++){
        NVMTLTexture *t=pinned[k];
        int verified=n34_verify(seen,cb,t,l[k].source);
        if(!verified)return 0;
        if(verified==2)continue;
        NVMTLTexture *root=t->_parent?:t;
        NVMTLTexture *target=j->root;
        if(!target||(root->_i.mem&&root->_i.mem==target->_i.mem)||(root->_i.img&&root->_i.img==j->image))return 0;
    }
    NVMTLWSReceipt *pin=[NVMTLWSReceipt new];
    if(!pin)return 0;
    pin->seal=[NVMTLWSSeal new];if(!pin->seal)return 0;
    pin->owner=owner;pin->inputs=pinned;pin->destination=e->_target;pin->image=j->image;pin->attachment=j->attachment;
    @synchronized(cb){
        if(cb->_committed||j->early||j->observed)return 0;
        if(!cb->_readReceipts)cb->_readReceipts=[NSMutableArray new];
        if(!cb->_readReceipts||!n29_start(&owner->book,&pin->read,mapping,src,l,nl,dst,d,nd,j->observed))return 0;
        j->seal=pin->seal;
        [cb->_readReceipts addObject:pin];
        return n29_offer(j,&pin->read,dst);
    }
}
// EventSync owns retirement. Never unlock from the scheduled notification.
// An abandoned, never committed buffer has no submitted readers.
static void n29_complete(NVMTLCommandBuffer *cb,BOOL terminal){
    if(!cb->_readReceipts||(cb->_committed?!cb->_partsRetiring:terminal))return;
    NSArray *receipts=cb->_readReceipts;
    cb->_readReceipts=nil;
    for(NVMTLWSReceipt *pin in receipts){
        N27Target key=pin->read.plan->dst;
        // Retirement can release the readers without blessing a mismatched
        // destination. A submitted, rejected result cannot be read or reused.
        pin->read.discard=!pin->seal->accepted;
        int abandoned=!cb->_committed||pin->seal->neverSubmitted;
        int confirmed=!cb->_uncertainReads&&(abandoned||terminal);
        if(!n30_retire(&pin->owner->book,&pin->read,&key,nvmtl_global_trace_id(cb),confirmed?1:-2,abandoned)){
            (void)CFBridgingRetain(pin); // isolate until process exit
        }else [pin->sharedRun retireSharedInputs:abandoned];
    }
}

// The only producer supported here is the in-process two-operation reference
// compositor. This is audit only. No IPC, callbacks into WindowServer, or
// permission to change an encoder based on a post-draw comparison.
#include "NVMTLWSLayout.h"
static inline __attribute__((unused)) int n30_handoff(NVMTLRenderCommandEncoder *e,NVMTLWSOwner *owner,
 N30Scene scene,const N30Layout *l,size_t n,const N30Quad *q,size_t m,NSArray<NVMTLTexture *> *inputs){
    NVMTLWSJournal *journal=e?e->_n27:nil;
    if(!owner||!journal||journal->observed||journal->early||!n||n>N27_LIMIT||n!=m)return 0;
    N30Snapshot *snap=malloc(sizeof *snap);
    if(!snap)return 0;
    int ok=n30_freeze(scene,l,n,q,m,snap)&&
       n29_attach(e,owner,scene.display,&scene.target,snap->l,n,&scene.target,snap->d,m,inputs);
    free(snap);
    return ok;
}

// Only the private owner can provide a batch. The index object must be
// immutable through completion. Never inspect foreign vertex/index buffers.
static inline __attribute__((unused)) int n31_handoff(NVMTLRenderCommandEncoder *e,NVMTLWSOwner *o,
 N30Scene scene,const N30Layout *l,const N30Quad *q,const N31Triangles *tri,size_t n,
 NSArray<NVMTLTexture *> *inputs,id index){
    if(!tri||!n||n>N27_LIMIT)return 0;
    NSData *bytes=[NSData dataWithBytes:tri length:n*sizeof *tri];
    if(!bytes||!n31_geometry(q,bytes.bytes,n,index!=nil)||
       !n30_handoff(e,o,scene,l,n,q,n,inputs))return 0;
    NVMTLWSJournal *j=e->_n27;
    j->seal->triangles=bytes;j->seal->index=index;return 1;
}
static inline const N31Triangles *n31_next(NVMTLWSJournal *j){
    if(!j||!j->seal||!j->seal->triangles)return NULL;
    if(j->seal->closed||j->observed>=j->expected.count){
        j->seal->accepted=NO;j->invalid=1;return NULL;
    }
    return (const N31Triangles *)j->seal->triangles.bytes+j->observed;
}
static inline void n31_bytes(NVMTLRenderCommandEncoder *e,const void *bytes,size_t len,uint64_t slot){
    NVMTLWSJournal *j=e->_n27;const N31Triangles *t=n31_next(j);
    if(!t)return;
    if(j->vertices||!bytes||slot||len!=(t->indexed?4:6)*sizeof(N31Point)||memcmp(bytes,t->v,len))
       j->invalid=1;
    else j->vertices=YES;
}
static inline void n31_shape(NVMTLRenderCommandEncoder *e,int triangles,uint64_t first,uint64_t count,
 uint64_t instances,int64_t base,uint64_t startInstance,id index,uint64_t off,unsigned width,uint64_t available,const void *ownedIndices){
    NVMTLWSJournal *j=e->_n27;const N31Triangles *t=n31_next(j);
    if(!t)return;
    if((e->_cull&3)||(e->_hasVP&&(e->_vp[0]!=0||e->_vp[1]!=0||
       e->_vp[2]!=j->target.w||e->_vp[3]!=j->target.h||e->_vp[4]!=0||e->_vp[5]!=1)))j->invalid=1;
    // Only inspect the owner's single retained, CPU-mapped canonical buffer.
    if(!j->vertices||!triangles||first||count!=6||instances!=1||base||startInstance||
       (t->indexed?(!index||index!=j->seal->index||off||width!=2||available<12||
                   !ownedIndices||memcmp(t->indices,ownedIndices,12)):index!=nil))
       j->invalid=1;
    else j->shape=YES;
}
static inline void n31_close(NVMTLRenderCommandEncoder *e){
    NVMTLWSJournal *j=e->_n27;if(!j)return;
    j->matchedAtEnd=n28_matched(j);
    if(!j->seal)return;
    j->seal->accepted=!j->seal->closed&&j->matchedAtEnd&&j->seal->triangles&&
        !j->vertices&&!j->shape&&n29_attachment(e,j);
    j->seal->closed=YES;
}

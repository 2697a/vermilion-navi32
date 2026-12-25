// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Optional, private single-owner encoder. No automatic interception.
// The owner has begun a fresh serial pass and owns its destination and
// both pure pipelines. Record until explicit end-of-list before draw zero.
// The producer must hold immutable resources through the terminal receipt.
enum { N32Building, N32Sealing, N32Ready, N32Running, N32Ended, N32Failed };
@interface NVMTLWSList : NSObject {
@public
    NVMTLRenderCommandEncoder *encoder;
    NVMTLWSOwner *owner;
    NVMTLBuffer *index;
    NVMTLWSSeal *seal;
    N30Scene scene;
    NSMutableData *layers,*quads,*shapes;
    NSMutableArray *textures,*states;
    NSData *commands,*vertices;
    NSArray *frozenStates,*frozenTextures;
    unsigned state;
}
@end
@implementation NVMTLWSList @end
static inline __attribute__((unused)) NVMTLWSList *n32_begin(
 NVMTLRenderCommandEncoder *e,NVMTLWSOwner *o,N30Scene scene,NVMTLBuffer *ib){
    NVMTLWSJournal *j=e?e->_n27:nil;
    if(!o||o->domain||!j||j->invalid||j->observed||j->early||!n29_attachment(e,j)||
       scene.target.count>N27_LIMIT||scene.target.pass!=j->target.pass||
       scene.target.batch!=j->target.batch||scene.target.target!=j->target.target)return nil;
    NVMTLWSList *w=[NVMTLWSList new];if(!w)return nil;
    w->encoder=e;w->owner=o;w->scene=scene;w->index=ib;
    NSUInteger n=scene.target.count?:16;
    w->layers=[NSMutableData dataWithCapacity:n*sizeof(N30Layout)];
    w->quads=[NSMutableData dataWithCapacity:n*sizeof(N30Quad)];
    w->shapes=[NSMutableData dataWithCapacity:n*sizeof(N31Triangles)];
    w->textures=[NSMutableArray arrayWithCapacity:n];w->states=[NSMutableArray arrayWithCapacity:n];
    return w->layers&&w->quads&&w->shapes&&w->textures&&w->states?w:nil;
}
static inline __attribute__((unused)) int n32_append(NVMTLWSList *w,N30Layout l,N31Triangles tri,
 N27Rect sc,NVMTLRenderPipelineState *ps,NVMTLTexture *src,unsigned slot){
    if(!w)return 0;
    @synchronized(w){
        if(w->state!=N32Building)return 0;
        NSUInteger i=w->states.count;
        if(i>=N27_LIMIT||(w->scene.target.count&&i>=w->scene.target.count)||!ps||!src||tri.indexed>1||slot>=32||
           (tri.indexed&&!w->index)){w->state=N32Failed;return 0;}
        // Derive the command's four corners from its actual vertex values.
        // n31_geometry checks both shared corners and all six indices later.
        N30Quad q={.layer=l.layer,.geometry=l.geometry,.pipeline=nvmtl_global_trace_id(ps),
            .serial=i+1,.bound=n27_observe(w->encoder->_cb,src),.sc=sc,.slot=slot,.route=N27_DIRECT};
        for(unsigned k=0;k<4;k++){
           N31Point p=tri.v[k==3&&!tri.indexed?5:k];q.x[k]=p.x;q.y[k]=p.y;
        }
        [w->layers appendBytes:&l length:sizeof l];[w->quads appendBytes:&q length:sizeof q];
        [w->shapes appendBytes:&tri length:sizeof tri];
        [w->states addObject:ps];[w->textures addObject:src];return 1;
    }
}
static int n32_index(NVMTLBuffer *ib){
    static const uint16_t canon[6]={0,1,2,0,2,3};
    return ib&&ib->_b.buf&&ib->_b.map&&ib->_b.size>=sizeof canon&&!memcmp(ib->_b.map,canon,sizeof canon);
}
static int n32_pipeline(NVMTLRenderPipelineState *ps,unsigned slot){
    return ps&&slot<32&&ps->_p.gmask_ok&&
        (ps->_p.gmask[1][0]>>32)==(UINT64_C(1)<<slot)&&
        !ps->_p.gmask[1][1]&&!ps->_p.gmask[1][2]&&!ps->_p.gmask[1][3]&&
        !ps->_p.fetch_mask&&!ps->_p.tbany&&!ps->_p.stex_hi[1];
}
static int n33_freeze(NVMTLWSList *w,NSData *layers,NSData *quads,NSData *shapes,
                      NSArray *pipelineList,NSArray *textureList){
    // Exclusive ownership after the state transition. No locks held while
    // checking images, planning a pass, or calling any encoder method.
    NSUInteger n=w->scene.target.count;
    NVMTLRenderCommandEncoder *e=w->encoder;
    NVMTLWSJournal *j=e->_n27;
    if(pipelineList.count!=n||textureList.count!=n||layers.length!=n*sizeof(N30Layout)||
       quads.length!=n*sizeof(N30Quad)||shapes.length!=n*sizeof(N31Triangles)||
       !j||j->observed||j->early||j->invalid||!e->_cb||e->_cb->_committed)return 0;
    const N31Triangles *tri=shapes.bytes;
    const N30Quad *q=quads.bytes;
    int indexed=0;
    for(unsigned i=0;i<n;i++){
        if(!n32_pipeline(pipelineList[i],q[i].slot))return 0;
        indexed|=tri[i].indexed;
    }
    if(indexed&&!n32_index(w->index))return 0;
    NSArray *states=[pipelineList copy],*textures=[textureList copy];
    // Freeze a mutable serial staging array once. A producer-supplied
    // immutable NSData already owns its bytes and needs no extra copy.
    NSData *vertices=[shapes copy];
    if(!states||!textures||!vertices||!n31_geometry(q,vertices.bytes,n,w->index!=nil)||
       !n30_handoff(e,w->owner,w->scene,layers.bytes,n,q,n,textures))return 0;
    j->seal->triangles=vertices;j->seal->index=w->index;
    NVMTLWSReceipt *pin=e->_cb->_readReceipts.lastObject;
    if(!pin||pin->seal!=j->seal||!pin->read.plan){j->invalid=1;return 0;}
    const N28Batch *plan=pin->read.plan;
    // Keep the unmodified preflight evidence in plan. The verifier and
    // issuer use the identical immutable, executable copy including scissor.
    if(j->early.length!=n*sizeof(N27Draw)){j->invalid=1;return 0;}
    N27Draw *cmd=malloc(n*sizeof *cmd);
    if(!cmd){j->invalid=1;return 0;}
    memcpy(cmd,j->early.bytes,n*sizeof *cmd);
    N27Rect last={0};
    for(unsigned i=0;i<n;i++)cmd[i].sc=last=n33_scissor(plan,i,last);
    j->early=[NSData dataWithBytesNoCopy:cmd length:n*sizeof *cmd freeWhenDone:YES];
    if(!j->early){j->invalid=1;return 0;}
    w->seal=j->seal;w->frozenStates=states;w->frozenTextures=pin->inputs;
    w->layers=nil;w->quads=nil;w->shapes=nil;w->states=nil;w->textures=nil;
    w->seal->execution=j->early;
    w->commands=j->early;w->vertices=j->seal->triangles;
    return 1;
}
// The producer may start without knowing the length. Only its explicit
// end-of-pass count can close a stream. Never infer completion from silence.
static inline __attribute__((unused)) int n32_seal(NVMTLWSList *w,NSUInteger finalCount){
    if(!w)return 0;
    @synchronized(w){
        if(w->state!=N32Building)return 0;
        if(!finalCount||finalCount>N27_LIMIT||finalCount!=w->states.count||
           (w->scene.target.count&&w->scene.target.count!=finalCount)){
            w->state=N32Failed;return 0;
        }
        w->scene.target.count=(unsigned)finalCount;
        w->state=N32Sealing;
    }
    int ok=n33_freeze(w,w->layers,w->quads,w->shapes,w->states,w->textures);
    @synchronized(w){w->state=ok?N32Ready:N32Failed;}
    return ok;
}
// Called AFTER sampler-dependent binding and n27_record but BEFORE
// forwarding either draw to the backend. Unowned passes are unaffected.
static inline __attribute__((unused)) int n32_permit(NVMTLRenderCommandEncoder *e){
    NVMTLWSJournal *j=e->_n27;
    NVMTLWSSeal *s=j?j->seal:nil;
    if(!s||!s->execution)return 1;
    if(!s->armed||s->closed||s->execution!=j->early||j->invalid||j->unknown||
       j->mismatch||j->feedback||s->issued+1!=s->armed||j->observed!=s->armed||
       j->stable!=s->armed||j->observed>j->expected.count){
        j->invalid=1;s->accepted=NO;return 0;
    }
    s->issued=s->armed;s->armed=0;return 1;
}
static int n32_replay(NVMTLWSList *w){
    NVMTLRenderCommandEncoder *e=w->encoder;
    NVMTLWSJournal *j=e->_n27;
    NVMTLWSSeal *seal=w->seal;
    NSUInteger n=w->scene.target.count;
    if(!j||!seal||j->seal!=seal||seal->closed||!e->_cb||e->_cb->_committed||j->invalid||
       j->early!=w->commands||seal->triangles!=w->vertices||seal->index!=w->index||
       e->_cb->_c.nobind||!e->_cb->_c.in_rp||(e->_cull&3)||
       (e->_hasVP&&(e->_vp[0]!=0||e->_vp[1]!=0||e->_vp[2]!=j->target.w||
                    e->_vp[3]!=j->target.h||e->_vp[4]!=0||e->_vp[5]!=1))||
       j->observed||!n29_attachment(e,j)||!n28_same(&w->scene.target,&j->expected)||
       j->early.length!=n*sizeof(N27Draw)||seal->triangles.length!=n*sizeof(N31Triangles))return 0;
    NSData *commands=w->commands;
    const N27Draw *d=commands.bytes;
    const N31Triangles *tri=w->vertices.bytes;
    int indexed=0;
    N34Seen seen[16]={0};
    for(unsigned i=0;i<n;i++){
        NVMTLRenderPipelineState *ps=w->frozenStates[i];
        if(!d[i].readMask||!n32_pipeline(ps,__builtin_ctz(d[i].readMask))||
           d[i].pipeline!=nvmtl_global_trace_id(ps)||
           !n34_verify(seen,e->_cb,w->frozenTextures[i],d[i].source))return 0;
        indexed|=tri[i].indexed;
    }
    if(indexed&&!n32_index(w->index))return 0;
    id<MTLRenderCommandEncoder> out=(id)e;
    NVMTLRenderPipelineState *prior=nil;
    NVMTLTexture *texture=nil;
    unsigned lastSlot=32;
    N27Rect last={0};
    for(unsigned i=0;i<n;i++){
        NVMTLRenderPipelineState *ps=w->frozenStates[i];
        NVMTLTexture *src=w->frozenTextures[i];
        unsigned slot=__builtin_ctz(d[i].readMask);
        N27Rect box=d[i].sc;
        if(ps!=prior){[out setRenderPipelineState:(id)ps];prior=ps;texture=nil;}
        if(texture!=src||lastSlot!=slot){
            [out setFragmentTexture:(id)src atIndex:slot];texture=src;lastSlot=slot;
        }
        [out setVertexBytes:tri[i].v length:(tri[i].indexed?4:6)*sizeof(N31Point) atIndex:0];
        if(!n27_equal(last,box)){
            MTLScissorRect r={(NSUInteger)box.l,(NSUInteger)box.t,(NSUInteger)(box.r-box.l),(NSUInteger)(box.b-box.t)};
            [out setScissorRect:r];last=box;
        }
        N27Rect actual;
        if(j->early!=commands||seal->triangles!=w->vertices||e->_ps!=ps||
           j->seal!=seal||j->invalid||!j->vertices||!e->_hasSC||
           !n27_clip(j->target.w,j->target.h,e->_sc,&actual)||!n27_equal(actual,box))return 0;
        seal->armed=i+1;
        if(tri[i].indexed)
            [out drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt16
                           indexBuffer:(id)w->index indexBufferOffset:0];
        else [out drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
        if(seal->issued!=i+1||seal->armed||j->seal!=seal||j->invalid||j->mismatch||j->unknown||j->observed!=i+1)return 0;
    }
    [out endEncoding];
    return seal->accepted;
}
// A failure after emission must discard the private command buffer. Never
// replay a prefix or issue a second copy of a side-effecting operation.
static inline __attribute__((unused)) int n32_execute(NVMTLWSList *w){
    if(!w)return 0;
    @synchronized(w){
        if(w->state!=N32Ready)return 0;
        w->state=N32Running;
    }
    int ok=n32_replay(w);
    if(!ok){w->seal->accepted=NO;w->seal->closed=YES;}
    @synchronized(w){w->state=ok?N32Ended:N32Failed;}
    return ok;
}

#include "NVMTLWSDelivery.m"

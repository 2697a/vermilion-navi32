// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Private in-process contract. Only an owner controlling all resource
// writers may supply the layout, pipeline identities and display lease.
// No object obtained from outside that trust boundary is parsed.
#include "NVMTLWSDelivery.h"
#include "NVMTLWSAuthority.m"
int n33_target(NVMTLRenderCommandEncoder *e,N27Target *out){
    NVMTLWSJournal *j=e?e->_n27:nil;
    if(!out||!j||j->early||j->observed||j->invalid||!e->_cb||e->_cb->_committed||
       !e->_cb->_c.in_rp||!n29_attachment(e,j))return 0;
    *out=j->target;return 1;
}

@interface NVMTLWSDelivery : NSObject {
 @package
    N30Scene scene;
    NVMTLWSOwner *owner;
    NVMTLBuffer *index;
    NSData *layout,*quads,*shapes;
    NSArray *pipelines,*inputs;
    BOOL taken;
}
@end
@implementation NVMTLWSDelivery @end

// Reuse at most one owned CPU allocation per long array. The immutable
// NSData, including any retained by a receipt, owns its slot until its last
// release. Contenders allocate independently. Never lend a live packet.
static _Atomic(void *) n35_cache[3];
static NSData *n35_snapshot(const void *src,NSUInteger count,size_t stride,unsigned slot){
    static const size_t sizes[]={sizeof(N30Layout),sizeof(N30Quad),sizeof(N31Triangles)};
    if(slot>=3||stride!=sizes[slot]||!src||!count||count>N27_LIMIT)return nil;
    size_t bytes=count*stride;
    if(count<256)return [[NSData alloc] initWithBytes:src length:bytes];
    void *buffer=atomic_exchange(&n35_cache[slot],NULL);
    if(!buffer)buffer=malloc(N27_LIMIT*stride);
    if(!buffer)return nil;
    memcpy(buffer,src,bytes);
    return [[NSData alloc] initWithBytesNoCopy:buffer length:bytes deallocator:^(void *ptr,NSUInteger length){
        (void)length;
        void *empty=NULL;
        if(!atomic_compare_exchange_strong(&n35_cache[slot],&empty,ptr))free(ptr);
    }];
}

// Called once at the final layout boundary, before issuing any Metal draw.
// The three lengths come from the independent finished lists. Do not
// synthesize the layout from the observed vertex stream or vice versa.
NVMTLWSDelivery *n33_pack(
 NVMTLWSOwner *owner,N30Scene scene,const N30Layout *layers,NSUInteger nl,
 const N30Quad *cmd,NSUInteger nc,const N31Triangles *geometry,NSUInteger ng,
 NSArray *pipelines,NSArray *inputs,NVMTLBuffer *index){
    NSUInteger n=scene.target.count;
    if(!owner||!owner->issued||owner->domain||!n||n>N27_LIMIT||!layers||!cmd||!geometry||n!=nl||n!=nc||n!=ng||
       pipelines.count!=n||inputs.count!=n)return nil;
    NVMTLWSDelivery *p=[NVMTLWSDelivery new];if(!p)return nil;
    p->owner=owner;p->scene=scene;p->index=index;
    p->layout=n35_snapshot(layers,n,sizeof *layers,0);
    p->quads=n35_snapshot(cmd,n,sizeof *cmd,1);
    p->shapes=n35_snapshot(geometry,n,sizeof *geometry,2);
    p->pipelines=[pipelines copy];p->inputs=[inputs copy];
    return p->layout&&p->quads&&p->shapes&&p->pipelines.count==n&&p->inputs.count==n?p:nil;
}

@interface NVMTLRenderCommandEncoder (NVMTLWSDelivery)
- (NVMTLWSList *)nvmtlPrepareComposition:(NVMTLWSDelivery *)packet;
@end
@implementation NVMTLRenderCommandEncoder (NVMTLWSDelivery)
- (NVMTLWSList *)nvmtlPrepareComposition:(NVMTLWSDelivery *)p {
    if(![p isMemberOfClass:NVMTLWSDelivery.class]||!p->owner||p->owner->domain)return nil;
    @synchronized(p){
        if(p->taken)return nil;
        p->taken=YES;
    }
    NVMTLWSJournal *j=_n27;
    N27Target key=p->scene.target;
    if(!j||j->observed||j->early||j->invalid||!_cb||_cb->_committed||
       !key.count||key.count>N27_LIMIT||key.batch!=j->target.batch||
       key.pass!=j->target.pass||key.target!=j->target.target||
       !n29_attachment(self,j)||p->quads.length!=key.count*sizeof(N30Quad)||
       (p->index&&![p->index isKindOfClass:NVMTLBuffer.class]))return nil;
    const N30Quad *cmd=p->quads.bytes;
    for(unsigned k=0;k<key.count;k++){
        NVMTLRenderPipelineState *ps=p->pipelines[k];
        if(![ps isKindOfClass:NVMTLRenderPipelineState.class]||
           cmd[k].route!=N27_DIRECT||cmd[k].pipeline!=nvmtl_global_trace_id(ps))return nil;
    }
    NVMTLWSList *w=[NVMTLWSList new];if(!w)return nil;
    w->state=N32Sealing;w->encoder=self;w->scene=p->scene;w->owner=p->owner;w->index=p->index;
    if(!n33_freeze(w,p->layout,p->quads,p->shapes,p->pipelines,p->inputs))return nil;
    w->state=N32Ready;
    return w;
}
@end

// Reject an accidental commit of a prefix. Checking only the final count
// would accept a draw whose sampler pipeline changed after preparation.
static inline int n33_submit_ready(NVMTLCommandBuffer *cb){
    for(NVMTLWSReceipt *pin in cb->_readReceipts){
        NVMTLWSSeal *s=pin->seal;
        const N28Batch *plan=pin->read.plan;
        if(!s||!plan||!s->closed||!s->accepted||s->armed||!s->execution||
           !s->issued||s->issued!=plan->dst.count||
           s->execution.length!=s->issued*sizeof(N27Draw)||
           plan->dst.batch!=nvmtl_global_trace_id(cb))return 0;
    }
    return 1;
}

int n33_encode(NVMTLRenderCommandEncoder *e,NVMTLWSDelivery *packet){
    if(!e||!packet)return 0;
    NVMTLWSList *list=[e nvmtlPrepareComposition:packet];
    return list&&n32_execute(list);
}

// Re-observe after sealing the command buffer but before submission, with
// readers pinned. Never take a surface lock under the queue lock.
static inline int n34_check_inputs(NVMTLCommandBuffer *cb){
    for(NVMTLWSReceipt *pin in cb->_readReceipts){
        NVMTLWSSeal *s=pin->seal;
        const N28Batch *p=pin->read.plan;
        if(!s||!p||!s->accepted||!s->closed||!p->dst.count||p->dst.count>N27_LIMIT||
           pin->inputs.count!=p->dst.count||(s->index&&!n32_index(s->index)))return 0;
        NVMTLTexture *dst=pin->destination;
        NVMTLTexture *root=dst?(dst->_parent?:dst):nil;
        if(!root||root->_parent||!root->_surf||root->_aliased||root->_plane||
           dst->_hasSwz||dst->_baseLevel||dst->_baseSlice||
           root->_i.img!=pin->image||root->_i.view!=pin->attachment||
           nvmtl_global_trace_id(root)!=p->dst.target||
           root->_i.w!=p->dst.w||root->_i.h!=p->dst.h||
           IOSurfaceGetID(root->_surf)!=p->dst.surface||
           IOSurfaceGetWidth(root->_surf)!=p->dst.w||IOSurfaceGetHeight(root->_surf)!=p->dst.h||
           IOSurfaceGetPixelFormat(root->_surf)!=pin->read.display.format)return 0;
        if(pin->sharedRun&&![pin->sharedRun validBeforeSubmit:cb])return 0;
        N34Seen seen[16]={0};
        for(unsigned i=0;i<p->dst.count;i++)
            if(!n34_verify(seen,cb,pin->inputs[i],p->draw[i].source))return 0;
    }
    return 1;
}
// Called only during commit marking with zero submitted or advanced parts.
static inline void n34_rejected(NVMTLCommandBuffer *cb){
    for(NVMTLWSReceipt *pin in cb->_readReceipts){
        pin->seal->accepted=NO;pin->seal->neverSubmitted=YES;
    }
}

#include "NVMTLWSRemote.m"

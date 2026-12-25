// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One ledger for cooperating in-process clients. Issuers retain the owner
// through display release. An unmatched writer keeps both owner and texture
// alive. This does not arbitrate writers outside the plugin.
static __weak NVMTLWSOwner *n34Shared;
static NVMTLWSOwner *n34Writing;
static NSMutableDictionary *n34Writers;
NVMTLWSOwner *n34_open(void){
    @synchronized([NVMTLWSOwner class]){
        NVMTLWSOwner *o=n34Shared;
        if(!o){o=[NVMTLWSOwner new];if(o)o->issued=YES;n34Shared=o;}
        return o;
    }
}
static int n34_matches(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version v){
    return o&&!o->domain&&o==n34_open()&&cb&&!cb->_committed&&r&&!r->_parent&&
        n27_match(v,n27_observe(cb,r));
}
int n34_register(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version v){
    if(!n34_matches(o,cb,r,v))return 0;
    N29Book *b=&o->book;
    if(n29_add(b,v))return 1;
    pthread_mutex_lock(&b->lock);
    unsigned ref=b->sourceIndex[n29_bucket(b,v.surface)];
    int ok=ref&&n27_match(v,b->src[ref-1].v)&&!b->src[ref-1].writer;
    pthread_mutex_unlock(&b->lock);
    return ok;
}
uint64_t n34_begin_write(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version v){
    if(!n34_matches(o,cb,r,v))return 0;
    @synchronized([NVMTLWSOwner class]){
        if(!n34Writers)n34Writers=[NSMutableDictionary new];
        if(!n34Writers)return 0;
        uint64_t ticket=n29_write_begin(&o->book,v);
        if(ticket){n34Writing=o;n34Writers[@(ticket)]=r;}
        return ticket;
    }
}
int n34_end_write(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,uint64_t ticket,N27Version v){
    if(!ticket||!n34_matches(o,cb,r,v))return 0;
    @synchronized([NVMTLWSOwner class]){
        if(n34Writing!=o||n34Writers[@(ticket)]!=r||!n29_write_end(&o->book,ticket,v))return 0;
        [n34Writers removeObjectForKey:@(ticket)];
        if(!n34Writers.count)n34Writing=nil;
        return 1;
    }
}
int n34_acquire(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N29Display d,N27Version old){
    N27Target key;
    if(!n33_target(e,&key)||d.root!=key.target||d.surface!=key.surface||
       d.w!=key.w||d.h!=key.h||d.format!=((NVMTLWSJournal *)e->_n27)->format||
       !n34_matches(o,e->_cb,e->_target,old))return 0;
    return n30_acquire(&o->book,d,old);
}
int n34_cancel(NVMTLWSOwner *o,N29Display d){
    return o&&!o->domain&&o==n34_open()&&n30_cancel(&o->book,d);
}
int n34_publish(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N29Display d,N27Version old,N27Version v){
    return n34_matches(o,cb,r,v)&&n30_publish(&o->book,d,old,v);
}

// Resolve only the plugin-local identity. The producer must independently
// supply the complete content stamp and surface identity. Not a write grant.
int n34_resolve(NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version expected,N27Version *out){
    if(!out||!cb||cb->_committed||!r||r->_parent||!expected.surface)return 0;
    N27Version actual=n27_observe(cb,r);
    if(!expected.backing)expected.backing=actual.backing;
    if(!n27_match(expected,actual))return 0;
    *out=actual;
    return 1;
}
// Binding compatibility alone does not imply an opaque or pure shader.
uint64_t n34_pipeline(NVMTLRenderPipelineState *ps,unsigned slot){
    return n32_pipeline(ps,slot)?nvmtl_global_trace_id(ps):0;
}

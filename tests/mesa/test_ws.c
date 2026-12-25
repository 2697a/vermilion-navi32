/* SPDX-License-Identifier: MIT */
#include "ac_darwin_kext.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
int acd_kext_open_iokit(struct acd_kext **out) { (void)out; return -ENODEV; }
int acd_mock_open(struct acd_kext **out) { (void)out; return -ENODEV; }

enum { LIMIT = 64u << 20, SIZE = 34u << 20, PREF = 1u << 30, WS = 1u << 28, CAP = 48, PROOF = 30 };
static const struct n48n_gem_create_in normal = {SIZE, 65536, 6, 0xc2};
struct sim {
   uint32_t abi, flags, count, queries, calls;
   int query_err, alloc_err, nested, short_info;
   uint64_t handle, bytes, domain, bits;
   struct n48n_gem_create_in wire;
};
static const struct sim ok = {.abi=1, .flags=CAP, .count=4, .handle=1, .bytes=SIZE, .domain=4, .bits=PROOF};
static int dispatch(void *ptr,uint32_t sel,const uint64_t *si,uint32_t ni,const void *in,size_t n,
                    uint64_t *out,uint32_t *count,void *reply,size_t *size)
{
    struct sim *s=ptr;
    assert(!si && !ni);
    if (sel==1) {
        assert(!in && !n && !out && !count && reply && size && *size==192);
        struct n48n_info *info=reply;
        s->queries++;
        info->flags=s->flags;
        info->abi_version=s->abi;
        if(s->short_info) *size=191;
        if(s->nested==1) assert(!radv_darwin_ws_texture_begin(SIZE));
        return s->query_err;
    }
    assert(sel==3 && in && n==32 && out && count && *count==4 && !reply && !size);
    s->calls++;
    memcpy(&s->wire,in,n);
    if(s->nested==2) assert(!radv_darwin_private_begin());
    *count=s->count;
    out[0]=s->handle; out[1]=s->bytes; out[2]=s->domain; out[3]=s->bits;
    return s->alloc_err;
}
static const struct acd_kext_ops ops={.call=dispatch};
static int allocate(struct sim *s,struct n48n_gem_create_in input,uint64_t tags)
{
    struct n48n_gem_create_in want=input;
    struct acd_kext *k=acd_kext_create(&ops,s); assert(k);
    struct acd_bo_created got={0};
    int rc=acd_kext_bo_create(k,&input,&got);
    acd_kext_destroy(k);
    assert(!memcmp(&input,&want,sizeof(want)));
    want.domain_flags|=tags;
    assert(!memcmp(&s->wire,&want,sizeof(want)));
    if (!rc) assert(got.handle==s->handle && got.size==s->bytes && got.domain==(uint32_t)s->domain && got.bits==(uint32_t)s->bits);
    return rc;
}
static void check(struct sim s,struct n48n_gem_create_in in,uint64_t expect,unsigned query,int tagged,int rc,int success)
{
    assert(radv_darwin_ws_texture_begin(expect)==1);
    assert(allocate(&s,in,tagged?(WS|PREF):0)==rc);
    assert(s.calls==1 && s.queries==query);
    assert(radv_darwin_private_end()==success);
    assert(!radv_darwin_private_end());
}
static void *other(void *arg)
{
    (void)arg;
    struct sim s=ok;
    assert(!radv_darwin_private_end());
    assert(!allocate(&s,normal,0) && !s.queries);
    check(ok,normal,SIZE,1,1,0,1);
    assert(radv_darwin_private_begin() && !allocate(&s,normal,PREF) && radv_darwin_private_end());
    return NULL;
}
int main(void)
{
    assert(!radv_darwin_ws_texture_begin(0));
    assert(!radv_darwin_ws_texture_begin(LIMIT+1ull));
    assert(!radv_darwin_ws_texture_begin(UINT64_MAX));
    assert(!radv_darwin_private_end());
    assert(radv_darwin_ws_texture_begin(SIZE) && !radv_darwin_private_end());
    struct sim s=ok;
    assert(!allocate(&s,normal,0) && !s.queries);
    const uint64_t valid[]={1,65536,SIZE,LIMIT};
    for(unsigned j=0;j<sizeof(valid)/sizeof(valid[0]);j++) {
        for(unsigned d=4;d<=6;d+=2) for(unsigned hints=0;hints<=0xc0;hints+=0x40){
            struct n48n_gem_create_in a={valid[j],4096,d,2|hints};
            s=ok; s.bytes=valid[j];
            check(s,a,s.bytes,1,1,0,1);
        }
    }
    for (unsigned d=0;d<16;d++){
        struct n48n_gem_create_in a=normal; a.domains=d;
        if (d!=4 && d!=6) check(ok,a,SIZE,0,0,0,0);
    }
    for(unsigned bit=0;bit<64;bit++){
        if(bit==1||bit==6||bit==7) continue;
        struct n48n_gem_create_in a=normal; a.domain_flags|=1ull<<bit;
        check(ok,a,SIZE,0,0,0,0);
    }
    for(unsigned d=4;d<=6;d+=2){
        struct n48n_gem_create_in a=normal; a.domains=d;
        a.domain_flags=0xc0; check(ok,a,SIZE,0,0,0,0);
        a.domain_flags=0; check(ok,a,SIZE,0,0,0,0);
        a.domain_flags=3; check(ok,a,SIZE,0,0,0,0);
    }
    check(ok,normal,SIZE+1,0,0,0,0);
    check(ok,normal,SIZE-1,0,0,0,0);
    for(unsigned flags=0;flags<128;flags++){
        s=ok; s.flags=flags;
        int accepted=(flags&(CAP|1))==CAP;
        check(s,normal,SIZE,1,accepted,0,accepted);
    }
    s=ok; s.abi=2; check(s,normal,SIZE,1,0,0,0);
    s=ok; s.short_info=1; check(s,normal,SIZE,1,0,0,0);
    s=ok; s.query_err=(int)ACD_KR_NOT_PERMITTED; check(s,normal,SIZE,1,0,0,0);
    s=ok; s.alloc_err=(int)ACD_KR_NO_MEMORY; check(s,normal,SIZE,1,1,-ENOMEM,0);
    s=ok; s.count=3; check(s,normal,SIZE,1,1,-EIO,0);
    s=ok; s.handle=0; check(s,normal,SIZE,1,1,-EIO,0);
    s=ok; s.handle=N48N_MAX_BOS; check(s,normal,SIZE,1,1,-EIO,0);
    s=ok; s.domain=2; check(s,normal,SIZE,1,1,0,0);
    s=ok; s.domain=6; check(s,normal,SIZE,1,1,0,0);
    s=ok; s.domain=4+(1ull<<32); check(s,normal,SIZE,1,1,0,0);
    s=ok; s.bytes=SIZE+4096; check(s,normal,SIZE,1,1,0,0);
    s=ok; s.bytes=SIZE-4096; check(s,normal,SIZE,1,1,0,0);
    for(unsigned bits=0;bits<128;bits++){
        s=ok; s.bits=bits;
        check(s,normal,SIZE,1,1,0,bits==PROOF);
    }
    s=ok; s.bits=PROOF|(1ull<<32); check(s,normal,SIZE,1,1,0,0);
    s=ok; s.nested=1; check(s,normal,SIZE,1,0,0,0);
    s=ok; s.nested=2; check(s,normal,SIZE,1,1,0,0);
    s=ok;
    assert(radv_darwin_ws_texture_begin(SIZE) && !radv_darwin_ws_texture_begin(SIZE));
    assert(!allocate(&s,normal,0) && !radv_darwin_private_end());
    assert(radv_darwin_ws_texture_begin(SIZE) && !radv_darwin_private_begin());
    assert(!allocate(&s,normal,0) && !radv_darwin_private_end());
    assert(radv_darwin_private_begin() && !radv_darwin_ws_texture_begin(0));
    assert(!allocate(&s,normal,0) && !radv_darwin_private_end());
    assert(radv_darwin_ws_texture_begin(SIZE));
    assert(!allocate(&s,normal,WS|PREF));
    assert(!allocate(&s,normal,0) && !radv_darwin_private_end());
    assert(radv_darwin_ws_texture_begin(SIZE));
    assert(!allocate(&s,normal,WS|PREF));
    assert(!radv_darwin_ws_texture_begin(SIZE));
    assert(!radv_darwin_private_end());
    assert(radv_darwin_private_begin());
    assert(!allocate(&s,normal,PREF) && radv_darwin_private_end());
    assert(radv_darwin_ws_texture_begin(SIZE));
    pthread_t child;
    assert(!pthread_create(&child,NULL,other,NULL) && !pthread_join(child,NULL));
    assert(!allocate(&s,normal,WS|PREF) && radv_darwin_private_end());
    assert(!allocate(&s,normal,0) && !radv_darwin_private_end());
    puts("PASS WS size, shape, domain, capability, exact BO proof, nesting, retries, TLS and normal scopes");
}

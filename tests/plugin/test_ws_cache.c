// SPDX-License-Identifier: MIT
#include <mach/mach.h>
#include "NVMTLWSCache.h"
#include <assert.h>
#include <stdio.h>
static const WSShape a={2904,1474,11648,44,1},large={2692,3072,10816,44,1};
static const uint64_t mb=1048576;
static WSKey key(WSShape s){return (WSKey){.shape=s,.options=3,.storage=1};}
static nvk_image image(unsigned n){return (nvk_image){.img=(void*)(uintptr_t)n,.view=(void*)(uintptr_t)(n+1),.mem=(void*)(uintptr_t)(n+2),.alloc=18219008,.w=a.w,.h=a.h,.bpp=4,.fmt=44,.mips=1,.layers=1,.mtl_type=2,.storage=1};}
int main(void){
    WSPolicy p={0};
    WSKey k=key(a),b=k;b.options=4;
    assert(ws_charge(1)==65536 && ws_charge(18219008)==18219008);
    assert(!ws_fits(0) && ws_fits(32*mb) && !ws_fits(32*mb+1) && !ws_fits(UINT64_MAX));
    assert(!ws_fits(34799616));
    assert(!ws_same_key(k,b));b=k;b.storage=0;assert(!ws_same_key(k,b));
    b=k;b.shape.usage=0;assert(!ws_same_key(k,b));
    WSClass *c=ws_class(&p,k,100); c->bytes=18219008;
    WSTrace t={.first=100,.token=1,.reads=4};
    assert(!ws_mature(&t,125));assert(ws_mature(&t,180));t.reads=3;assert(!ws_mature(&t,190));
    assert(ws_admit(c,200,0)==WSCold);
    c->warm=200;assert(ws_admit(c,230,0)==WSAllow);
    assert(ws_admit(c,230,1)==WSCold);
    assert(ws_admit(c,3300,0)==WSCold);
    assert(ws_admit(ws_class(&p,b,201),230,0)==WSCold);
    WSClass *big=ws_class(&p,key(large),210);big->warm=200;big->bytes=34799616;
    assert(ws_admit(big,230,0)==WSLarge);
    ws_short(c,240);ws_short(c,260);assert(ws_admit(c,280,0)==WSAllow);
    ws_short(c,290);assert(ws_admit(c,300,0)==WSShort);
    assert(ws_admit(c,1291,0)==WSCold);c->warm=1291;
    ws_result(c,1300,0);assert(ws_admit(c,1301,0)==WSAllow);
    ws_result(c,1310,0);assert(ws_admit(c,1311,0)==WSBackoff);
    assert(ws_admit(c,1811,0)==WSAllow);
    ws_result(c,1811,0);assert(ws_admit(c,2400,0)==WSBackoff);
    ws_result(c,2900,1);assert(ws_admit(c,2901,0)==WSAllow);
    assert(ws_room(0,32*mb) && ws_room(WSMaxBytes-32*mb,32*mb) && !ws_room(WSMaxBytes-31*mb,32*mb));
    WSCache bank={0};nvk_image x=image(100),y=image(200),z=image(300),out={0};
    assert(ws_park(&bank,k,&x,100,0)<0 && x.img);
    x.up_token=1;assert(ws_park(&bank,k,&x,100,1)<0);x.up_token=0;
    x.sysmem=1;assert(ws_park(&bank,k,&x,100,1)<0);x.sysmem=0;
    int idx=ws_park(&bank,k,&x,100,1);
    assert(idx>=0 && !x.img && !ws_take(&bank,k,101,1,&out));
    assert(!ws_clean_done(&bank,idx,110,0,&out) && out.img==image(100).img);
    assert(!ws_take(&bank,k,111,1,&x));x=out;out=(nvk_image){0};
    idx=ws_park(&bank,k,&x,120,1);
    assert(idx>=0 && ws_clean_done(&bank,idx,121,1,&out) && !out.img);
    assert(!ws_take(&bank,b,122,1,&out) && !ws_take(&bank,k,125,0,&out));
    assert(ws_take(&bank,k,130,1,&out) && out.img==image(100).img);
    assert(!ws_take(&bank,k,131,1,&x));
    idx=ws_park(&bank,k,&out,140,1);assert(ws_clean_done(&bank,idx,142,1,&x));
    int second=ws_park(&bank,k,&y,145,1);assert(second>=0 && second!=idx);
    for(int fill=2;fill<WSIdleSlots;fill++){nvk_image extra=image(400+fill);assert(ws_park(&bank,k,&extra,146,1)>=0);}
    assert(ws_park(&bank,k,&z,150,1)<0 && z.img);
    uint64_t alive=140+WSIdleMS-10, exp=140+WSIdleMS+100;
    assert(!ws_eject(&bank,idx,alive,1,&x));
    assert(!ws_take(&bank,k,exp,1,&x));
    assert(ws_eject(&bank,idx,exp,1,&x) && x.img==image(100).img);
    assert(!ws_eject(&bank,second,exp+1,0,&out));
    assert(!ws_clean_done(&bank,second,exp+2,1,&out) && out.img==image(200).img);
    assert(!ws_eject(&bank,second,exp+3,0,&y));
    idx=ws_park(&bank,k,&x,exp+10,1);assert(ws_clean_done(&bank,idx,exp+11,1,&y));
    assert(ws_eject(&bank,idx,exp+12,0,&y) && y.img);
    for(unsigned i=0;i<500;i++){WSKey alt=k;alt.options=i;ws_class(&p,alt,4000+i);}
    assert(ws_admit(ws_class(&p,k,4600),4600,0)==WSCold);
    puts("PASS WS age, shape isolation, churn, cooldown, charge, cache move, scrub, TTL, revoke");
}

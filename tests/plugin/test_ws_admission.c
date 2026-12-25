// SPDX-License-Identifier: MIT
#include <mach/mach.h>
#include <assert.h>
#include <stdio.h>
#include "NVMTLWSAdmission.h"
#include "NVMTLWSSpec.h"
static WSKey k={{2904,1474,11648,44,1},2,1};
static WSClass fresh(void){return (WSClass){.key=k,.bytes=18219008};}
static void end(WSClass *v,unsigned i,int draws) {
    ws_observe(v,1000+i*40,32,i+1,draws>0,draws>=2,0);
}
int main(void) {
    WSTrace tr={.token=3,.first=10,.reads=2};
    assert(!ws_repeat(&tr,17)&&ws_repeat(&tr,18));tr.reads=1;assert(!ws_repeat(&tr,89));
    WSClass v=fresh();
    for(unsigned i=0;i<30;i++) {
        end(&v,i,1);
        assert(!ws_selected(ws_choose(&v,1002+40*i,1)));
    }
    for(unsigned i=30;i<33;i++)end(&v,i,2);
    assert(ws_choose(&v,2290,1)==WSRebuild);
    v.retryAt=2320;assert(ws_choose(&v,2290,1)==WSBackoff);
    v.retryAt=0;v.bytes=(32ull<<20)+1;assert(ws_choose(&v,2290,1)==WSLarge);
    v.bytes=0;assert(!ws_selected(ws_choose(&v,2290,1)));
    v.bytes=18219008; assert(!ws_selected(ws_choose(&v,3000,1)));
    for(unsigned i=33;i<36;i++)end(&v,i,1);
    assert(!ws_selected(ws_choose(&v,2410,1)));
    v=fresh();for(int i=0;i<3;i++)end(&v,i,2);
    assert(ws_choose(&v,1090,1)==WSRebuild);
    for(int i=0;i<3;i++)ws_observe(&v,1100+i,20,77,1,0,0);
    assert(!ws_selected(ws_choose(&v,1110,1)));
    v=fresh();
    for(int i=0;i<9;i++)ws_observe(&v,1000+40*i,30,42,1,1,0);
    assert(!ws_selected(ws_choose(&v,1340,1)));
    v=fresh();
    for(unsigned i=0;i<5;i++)end(&v,i,i==1||i==3?2:1);
    assert(ws_choose(&v,1170,1)==WSProbe);
    v.probeAt=1670;assert(!ws_selected(ws_choose(&v,1200,1)));
    assert(!ws_selected(ws_choose(&v,1671,1)));
    v=fresh();for(int i=0;i<3;i++)end(&v,i,0);
    assert(ws_choose(&v,1100,0)==WSShort);
    ws_observe(&v,1110,100,13,1,1,1);
    assert(ws_choose(&v,1111,0)==WSAllow);
    static WSSpecTable t;
    WSSpec *x=ws_spec(&t,k);
    x->seen++;
    ws_duration(x,900,1099,10100,1);
    ws_duration(x,20000,26000,28000,0);
    assert(x->us==12 && x->max_us==10 && x->wait_us==7 && x->max_wait_us==6);
    assert(x->scrubs==2 && x->scrub_fail==1 && t.count==1);
    WSKey b=k;b.storage=0;
    assert(ws_spec(&t,b)!=x); b=k;b.options=4;assert(ws_spec(&t,b)!=x);
    for(unsigned i=0;i<WSSpecCap+10;i++){b.shape.w=1000+i;ws_spec(&t,b)->seen++;}
    assert(t.count==WSSpecCap+1 && ws_spec(&t,k)==x && t.entries[WSSpecCap].seen==13);
    FILE *f=tmpfile();assert(f);ws_emit_specs(f,&t,214,42);
    rewind(f);char line[1024];unsigned n=0;while(fgets(line,sizeof line,f))n++;
    assert(n==t.count+2);fclose(f);
    puts("PASS repeated generations, negative streak, reprobe, cool-off, accounting and per-key timings");
}

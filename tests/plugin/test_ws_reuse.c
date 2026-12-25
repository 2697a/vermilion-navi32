// SPDX-License-Identifier: MIT
#include "NVMTLWSReuse.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    WSHistory db={0};
    WSShape a={2692,3072,10816,44,1}, b=a;
    assert(ws_geometry(a)); b.row=11008; assert(!ws_geometry(b));
    b=a;b.row=10752;assert(!ws_geometry(b));
    b=a;b.w=1; b.h=16;assert(!ws_geometry(b));
    b=a;b.row=10848; b.h=3072;assert(ws_geometry(b));
    WSShape c=a;c.format=50; WSShape d=a;d.usage=0;
    uint64_t x=ws_track(&db,a), y=ws_track(&db,a);
    assert(x && y!=x && !ws_predict(&db,a,1));
    for(int i=1;i<=20;i++) {
        ws_note(&db,x,i,i,10*i);
        ws_note(&db,y,0,1,10*i);
    }
    assert(!ws_predict(&db,a,200));
    ws_note(&db,x,20,21,210);
    ws_note(&db,x,20,22,220);
    ws_note(&db,x,20,21,230);
    assert(!ws_predict(&db,a,231));
    assert(ws_note(&db,x,20,23,240));
    assert(ws_predict(&db,a,250));
    assert(!ws_predict(&db,b,250) && !ws_predict(&db,c,250) && !ws_predict(&db,d,250));
    assert(!ws_predict(&db,a,239) && !ws_predict(&db,a,3241));
    ws_note(&db,x,21,24,3250);
    assert(!ws_predict(&db,a,3251));
    for (int i=0;i<128;i++) ws_track(&db,b);
    for (int i=0;i<16;i++) assert(!ws_note(&db,x,10,100+i,3300+i));
    assert(!ws_predict(&db,b,3320));
    uint64_t z=ws_track(&db,b);
    for(int i=0;i<4;i++) ws_note(&db,z,1,200+i,4000+1100*i);
    assert(!ws_predict(&db,b,7301));
    puts("PASS eligibility, seed stability, distinct buffers, shape, bounded history, expiry");
}

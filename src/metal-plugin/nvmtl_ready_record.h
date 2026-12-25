// SPDX-License-Identifier: MIT
#pragma once
#include <IOSurface/IOSurface.h>
#include <unistd.h>
#include <stdint.h>
// Only on surfaces already owned by the producer. No lookup, image data,
// PID authorization, file path or surface transferred to another process.
#define NVR_FAMILY 0x43545832u
typedef struct {
    uint64_t seq,start,publish,end;
    uint32_t magic,pid,sid,w,h,seed,gen,result;
} nvr_record;
static inline int nvr_scope(IOSurfaceRef sf){
    return sf && IOSurfaceGetPlaneCount(sf)<=1 && IOSurfaceGetBytesPerElement(sf)==4 &&
        IOSurfaceGetPixelFormat(sf)==0x42475241u &&
        IOSurfaceGetWidth(sf)>=512 && IOSurfaceGetWidth(sf)<=4096 &&
        IOSurfaceGetHeight(sf)>=384 && IOSurfaceGetHeight(sf)<=2304;
}
static inline nvr_record nvr_start(IOSurfaceRef sf,uint64_t seq,uint64_t now){
    return (nvr_record){seq,now,0,0,NVR_FAMILY,(uint32_t)getpid(),IOSurfaceGetID(sf),
        (uint32_t)IOSurfaceGetWidth(sf),(uint32_t)IOSurfaceGetHeight(sf),0,0,0};
}
static inline void nvr_finish(IOSurfaceRef sf,nvr_record *x,uint32_t gen,int failed,uint64_t now){
    x->gen=gen;x->seed=IOSurfaceGetSeed(sf);x->result=failed?2:1;x->end=now;
    CFDataRef d=CFDataCreate(NULL,(const UInt8 *)x,sizeof *x);
    if(d){IOSurfaceSetValue(sf,CFSTR("NVMTLContentV2:p0"),d);CFRelease(d);}
}
static inline int nvr_read(IOSurfaceRef sf,nvr_record *x){
    CFTypeRef d=IOSurfaceCopyValue(sf,CFSTR("NVMTLContentV2:p0"));
    int ok=d && CFGetTypeID(d)==CFDataGetTypeID() && CFDataGetLength(d)==sizeof *x;
    if(ok)CFDataGetBytes(d,CFRangeMake(0,sizeof *x),(UInt8 *)x);
    if(d)CFRelease(d);
    return ok && x->magic==NVR_FAMILY && (x->result==1 || x->result==2);
}

// Metal37R: cross-process blocked-read receipt for coalesced post-write redraw.
// Stored under an independent key so the producer's NVMTLBusyAt:p0 and pixel
// seed are never altered by the reader. All timestamps use CLOCK_MONOTONIC_RAW.
#define NVR_BLOCK_MAGIC  0x424c4b31u
#define NVR_BLOCK_TTL_NS (80ull * 1000000ull)
#define NVR_COALESCE_NS  (16ull * 1000000ull)
#define NVR_COALESCED_NOTIFY "local.vermilion.ready.coalesced"
typedef struct {
    uint64_t seq, blocked_ns;
    uint32_t magic, pid, sid, w, h, reader_pid;
} nvr_block_note;

static inline void nvr_block_mark(IOSurfaceRef sf, uint32_t pid, uint64_t seq, uint64_t now_mono){
    if(!sf || !pid || !seq)return;
    nvr_block_note b={seq, now_mono, NVR_BLOCK_MAGIC, pid, IOSurfaceGetID(sf),
        (uint32_t)IOSurfaceGetWidth(sf), (uint32_t)IOSurfaceGetHeight(sf), (uint32_t)getpid()};
    CFDataRef d=CFDataCreate(NULL,(const UInt8 *)&b,sizeof b);
    if(d){IOSurfaceSetValue(sf,CFSTR("NVMTLBlockAt:p0"),d);CFRelease(d);}
}
static inline int nvr_block_read(IOSurfaceRef sf, nvr_block_note *out){
    if(!sf)return 0;
    CFTypeRef d=IOSurfaceCopyValue(sf,CFSTR("NVMTLBlockAt:p0"));
    nvr_block_note b={0};
    int ok=d && CFGetTypeID(d)==CFDataGetTypeID() && CFDataGetLength(d)==sizeof b;
    if(ok)CFDataGetBytes(d,CFRangeMake(0,sizeof b),(UInt8 *)&b);
    if(d)CFRelease(d);
    ok=ok && b.magic==NVR_BLOCK_MAGIC && b.pid>1 && b.seq!=0;
    if(ok && out)*out=b;
    return ok;
}
static inline void nvr_block_clear(IOSurfaceRef sf){
    if(sf)IOSurfaceRemoveValue(sf,CFSTR("NVMTLBlockAt:p0"));
}
static inline int nvr_should_redraw(const nvr_block_note *b, uint32_t pid, uint32_t sid,
                                    uint64_t seq, uint32_t w, uint32_t h,
                                    int latest, int failed, uint64_t now_mono, uint64_t last_emit_mono){
    if(!b || !latest || failed)return 0;
    if(b->magic!=NVR_BLOCK_MAGIC || b->pid!=pid || b->sid!=sid || b->seq!=seq)return 0;
    if(!w || !h || b->w!=w || b->h!=h)return 0;
    if(b->blocked_ns>now_mono || now_mono-b->blocked_ns>NVR_BLOCK_TTL_NS)return 0;
    if(last_emit_mono && now_mono>=last_emit_mono && now_mono-last_emit_mono<NVR_COALESCE_NS)return 0;
    return 1;
}

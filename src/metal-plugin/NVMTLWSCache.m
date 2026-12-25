/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Included from NVMTLWSReuse.m. Only retired, dedicated WindowServer images
// may enter here. Keep the kernel allocation (and its charge) until destroy.
#include "NVMTLWSAdmission.h"
#include "NVMTLWSSpec.h"
#include <fcntl.h>
#include <sys/stat.h>
static int nvmtl_ws_owner(void);
static int nvmtl_ws_scrub(nvk_image *);
static void nvmtl_bl_forget(const void *);
// The release queue owns the detached table. Do not perform I/O inside
// wsHistoryLock or on the thread creating the replacement texture.
static void ws_publish(const WSSpecTable *t,uint64_t stamp) {
#if !NVMTL_RELEASE
    if (nvmtl_log_quiet_on()) return;
    int fd=open(nvmtl_log_path(),O_WRONLY|O_APPEND|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return;
    struct stat st;
    if (fstat(fd,&st) || !S_ISREG(st.st_mode)) {close(fd);return;}
    FILE *f=fdopen(fd,"a");
    if (!f) {close(fd);return;}
    setvbuf(f,NULL,_IOLBF,0);
    ws_emit_specs(f,t,getpid(),stamp);
    fclose(f);
#else
    (void)t;(void)stamp;
#endif
}
static WSPolicy wsPolicy;
static WSSpecTable wsReports[2];
static unsigned wsPage,wsCreating;
static WSSpec *ws_record(WSKey key) {return ws_spec(&wsReports[wsPage],key);}
static WSCache wsBank;
static struct WSGeneration {WSKey key;uint64_t token,born,session;int mature,multi,drawn,fast;} wsGen[WSHistorySize];
static struct WSMetrics {
    uint64_t tries,newImages,hits,parked,cleaned,evicted,failed,stalled,large,shorts,
             cold,backoff,noRoom,reused,hotHits,busy,revoked;
} wsStats;
static uint64_t wsCharged,wsStarted,wsReported;
static int wsTicking;
static uint64_t ws_ns(void) {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
static uint64_t ws_now(void) {return ws_ns()/1000000;}
static int ws_enabled(void) {
    int pid=0;size_t n=sizeof(pid);
    return nvmtl_ws_inspect_pipelines() &&
        !sysctlbyname("debug.phxbo_ws_pid",&pid,&n,NULL,0) && n==sizeof(pid) && pid==getpid();
}
static dispatch_queue_t ws_worker(void) {
    static dispatch_once_t once; static dispatch_queue_t q;
    dispatch_once(&once,^{q=dispatch_queue_create("nvmtl.ws.retired",DISPATCH_QUEUE_SERIAL);});
    return q;
}
static void ws_forget_charge(uint64_t bytes) {
    uint64_t charge=ws_charge(bytes);
    if (charge<=wsCharged) wsCharged-=charge;
    else wsCharged=WSMaxBytes; // inconsistent accounting: fail closed
}
static void ws_destroy_retired(nvk_image *im) {
    if (!im->img) return;
    uint64_t bytes=im->alloc;
    nvmtl_vk_image_destroy(im);
    os_unfair_lock_lock(&wsHistoryLock);
    if (!im->img) ws_forget_charge(bytes);
    ++wsStats.evicted;
    os_unfair_lock_unlock(&wsHistoryLock);
}
static void ws_tick_later(void);
static void ws_tick(void) {
    int active=ws_enabled(), pending=0, report=0; uint64_t now=ws_now(),bytes,started;
    nvk_image ev[WSIdleSlots]={0};struct WSMetrics planned;
    os_unfair_lock_lock(&wsHistoryLock);
    for (unsigned i=0;i<WSIdleSlots;i++) {
        ws_eject(&wsBank,i,now,active,&ev[i]);
    }
    os_unfair_lock_unlock(&wsHistoryLock);
    for (unsigned i=0;i<WSIdleSlots;i++) ws_destroy_retired(&ev[i]);
    os_unfair_lock_lock(&wsHistoryLock);
    if (!wsTicking) {os_unfair_lock_unlock(&wsHistoryLock);return;}
    // A release can park a new image while the lock is dropped for destroy.
    for (unsigned i=0;i<WSIdleSlots;i++) pending|=wsBank.slot[i].state!=WSEmpty;
    int repeat=active || pending || wsCreating;
    WSSpecTable *finished=NULL;
    if (!repeat || (active && now>=wsReported && now-wsReported>=30000)) {report=1;wsReported=now;}
    planned=wsStats;bytes=wsCharged;started=wsStarted;
    if (!repeat) {
        wsTicking=0;
        finished=&wsReports[wsPage];
        wsPage^=1;
    }
    os_unfair_lock_unlock(&wsHistoryLock);
    if (report) nvlog("ws174 cache enabled=%d uptime_ms=%llu age_ms=%llu tries=%llu new=%llu hits=%llu parked=%llu clean=%llu evicted=%llu scrub_fail=%llu miss=%llu large=%llu short=%llu cold=%llu backoff=%llu full=%llu reuse_windows=%llu hit_windows=%llu busy=%llu revoked=%llu charged=%llu",
        active,now,now-started,planned.tries,planned.newImages,planned.hits,planned.parked,planned.cleaned,
        planned.evicted,planned.failed,planned.stalled,planned.large,planned.shorts,planned.cold,planned.backoff,
        planned.noRoom,planned.reused,planned.hotHits,planned.busy,planned.revoked,bytes);
    if (finished) {
        ws_publish(finished,now);
        memset(finished,0,sizeof *finished);
    }
    if (repeat) ws_tick_later();
}
static void ws_tick_later(void) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,100*NSEC_PER_MSEC),ws_worker(),^{@autoreleasepool {ws_tick();}});
}
static void ws_track_session(uint64_t now) {
    int start=0;
    os_unfair_lock_lock(&wsHistoryLock);
    ++wsCreating;
    if (!wsTicking) {
        wsStats=(struct WSMetrics){0};wsStarted=wsReported=now;wsTicking=1;start=1;
    }
    os_unfair_lock_unlock(&wsHistoryLock);
    if (start) {nvlog("ws174 cache start slots=%u ttl_ms=%u stable_ms=%u",WSIdleSlots,WSIdleMS,WSStableMS);ws_tick_later();}
}
// Only the serial worker touches the image until ws_clean_done publishes
// it. No cache or scan lock is held during submission, wait or destruction.
static void ws_clean_slot(unsigned idx) {
    nvk_image discarded={0};uint64_t now=ws_now();
    os_unfair_lock_lock(&wsHistoryLock);
    WSIdle *p=wsBank.slot+idx;
    int clean=p->state==WSCleaning && !ws_stale(p,now);
    os_unfair_lock_unlock(&wsHistoryLock);
    int authorized=clean && ws_enabled() && nvmtl_ws_owner();
    uint64_t begin=authorized ? ws_ns() : 0;
    int scrubbed=authorized && !nvmtl_ws_scrub(&p->image);
    uint64_t end=authorized ? ws_ns() : 0;
    int valid=scrubbed && ws_enabled() && nvmtl_ws_owner();
    os_unfair_lock_lock(&wsHistoryLock);
    WSSpec *metrics=ws_record(p->key);
    if (authorized) ws_duration(metrics,p->queuedNS,begin,end,scrubbed);
    if (ws_clean_done(&wsBank,idx,ws_now(),valid,&discarded)) {
        ++wsStats.cleaned;
        ++metrics->clean;
    }
    else if (authorized && !scrubbed) ++wsStats.failed;
    else ++wsStats.revoked;
    os_unfair_lock_unlock(&wsHistoryLock);
    ws_destroy_retired(&discarded);
}
// This hook is restricted to the final release of the original backing.
// A view holds its parent, as do the encoder's retained resources.
static void nvmtl_ws_retire(NVMTLTexture *t) {
    uint64_t token=t->_wsToken,now=ws_now();
    int eligible=0;
    WSKey key={0};
    os_unfair_lock_lock(&wsHistoryLock);
    struct WSGeneration *g=&wsGen[token%WSHistorySize];
    if (g->token==token) {
        key=g->key;
        WSClass *v=ws_class(&wsPolicy,key,now);
        WSTrace *tr=&wsHistory.entries[token%WSHistorySize];
        if (now>=g->born && tr->token==token)
            ws_observe(v,now,now-g->born,tr->lastCB,g->drawn,g->multi,g->mature);
        if (wsTicking && g->session==wsStarted) {
            WSSpec *s=ws_record(key);
            if (g->mature) ++s->mature;
            else if (g->multi) ++s->multi;
            else ++s->once;
        }
        // Do not pay for a scrub when a speculative promotion was never
        // sampled repeatedly. A positive fast generation can refill its slot.
        eligible=now>=v->retryAt && (g->fast ? g->multi : now>=v->shortUntil);
        g->token=0;
    }
    os_unfair_lock_unlock(&wsHistoryLock);
    if (!t->_wsPlaced) return;
    int idx=-1;
    if (eligible && t->_wsMem && t->_wsMem==t->_i.mem && !t->_parent && !t->_drawable &&
        !t->_hasSwz && !t->_swzView && !t->_sampledDepthView && !t->_ownView && !t->_resid && !t->_resRefs && !t->_rstate &&
        !t->_subHeap && !t->_heap && !t->_aliased && !t->_backBuf && !t->_fbo &&
        t->_surf && t->_planeHostOn && !t->_vramOn && !t->_hostOn && !t->_scanOn &&
        !t->_scanTiled && !t->_drawTiled && !t->_stTwin.img && ws_enabled()) {
        // B-03 tracks an image by address. Unlist and finish its upload
        // before moving the structure or releasing the IOSurface host pages.
        if (nvmtl_vk_image_upload_barrier(&t->_i)) return;
        nvmtl_bl_forget(t->_i.view);
        os_unfair_lock_lock(&wsHistoryLock);
        if (wsTicking) idx=ws_park(&wsBank,key,&t->_i,ws_now(),1);
        if (idx>=0) {
            wsBank.slot[idx].queuedNS=ws_ns();
            ++wsStats.parked;
            ++ws_record(key)->parked;
        }
        os_unfair_lock_unlock(&wsHistoryLock);
    }
    if (idx>=0) {
        dispatch_async(ws_worker(),^{@autoreleasepool {ws_clean_slot((unsigned)idx);}});
    }
}
// A parked image remains charged. Release accounting only after the
// ordinary destruction path actually dropped an unparked image.
static void nvmtl_ws_freed(uint64_t bytes) {
    os_unfair_lock_lock(&wsHistoryLock);
    ws_forget_charge(bytes);
    os_unfair_lock_unlock(&wsHistoryLock);
}
// Count evidence only from the same backing, stable seed, distinct CBs.
// Short-lived aliases do not change the lifetime of their parent.
static void ws_learn(uint64_t token,uint64_t now,int placed,int recycled) {
    unsigned i=token%WSHistorySize;
    struct WSGeneration *g=wsGen+i; WSTrace *tr=wsHistory.entries+i;
    if (!token || g->token!=token || tr->token!=token) return;
    if (!g->drawn && placed && wsTicking && g->session==wsStarted) {
        WSSpec *s=ws_record(g->key);
        ++s->draw;
        s->hit_draw+=!!recycled;
    }
    g->drawn=1;
    g->multi|=ws_repeat(tr,now);
    if (!ws_mature(tr,now)) return;
    WSClass *v=ws_class(&wsPolicy,g->key,now);
    if (!g->mature) {v->shorts=0;v->shortUntil=0;g->mature=1;}
    if (now>=v->shortUntil) v->warm=now;
}

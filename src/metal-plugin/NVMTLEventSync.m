/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

@interface NVMTLQueueReservation : NSObject { @public __weak NVMTLCommandBuffer *buffer; } @end
@implementation NVMTLQueueReservation @end
@interface NVMTLSubmissionPart : NSObject {
@public
    nvk_cmdbuf commands;
    NSSet *resources, *surfaces;
    NSMutableSet *copiedSurfaces; // GPU-out pages written in this part, before its signal
    NSArray *scratch;
    id waitEvent, signalEvent;
    uint64_t value;
    unsigned encoders;
    NSArray *signals;
    nvmtl_inflight *inflight;
    int aheadFailed;
    BOOL waitFolded;
    BOOL aheadEmpty;
    BOOL claimed, isolated;
    CFMutableArrayRef holdSurfs;  // NVMTL_SURF_HOLD: IOSurfaces this part reads or writes, use count held until it finishes
    NSArray<NVMTLBuffer *> *copyInputs;
    BOOL copyInputsPrepared, hasHostCopies;
}
@end
static _Atomic unsigned gsub_inflight;
static _Atomic unsigned long long gsub_ahead, gsub_peak;
static NSMutableArray *nvmtl_quarantined_parts;
static int nvmtl_gsub_finish(NVMTLSubmissionPart *part) {
    nvmtl_inflight *const f = part->inflight;
    part->inflight = NULL;
    const int r = nvmtl_vk_submit_finish(f);
    atomic_fetch_sub(&gsub_inflight, 1);
    if (r == 0) nvmtl_vk_inflight_free(f);
    return r;
}
@interface NVMTLPendingSurfaceWrite : NSObject {
@public __weak NVMTLCommandBuffer *buffer; __weak NVMTLTexture *texture; uint32_t seed;
}
@end
@implementation NVMTLPendingSurfaceWrite @end
// Queue keys and command-buffer references are weak. An abandoned recording is
// never registered; completion removes committed entries without retaining VRAM.
static NSMapTable *nvmtl_surface_writers;
static NSString *nvmtl_surface_writer_key(NVMTLTexture *t) {
    return [NSString stringWithFormat:@"%u:%lu", (unsigned)IOSurfaceGetID(t->_surf), (unsigned long)t->_plane];
}
static BOOL nvmtl_surface_pending_write(NVMTLCommandBuffer *cb, NVMTLTexture *t) {
    if (!cb || !t || !t->_surf) return NO;
    @synchronized ([NVMTLCommandBuffer class]) {
        NSString *key = nvmtl_surface_writer_key(t);
        for (id queue in nvmtl_surface_writers.keyEnumerator) {
            NSDictionary *writes = [nvmtl_surface_writers objectForKey:queue];
            NVMTLPendingSurfaceWrite *write = writes[key];
            NVMTLCommandBuffer *writer = write ? write->buffer : nil;
            NVMTLTexture *backing = write ? write->texture : nil;
            const BOOL sameBacking = backing && (backing == t || (backing->_vramOn && t->_vramOn));
            if (writer && writer != cb && sameBacking && write->seed == IOSurfaceGetSeed(t->_surf)) return YES;
        }
        return NO;
    }
}
static void nvmtl_surface_register_writes(NVMTLCommandBuffer *cb) {
    // The same lock as pending_write and finish_writes, taken here too: the map is shared with the completion thread, and
    // its one caller holding this (recursive) lock today must not be what keeps WindowServer's heap intact.
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_surface_writers) nvmtl_surface_writers = [NSMapTable weakToStrongObjectsMapTable];
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (NVMTLSubmissionPart *part in cb->_parts) for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            if (!writes) { writes = [NSMutableDictionary new]; [nvmtl_surface_writers setObject:writes forKey:cb->_queue]; }
            NVMTLPendingSurfaceWrite *write = [NVMTLPendingSurfaceWrite new];
            write->buffer = cb; write->texture = t; write->seed = IOSurfaceGetSeed(t->_surf);
            writes[nvmtl_surface_writer_key(t)] = write;
        }
    }
}
// WindowServer frame completion, with NVAccel's nvSurfGpuEscape: each surface a WindowServer command buffer renders is
// marked pending when it commits and ready when the GPU has finished it, and the swap waits for that in the kernel, off
// WindowServer's thread (NVIDIA completes flips on the display's flip event, never in the compositor). The marks go
// through NVK's surface escape because WindowServer's sandbox denies sysctl writes. A mark the kernel does not take (an
// older NVAccel, debug.nvaccel_surface_gpu_on=0) keeps WindowServer's own wait; that answer is re-read every second.
static _Atomic int nvmtl_ws_marks_on = -1;
static _Atomic uint64_t nvmtl_ws_marks_checked;
static BOOL nvmtl_ws_kernel_waits(void) {
    static int ws = -1;
    if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer") && !getenv("NVMTL_WS_WAIT_COMPLETION");
    if (!ws) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_ws_marks_on) < 0 || now - atomic_load(&nvmtl_ws_marks_checked) > 1000000000ull) {
        const int on = nvmtl_vk_surface_gpu_mark(0, 0) == 0;   // surface 0: a probe the kernel answers and ignores
        if (on != atomic_exchange(&nvmtl_ws_marks_on, on))
            nvlog("WindowServer frame completion: %s", on ? "the swap waits in NVAccel (no composite wait here)" : "waiting for each composite here");
        atomic_store(&nvmtl_ws_marks_checked, now);
    }
    return atomic_load(&nvmtl_ws_marks_on) == 1;
}
static const void *const nvmtl_ws_marks_key = &nvmtl_ws_marks_key;
static void nvmtl_ws_mark(uint32_t sid, BOOL pending) { (void)nvmtl_vk_surface_gpu_mark(sid, pending); }
// Marking WindowServer's surfaces newest in VRAM at commit is only safe when NVAccel's page-off waits for a pending
// surface (NVAccelSurfaceWait). Without that wait a CPU lock or a copied present pages the surface off while the GPU
// is still drawing it: blank window panes, a torn band, a Dock without its icons. Such an accelerator (a package that
// pairs this plugin with an older one) keeps the ordering it was built for: the surface is marked newest after the GPU
// has finished, and the pending marks are released when the whole command buffer has. Read once per process.
static BOOL nvmtl_ws_surface_wait(void) {
    static int on = -1;
    if (on < 0) {
        on = nvmtl_vk_accel_surface_wait() ? 1 : 0;
        nvlog("WindowServer surfaces: %s", on ? "marked newest in VRAM at commit (NVAccel's page-off waits for the GPU)"
                                              : "marked newest after the GPU finishes (NVAccel's page-off does not wait)");
    }
    return on == 1;
}
// What one WindowServer command buffer holds: the surfaces it marked pending in the kernel, and the textures whose shared
// VRAM its commit marked newest. early is fixed at commit (nvmtl_ws_surface_wait): the marks are released part by part.
@interface NVMTLSurfaceHolds : NSObject { @public NSMutableSet *ids; NSSet *dirtied; BOOL early; } @end
@implementation NVMTLSurfaceHolds @end
// A texture whose part has landed while its surface is still held, published by the holder that releases it last.
// dirtied: the commit marked its VRAM newest, so publication is bookkeeping only (nvmtlSurfaceOutDirtied:).
@interface NVMTLDeferredPublication : NSObject { @public NVMTLTexture *texture; BOOL dirtied, copied; __weak NVMTLCommandBuffer *owner; } @end
@implementation NVMTLDeferredPublication @end
static BOOL nvmtl_hidpi_publish(NVMTLTexture *t);
// The kernel keeps one pending bit per surface, with no owner. WindowServer commits overlapping command buffers that
// write the same surface, so the holders are counted here and the kernel mark is released only when the last of them has
// finished with it; an older command buffer finishing first would otherwise release a surface the newer one still writes.
// With the early ordering nothing is published while its surface is still held. A dirtied texture's bookkeeping would
// call the surface current with another write in flight; a full publication (a private copy, or a texture whose commit
// mark was refused) locks the surface, and that lock's page-off would wait for a mark only this completion thread can
// release. Those textures wait in nvmtl_ws_deferred for the holder that releases the surface last.
// The lock is its own, never the command-buffer class lock, and nothing that can wait for the accelerator runs under it:
// a page-off waiting for a mark holds the accelerator lock, and the release it waits for must always get through.
static NSCountedSet *nvmtl_ws_pending_holds;
static NSMutableDictionary<NSNumber *, NSMutableArray<NVMTLDeferredPublication *> *> *nvmtl_ws_deferred;
static NSObject *nvmtl_ws_lock(void) {
    static NSObject *lock; static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [NSObject new]; });
    return lock;
}
static void nvmtl_ws_defer(NVMTLCommandBuffer *owner, NVMTLTexture *t, BOOL dirtied, BOOL copied, uint32_t sid) {
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_deferred) nvmtl_ws_deferred = [NSMutableDictionary new];
        NSMutableArray *waiting = nvmtl_ws_deferred[@(sid)];
        if (!waiting) nvmtl_ws_deferred[@(sid)] = waiting = [NSMutableArray new];
        // a texture written again keeps only its latest place in the order: published at its earlier place, a private
        // copy written between the two would be copied out after it and leave the older pixels current
        for (NSUInteger i = 0; i < waiting.count; i++) if (((NVMTLDeferredPublication *)waiting[i])->texture == t) { [waiting removeObjectAtIndex:i]; break; }
        NVMTLDeferredPublication *d = [NVMTLDeferredPublication new];
        d->texture = t; d->dirtied = dirtied; d->copied = copied; d->owner = owner;
        [waiting addObject:d];
    }
}
// One holder lets go of a surface. The last one releases the kernel mark and moves the textures waiting for it to settled.
static void nvmtl_ws_release(NVMTLSurfaceHolds *holds, uint32_t sid, NSMutableArray *settled) {
    NSNumber *n = @(sid);
    @synchronized (nvmtl_ws_lock()) {
        if (![holds->ids containsObject:n]) return;
        [holds->ids removeObject:n];
        [nvmtl_ws_pending_holds removeObject:n];
        if ([nvmtl_ws_pending_holds countForObject:n]) return;
        nvmtl_ws_mark(sid, NO);
        NSArray *waiting = nvmtl_ws_deferred[n];
        if (waiting) { [settled addObjectsFromArray:waiting]; [nvmtl_ws_deferred removeObjectForKey:n]; }
    }
}
// Publishes what was waiting, after the marks are released. Returns NO when one of cb's own textures could not be
// published (its command buffer fails, as before); another command buffer's has already completed, so that is logged.
static BOOL nvmtl_ws_publish_settled(NSArray *settled, NVMTLCommandBuffer *cb) {
    BOOL ok = YES;
    for (NVMTLDeferredPublication *d in settled) {
        BOOL pub = d->dirtied ? [d->texture nvmtlSurfaceOutDirtied:YES]
                 : d->copied  ? nvmtl_hidpi_publish(d->texture)
                              : [d->texture nvmtlSurfaceOut];
        if (pub) {
#if NVMTL_WS_TRANSFER
            if(cb&&d->owner==cb&&!d->dirtied)n36_landed(cb,d->texture);
#endif
            continue;
        }
        if (cb && d->owner == cb) ok = NO;
        else nvlog("WindowServer surface %u: publication after its last write refused", (unsigned)IOSurfaceGetID(d->texture->_surf));
    }
    return ok;
}
// Commit, OUTSIDE the command-buffer class lock and before the pending-write records are stamped: the surfaces this
// command buffer writes are marked pending in the kernel before commit returns, so WindowServer's swap that follows finds
// the marks; with the early ordering their shared VRAM is first marked newest.
// A normal IOSurfaceLock waits for GPU work still in flight on the surface (only kIOSurfaceLockAvoidSync skips that),
// and WindowServer relies on it: a window capture locks the surface it is still drawing (SkyLight's
// do_finish_and_clear_capture_state). The VRAM copy was marked newest only after the GPU finished, so a lock that came
// first found the system copy current and read zeros (black screenshots, blank Dock thumbnails, black lock screen).
// Marked here, the lock pages the surface off, and the page-off waits for the pending mark to clear.
// The VRAM mark takes the accelerator lock, which a page-off waiting for a pending surface holds until the completion
// thread releases that surface. So it runs outside the class lock (the completion thread takes that one between command
// buffers), and before this command buffer's own pending marks: with those in first, a page-off of a surface this
// command buffer writes would wait for it, and it cannot complete while its commit waits here. Either way only the
// kernel's 100 ms bound would end the wait, and the page-off would then copy unfinished pixels.
// The VRAM mark moves the IOSurface seed, so the pending-write records are stamped after it
// (nvmtl_surface_register_writes): a record stamped before the move matched nothing, every frame's read of the surface
// still in flight took the CPU path (page-off, wait, 8 MB upload) on the compositor's thread, and a 144 Hz desktop ran
// at 90 frames a second.
static void nvmtl_ws_mark_pending(NVMTLCommandBuffer *cb) {
    if (!nvmtl_ws_kernel_waits()) return;
    // Fast path: when WindowServer GPU scanout owns the display plane, NVAccel skips display swaps
    // (nvaccel_iop_skipped_foreign) and only ever waits on NMX RM VRAM surfaces (t->_vramOn).
    // Skipping redundant SURFGPUMARK ioctls & ObjC set allocations here eliminates ~1,500 kernel calls/sec
    // with zero waits on AMD while keeping full marking active before acquire or for any _vramOn surface.
    if (nvmtl_vk_scanout_on()) {
        BOOL anyVram = NO;
        for (NVMTLSubmissionPart *part in cb->_parts) {
            if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *t in part->surfaces) {
                if (t->_surf && t->_vramOn) { anyVram = YES; break; }
            }
            if (anyVram) break;
        }
        if (!anyVram) return;
    }
    NSMutableSet *ids = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) if (t->_surf) {
            if (!ids) ids = [NSMutableSet new];
            [ids addObject:@(IOSurfaceGetID(t->_surf))];
        }
    }
    if (!ids) return;
    NVMTLSurfaceHolds *holds = [NVMTLSurfaceHolds new];
    holds->ids = ids; holds->early = nvmtl_ws_surface_wait();
    if (holds->early) {
        NSMutableSet *dirtied = [NSMutableSet new];
        for (NVMTLSubmissionPart *part in cb->_parts) {
            if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *t in part->surfaces)
                if (t->_surf && t->_vramOn && !nvmtl_vk_surface_dirty((uint32_t)IOSurfaceGetID(t->_surf), (uint32_t)t->_plane)) [dirtied addObject:t];
        }
        holds->dirtied = dirtied;
    }
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_pending_holds) nvmtl_ws_pending_holds = [NSCountedSet new];
        for (NSNumber *n in ids) { [nvmtl_ws_pending_holds addObject:n]; nvmtl_ws_mark(n.unsignedIntValue, YES); }
    }
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, holds, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
// The GPU has finished part index of cb. Without the early ordering, returns every texture of the part for nvmtlSurfaceOut
// and keeps the marks until the end of the command buffer (nvmtl_ws_mark_ready), as before. With it, returns nothing:
// this command buffer's mark on a surface is released after the last of its parts that writes the surface, and settled
// receives what the releases freed, to be published after them (a CPU lock waiting in the page-off for a mark holds the
// surface's lock, which publication takes). Released earlier, the swap or a capture would read the surface with a later
// part's write still in flight.
static NSArray *nvmtl_ws_part_landed(NVMTLCommandBuffer *cb, NSUInteger index, NSMutableArray *settled) {
    NVMTLSubmissionPart *part = cb->_parts[index];
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    NSMutableArray *publish = [NSMutableArray new];
    if (!holds || !holds->early) { for (NVMTLTexture *t in part->surfaces) [publish addObject:t]; return publish; }
    NSMutableArray *last = [NSMutableArray new];
    for (NVMTLTexture *t in part->surfaces) {
        if (!t->_surf) { [publish addObject:t]; continue; }
        const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf);
        // deferred before the release below, so the release that turns out to be the last one publishes it
        nvmtl_ws_defer(cb, t, [holds->dirtied containsObject:t], [part->copiedSurfaces containsObject:t], sid);
        BOOL later = NO;
        for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
            NVMTLSubmissionPart *next = cb->_parts[i];
            if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *other in next->surfaces) if (other->_surf && (uint32_t)IOSurfaceGetID(other->_surf) == sid) { later = YES; break; }
        }
        if (!later) [last addObject:@(sid)];
    }
    for (NSNumber *n in last) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    return publish;
}
// The command buffer has finished (or failed): every hold it still has is released, and what was waiting is published.
static void nvmtl_ws_mark_ready(NVMTLCommandBuffer *cb) {
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    if (!holds) return;
    NSArray *ids; @synchronized (nvmtl_ws_lock()) { ids = holds->ids.allObjects; }
    NSMutableArray *settled = [NSMutableArray new];
    for (NSNumber *n in ids) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    (void)nvmtl_ws_publish_settled(settled, nil);
}
static void nvmtl_surface_finish_writes(NVMTLCommandBuffer *cb) {
    nvmtl_ws_mark_ready(cb);
    @synchronized ([NVMTLCommandBuffer class]) {
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (NSString *key in [writes.allKeys copy]) {
            NVMTLPendingSurfaceWrite *write = writes[key];
            if (!write->buffer || write->buffer == cb) [writes removeObjectForKey:key];
        }
        if (!writes.count) [nvmtl_surface_writers removeObjectForKey:cb->_queue];
    }
}

#include "NVMTLWSProbe.m"
static void nvmtl_ahead_kick(void);
#include "NVMTLWSPresent.m"
#include "NVMTLWSCapture.m"

static NSMutableDictionary *nvmtl_busy_latest;
static _Atomic uint64_t nvmtl_busy_seq;
static NSObject *nvmtl_busy_lock(void) { static NSObject *l; static dispatch_once_t once; dispatch_once(&once, ^{ l = [NSObject new]; }); return l; }
static BOOL nvmtl_busy_marks_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SURFACE_BUSY"), *me = getprogname();
        on = !(e && e[0] == '0') && !(me && !strcmp(me, "WindowServer")); }
    return on;
}
static void nvmtl_busy_mark_commit(NVMTLCommandBuffer *cb) {
    if (!nvmtl_busy_marks_on()) return;
    NSMutableDictionary *marks = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            NSString *key = nvmtl_surface_writer_key(t);
            if (marks[key]) continue;
            if (!marks) marks = [NSMutableDictionary new];
            const uint64_t seq = atomic_fetch_add(&nvmtl_busy_seq, 1) + 1;
            unsigned role=nvct_role();
            BOOL tracked=(role==1 || role==2) && !t->_plane && nvr_scope(t->_surf);
            NSMutableData *data=tracked?[NSMutableData dataWithLength:sizeof(nvr_record)]:nil;
            if(tracked){
                nvr_record *x=data.mutableBytes;
                *x=nvr_start(t->_surf,seq,nvct_now());
            }
            marks[key] = tracked ? @[t,@(seq),data] : @[t,@(seq)];
            @synchronized (nvmtl_busy_lock()) {
                if (!nvmtl_busy_latest) nvmtl_busy_latest = [NSMutableDictionary new];
                nvmtl_busy_latest[key] = @(seq);
                nvmtl_busy_write(t->_surf, t->_plane, seq, 0, tracked?NVR_FAMILY:0);
            }
            nvct_write_event(t,seq,NVCT_SOURCE);
        }
    }
    cb->_busyMarks = marks;
}
static void nvmtl_busy_coalesced_redraw(NVMTLTexture *t, uint64_t seq) {
    if (!t || !t->_surf || t->_plane) return;
    nvr_block_note blk;
    if (!nvr_block_read(t->_surf, &blk)) return;
    const uint32_t me = (uint32_t)getpid();
    if (blk.pid != me) return;
    // Always consume our own stale or matched receipt so old requests expire.
    nvr_block_clear(t->_surf);
    const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    static _Atomic uint64_t last_emit_mono;
    uint64_t prev = atomic_load(&last_emit_mono);
    const uint32_t sid = IOSurfaceGetID(t->_surf);
    const uint32_t w = (uint32_t)IOSurfaceGetWidth(t->_surf);
    const uint32_t h = (uint32_t)IOSurfaceGetHeight(t->_surf);
    if (!nvr_should_redraw(&blk, me, sid, seq, w, h, 1, 0, now, prev)) return;
    while (!atomic_compare_exchange_weak(&last_emit_mono, &prev, now)) {
        if (!nvr_should_redraw(&blk, me, sid, seq, w, h, 1, 0, now, prev)) return;
    }
    (void)notify_post(NVR_COALESCED_NOTIFY);
    static os_log_t rlog;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ rlog = os_log_create("local.vermilion.content", "redraw"); });
    if (os_log_type_enabled(rlog, OS_LOG_TYPE_INFO)) {
        os_log_info(rlog, "NVR_COALESCED pid=%{public}u sid=%{public}u seq=%{public}llu w=%{public}u h=%{public}u delay_us=%{public}llu",
            me, sid, (unsigned long long)seq, w, h, (unsigned long long)((now - blk.blocked_ns) / 1000ull));
    }
}
static void nvmtl_busy_mark_done(NVMTLCommandBuffer *cb,BOOL failed) {
    NSDictionary *marks = cb->_busyMarks;
    if (!marks) return;
    cb->_busyMarks = nil;
    for (NSString *key in marks) {
        NSArray *m = marks[key]; NVMTLTexture *t = m[0]; const uint64_t seq = [m[1] unsignedLongLongValue];
        BOOL latest=NO;
        BOOL tracked=m.count==3;
        @synchronized (nvmtl_busy_lock()) {
            if ([nvmtl_busy_latest[key] unsignedLongLongValue] == seq) {
                [nvmtl_busy_latest removeObjectForKey:key];
                nvmtl_busy_tag cur;
                latest=!tracked || (nvmtl_busy_read(t->_surf,t->_plane,&cur) && cur.pid==getpid() && cur.seq==seq);
                if(latest){
                    if(tracked){
                        nvr_record *x=[(NSMutableData *)m[2] mutableBytes];
                        nvr_finish(t->_surf,x,nvmtl_vram_gen(t->_surf,0),failed,nvct_now());
                    }
                    nvmtl_busy_write(t->_surf,t->_plane,seq,tracked && failed?2:1,tracked?NVR_FAMILY:0);
                }
            }
        }
        if (tracked && latest && !failed) nvmtl_busy_coalesced_redraw(t, seq);
        nvct_write_event(t,seq,!latest?NVCT_SUPERSEDED:failed?NVCT_FAILED:NVCT_COMPLETE);
    }
}

static void nvmtl_part_settle(NVMTLCommandBuffer *cb,NVMTLSubmissionPart *part,int result){
    if (result != -2) {
        if (!part->isolated) nvmtl_surf_hold_release(part);
        return;
    }
    cb->_uncertainReads=YES;
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!part->isolated) {
            part->isolated=YES;
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts=[NSMutableArray new];
            [nvmtl_quarantined_parts addObject:part];
        }
    }
}

@implementation NVMTLSubmissionPart
- (void)dealloc {
    if (inflight) {
        nvlog("commit: G-SUB BUG - a part submitted ahead reached dealloc unfinished; finishing it now");
        if (nvmtl_gsub_finish(self) != 0) {
            (void)CFBridgingRetain(resources); (void)CFBridgingRetain(surfaces); (void)CFBridgingRetain(scratch);
            memset(&commands, 0, sizeof commands);
            return;
        }
    }
    if (aheadFailed == -2) {
        (void)CFBridgingRetain(resources); (void)CFBridgingRetain(surfaces); (void)CFBridgingRetain(scratch);
        return;
    }
    nvmtl_surf_hold_release(self);
    if (commands.cb) nvmtl_vk_cmd_abandon(&commands);
}
@end

static NSMutableArray<NVMTLCommandBuffer *> *nvmtl_pending_buffers;
static BOOL nvmtl_pumping;
static void nvmtl_pump_buffers(void);
static BOOL nvmtl_async_commit_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_ASYNC_COMMIT"); on = !(e && e[0] == '0');
        nvlog("commit: %s (NVMTL_ASYNC_COMMIT=%s)", on ? "ASYNC (default) - execution worker, submit ahead, queue capacity enforced" : "synchronous (NVMTL_ASYNC_COMMIT=0)", e ? e : "unset"); }
    return on;
}
static _Atomic unsigned long long gSkipEmpty;
static int nvmtl_skip_empty_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SKIP_EMPTY"); on = !(e && e[0] == '0');
        nvlog("commit: empty submission parts %s (NVMTL_SKIP_EMPTY=%s)", on ? "are NOT submitted" : "are submitted as before b78", e ? e : "unset"); }
    return on;
}

@implementation NVMTLCommandBuffer (EventSubmission)
- (void)nvmtlReserveQueue {
    if (_reservation) return;
    NVMTLQueueReservation *r = [NVMTLQueueReservation new]; r->buffer = self;
    _reservation = r;
    if (!_queue->_reservations) _queue->_reservations = [NSMutableArray new];
    [_queue->_reservations addObject:r];
}
- (void)nvmtlReleaseReservation {
    if (_reservation) [_queue->_reservations removeObjectIdenticalTo:_reservation];
    _reservation = nil;
}
// The import and image both live until the part retires, including the existing
// quarantine for an uncertain fence. A refused recording keeps normal publication.
// Metal45R Opt B: while GPU present is active, skip CoreDisplay Assembly's 33.2 MB
// tiled-VRAM -> system-RAM PCIe writeback (SkyLight & CoreDisplay share the same VRAM texture).
// Live 1s kill switch: /Library/GPUBundles/nvmtl/ws-assembly-skip-host-off
static BOOL nvmtl_ws_assembly_skip_host_on(void) {
    static _Atomic int off = 0; static _Atomic uint64_t checked;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now - atomic_load(&checked) > 1000000000ull) {
        struct stat st;
        atomic_store(&off, stat("/Library/GPUBundles/nvmtl/ws-assembly-skip-host-off", &st) == 0);
        atomic_store(&checked, now);
    }
    if (atomic_load(&off)) return NO;
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_ASSEMBLY_SKIP_HOST");
        const char *me = getprogname();
        env = (me && !strcmp(me, "WindowServer") && !(e && e[0] == '0')) ? 1 : 0;
        nvlog("HiDPI Assembly: skip 33.2MB host PCIe writeback %s (NVMTL_WS_ASSEMBLY_SKIP_HOST=%s)",
              env ? "ON while GPU present active" : "OFF", e ? e : "default");
    }
    return env == 1;
}
static BOOL nvmtl_hidpi_copy_out(nvk_cmdbuf *c, NVMTLTexture *t) {
    if (!t->_surf || !t->_planeHostOn || t->_vramOn || t->_hostOn) return NO;
    if (t->_assemblyTiled && nvmtl_vk_scanout_on() && nvmtl_ws_assembly_skip_host_on()) {
        static _Atomic uint64_t skipped;
        const uint64_t n = atomic_fetch_add(&skipped, 1) + 1;
        if (n == 1 || n % 6000 == 0)
            nvlog("HiDPI Assembly: skipped 33.2MB host PCIe writeback #%llu (GPU present active)", (unsigned long long)n);
        return YES;
    }
    const uint32_t plane = (uint32_t)t->_plane;
    const uint32_t bpp = t->_i.bpp;
    if ((bpp != 1 && bpp != 2 && bpp != 4) || t->_i.bw > 1 || t->_i.bh > 1 || !t->_i.w || !t->_i.h) return NO;
    nvk_buffer *host = &t->_planeHost;
    void *base = IOSurfaceGetBaseAddressOfPlane(t->_surf, plane);
    size_t row = IOSurfaceGetBytesPerRowOfPlane(t->_surf, plane);
    const size_t off = t->_planeOff;
    const uint64_t tight = (uint64_t)t->_i.w * bpp;
    if (!host->imported || !host->buf || !host->map || !base ||
        off > host->size || (off % bpp) != 0 ||
        base != (void *)((uint8_t *)host->map + off) ||
        !row || row != t->_planeRow || row > UINT32_MAX || (row % bpp) != 0 ||
        row < tight || (uint64_t)(t->_i.h - 1) * row + tight > host->size - off ||
        ![t nvmtlSurfaceCopyable] || !nvmtl_plane_mapped(t, base, row, VM_PROT_WRITE)) return NO;
    return !nvmtl_vk_cmd_copy_image_to_buffer_layer(c, &t->_i, 0, 0, t->_i.w, t->_i.h, host, off, (uint32_t)row, 0);
}
static BOOL nvmtl_hidpi_publish(NVMTLTexture *t) {
    NVMTLTexture *r = t->_parent ? t->_parent : t;
    @synchronized (nvmtl_surface_sync(r)) {
        r->_ctStable = NO; r->_ctFresh = NO; r->_ctOwner = nil; r->_ctStamp = (nvct_stamp){0};
        r->_surfRecording = nil;
        r->_surfSynced = NO;
        uint32_t seed = 0, opt = nvmtl_noseed() ? kIOSurfaceLockReadOnly : 0;
        if (IOSurfaceLock(r->_surf, opt, NULL) || IOSurfaceUnlock(r->_surf, opt, &seed)) return NO;
        r->_surfSeed = opt ? IOSurfaceGetSeed(r->_surf) : seed;
        r->_surfGen = nvmtl_vram_gen(r->_surf, r->_plane);
        r->_surfSynced = YES;
        static unsigned n;
        if (n++ < 8 || n % 2000 == 0)
            nvlog("HiDPI GPU out #%u: sid %u plane %lu %ux%u pitch %zu off %zu (same submission)",
                  n, (unsigned)IOSurfaceGetID(r->_surf), (unsigned long)r->_plane, r->_i.w, r->_i.h, r->_planeRow, r->_planeOff);
        return YES;
    }
}
static void nvmtl_hidpi_forget_segment(NSMutableSet *surfaces) {
    NSMutableSet *forget = nil;
    for (NVMTLTexture *t in surfaces) if (t->_gpuOut) {
        if (!forget) forget = [NSMutableSet new];
        [forget addObject:t];
    }
    if (forget) [surfaces minusSet:forget];
}
- (void)nvmtlSealPartWithSignal:(id)event value:(uint64_t)value restart:(BOOL)restart {
    if (!_parts) _parts = [NSMutableArray new];
    nvmtl_g79_flush(self);
    // a display surface drawn in VRAM (NVMTL_WS_SCANOUT_VRAM) reaches its own pages before this part completes
    if (_c.cb && !_c.in_rp) for (NVMTLTexture *t in _surfDirty) if (t->_scanOn && t->_hostOn) {
        const size_t n = t->_scanVram.size < t->_hostBuf.size ? t->_scanVram.size : t->_hostBuf.size;
        if (nvmtl_vk_cmd_copy_buffer(&_c, &t->_scanVram, 0, &t->_hostBuf, 0, n)) {
            static int said; if (said++ < 4) nvlog("scanout VRAM: write-back of %zu bytes could not be encoded", n); }
    }
    // a display surface drawn tiled (NVMTL_WS_SCANOUT_TILED) is copied to its own pages before this part completes;
    // Metal44R: with NVMTL_WS_SCANOUT_DIRECT_VRAM=1 and GPU present active, copy tiled GDDR6 -> linear GDDR6 directly
    // to eliminate the 33.2 MB VRAM->Host->VRAM PCIe round-trip.
    if (_c.cb && !_c.in_rp) for (NVMTLTexture *t in _surfDirty) if (t->_scanTiled && t->_hostOn && t->_surf) {
        const uint32_t row = (uint32_t)IOSurfaceGetBytesPerRow(t->_surf);
        const size_t need = (size_t)row * t->_i.h;
        BOOL usedDirect = NO;
        // Metal45R Opt A: Direct-to-Slot single-submit scanout on qf[0].
        // Encodes the CoreDisplay Scanout copy (and optional l10r narrowing) straight into
        // a reserved VRAM scanout slot inside this command buffer, eliminating the second submit.
        if (!restart && !_directSlotActive && t->_scanTiledVram &&
            nvmtl_ws_cdcopy_on() && nvmtl_ws_gpu_async_on() &&
            nvmtl_vk_scanout_on() && nvmtl_vk_scanout_direct_slot_on() &&
            !nvmtl_probe_waitcommit && [_queue.label hasPrefix:@"com.apple.CoreDisplay"] && need) {
            const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf);
            const uint32_t pfmt = (uint32_t)IOSurfaceGetPixelFormat(t->_surf);
            if (pfmt == 0x42475241u || pfmt == 0x6C313072u) {
                uint32_t slotIdx = 0, slotId = 0, slotFlags = 0;
                uint64_t slotGen = 0, slotMc = 0;
                int needL10r = 0;
                nvk_buffer slotBuf = {0};
                if (!nvmtl_vk_scanout_direct_reserve(sid, t->_i.w, t->_i.h, row, pfmt == 0x6C313072u,
                                                     &slotIdx, &slotId, &slotGen, &slotMc, &slotFlags,
                                                     &needL10r, &slotBuf)) {
                    BOOL directOk = NO;
                    if (!needL10r) {
                        if (!nvmtl_vk_cmd_copy_image_to_buffer_layer(&_c, &t->_i, 0, 0, t->_i.w, t->_i.h, &slotBuf, 0, row, 0)) {
                            nvmtl_vk_scanout_encode_barrier(&_c);
                            directOk = YES;
                        }
                    } else {
                        if (!t->_scanSrcVramFailed && !t->_scanSrcVramOn &&
                            (!t->_scanSrcVramRetryAt || clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= t->_scanSrcVramRetryAt)) {
                            int placed = 0;
                            if (!nvmtl_vk_ws_buffer_create_vram(need, &t->_scanSrcVram, &placed) && placed == 1) {
                                t->_scanSrcVramOn = YES;
                                t->_scanSrcVramFails = 0;
                                t->_scanSrcVramRetryAt = 0;
                                nvlog("scanout direct VRAM: sid %u %ux%u linear GDDR6 buffer allocated (%zu bytes)",
                                      (unsigned)sid, t->_i.w, t->_i.h, need);
                            } else {
                                if (t->_scanSrcVram.buf) nvmtl_vk_buffer_destroy(&t->_scanSrcVram);
                                t->_scanSrcVramFails++;
                                if (t->_scanSrcVramFails >= 8) t->_scanSrcVramFailed = YES;
                                else t->_scanSrcVramRetryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 5000000000ull;
                            }
                        }
                        if (t->_scanSrcVramOn && t->_scanSrcVram.size >= need &&
                            !nvmtl_vk_cmd_copy_image_to_buffer_layer(&_c, &t->_i, 0, 0, t->_i.w, t->_i.h, &t->_scanSrcVram, 0, row, 0) &&
                            !nvmtl_vk_scanout_encode_l10r(&_c, &t->_scanSrcVram, slotIdx, row, t->_i.h)) {
                            t->_scanSrcVramValid = YES;
                            directOk = YES;
                        }
                    }
                    if (directOk) {
                        _directSlotActive = YES;
                        _directSlotIdx = slotIdx;
                        _directSlotId = slotId;
                        _directSlotGen = slotGen;
                        _directSlotMc = slotMc;
                        _directSlotFlags = slotFlags;
                        _directSlotSID = sid;
                        usedDirect = YES;
                    } else {
                        nvmtl_vk_scanout_direct_release(slotIdx, slotGen);
                    }
                }
            }
        }
        if (!usedDirect && t->_scanTiledVram && nvmtl_vk_scanout_direct_vram_on() && nvmtl_vk_scanout_on() && need && !t->_scanSrcVramFailed) {
            if (!t->_scanSrcVramOn && (!t->_scanSrcVramRetryAt || clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= t->_scanSrcVramRetryAt)) {
                int placed = 0;
                if (!nvmtl_vk_ws_buffer_create_vram(need, &t->_scanSrcVram, &placed) && placed == 1) {
                    t->_scanSrcVramOn = YES;
                    t->_scanSrcVramFails = 0;
                    t->_scanSrcVramRetryAt = 0;
                    nvlog("scanout direct VRAM: sid %u %ux%u linear GDDR6 buffer allocated (%zu bytes)",
                          (unsigned)IOSurfaceGetID(t->_surf), t->_i.w, t->_i.h, need);
                } else {
                    if (t->_scanSrcVram.buf) nvmtl_vk_buffer_destroy(&t->_scanSrcVram);
                    t->_scanSrcVramFails++;
                    if (t->_scanSrcVramFails >= 8) {
                        t->_scanSrcVramFailed = YES;
                    } else {
                        t->_scanSrcVramRetryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 5000000000ull;
                    }
                    nvlog("scanout direct VRAM: sid %u alloc failed (placed=%d, fail=%u/8), falling back to host writeback",
                          (unsigned)IOSurfaceGetID(t->_surf), placed, (unsigned)t->_scanSrcVramFails);
                }
            }
            if (t->_scanSrcVramOn && t->_scanSrcVram.size >= need &&
                !nvmtl_vk_cmd_copy_image_to_buffer_layer(&_c, &t->_i, 0, 0, t->_i.w, t->_i.h, &t->_scanSrcVram, 0, row, 0)) {
                t->_scanSrcVramValid = YES;
                usedDirect = YES;
            }
        }
        if (!usedDirect) {
            t->_scanSrcVramValid = NO;
            if (nvmtl_vk_cmd_copy_image_to_buffer_layer(&_c, &t->_i, 0, 0, t->_i.w, t->_i.h, &t->_hostBuf, 0, row, 0)) {
                static int said; if (said++ < 4) nvlog("scanout TILED: copy to the surface pages could not be encoded");
            }
        }
    }
    // an app drawable drawn tiled (NVMTL_DRAWABLE_TILED) is copied to its pages here. Presented with -presentDrawable:
    // (wgpu, most Metal apps): once, in the command buffer that presents it (presentDrawable marks it dirty there, and
    // the queue orders the copy after every earlier command buffer's drawing). Never presented that way: at the end of
    // every command buffer that drew it. MoltenVK calls -[CAMetalDrawable present] itself from a scheduled handler, so no
    // command buffer ever presents its drawables; without this Minecraft's Vulkan window stayed black (2026-11-23 17:14).
    if (_c.cb && !_c.in_rp && _surfDirty.count) {
        NVMTLTexture *pd = _present ? (_present->_parent ?: _present) : nil;
        for (NVMTLTexture *t in _surfDirty) {
            if (!t->_drawTiled || !t->_hostOn || !t->_surf || (t->_cbPresented && t != pd)) continue;
            if (nvmtl_vk_cmd_copy_image_to_buffer_layer(&_c, &t->_i, 0, 0, t->_i.w, t->_i.h, &t->_hostBuf, 0,
                                                        (uint32_t)IOSurfaceGetBytesPerRow(t->_surf), 0)) {
                static int said; if (said++ < 4) nvlog("drawable TILED: copy to the surface pages could not be encoded"); }
        }
    }
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    if (_c.cb && !_c.in_rp) for (NVMTLTexture *t in _surfDirty) {
        if (!t->_gpuOut || !nvmtl_hidpi_copy_out(&_c, t)) continue;
        if (!part->copiedSurfaces) part->copiedSurfaces = [NSMutableSet new];
        [part->copiedSurfaces addObject:t];
    }
    if (_c.cb && nvmtl_ws_subtrace_active()) {
        const char *ql = _queue.label ? _queue.label.UTF8String : "q";
        const char *qs = (!strncmp(ql, "com.apple.", 10)) ? ql + 10 : ql;
        char sbuf[64] = "noSurf";
        for (NVMTLTexture *t in _surfDirty) {
            unsigned sid = t->_surf ? (unsigned)IOSurfaceGetID(t->_surf) : 0u;
            char nm[40] = "-";
            if (t->_surf) {
                CFTypeRef cf = IOSurfaceCopyValue(t->_surf, CFSTR("IOSurfaceName"));
                if (cf && CFGetTypeID(cf) == CFStringGetTypeID()) {
                    CFIndex used = 0;
                    CFStringGetBytes((CFStringRef)cf, CFRangeMake(0, CFStringGetLength((CFStringRef)cf)),
                                     kCFStringEncodingUTF8, '?', false, (UInt8 *)nm, sizeof(nm) - 1, &used);
                    nm[used] = '\0';
                }
                if (cf) CFRelease(cf);
            }
            snprintf(sbuf, sizeof sbuf, "n%lu:s%u:%s:%c%c%c%c%c", (unsigned long)_surfDirty.count, sid, nm,
                     t->_assemblyTiled ? 'A' : '-',
                     t->_scanTiled ? 'S' : '-',
                     t->_hostOn ? 'H' : '-',
                     t->_planeHostOn ? 'P' : '-',
                     t->_gpuOut ? 'G' : '-');
            break;
        }
        snprintf(_c.tr_tag, sizeof _c.tr_tag, "%.10s|%s%s", qs, sbuf, _directSlotActive ? "|D" : "");
    }
    part->commands = _c;
    memset(&_c, 0, sizeof(_c));
    part->resources = [(NVMTLResSet *)_resources nvmtlTakeAll]; part->surfaces = [_surfDirty copy];
    nvmtl_surf_hold_seal(part);
    // Another process may read an IOSurface once its writer is scheduled, and nothing orders its queue after ours.
    static int after = -1; if (after < 0) { const char *e = getenv("NVMTL_SCHEDULE_AFTER_SURFACE_WRITES"); after = e && e[0] == '1'; }
    NVMTLTexture *drawable = _present ? (_present->_parent ?: _present) : nil;
    for (NVMTLTexture *s in part->surfaces) if (after && s != drawable) _scheduleAfterPublish = YES;
    part->scratch = [_scratch copy]; part->signalEvent = event; part->value = value;
    part->encoders = _nEnc - _nEncSealed; _nEncSealed = _nEnc;
    if (_g79Sig.count) { part->signals = [_g79Sig copy]; [_g79Sig removeAllObjects]; }
    [_parts addObject:part];
    if (restart) {
        [_surfSegGpuIn removeAllObjects];
        nvmtl_hidpi_forget_segment(_surfOverwrites);
    }
    [_surfDirty removeAllObjects]; [_scratch removeAllObjects];
    // The repeated-setBytes cache points at ring chunks without owning them; the part now owns those chunks and frees
    // them when it completes, which can happen while this command buffer is still being encoded. A cache entry that
    // outlived its chunk was bound and retained again by the next identical setBytes, and the compute encoder's binding
    // table later released a freed object (mediaanalysisd under MPS convolution, endEncoding / .cxx_destruct).
    memset(_g79BRing, 0, sizeof _g79BRing); memset(_g79BLen, 0, sizeof _g79BLen);
    // Recording goes on after this seal, and the encoders' binding tables still name these resources by raw Vulkan
    // handle: a later dispatch snapshots them again without rebinding. The command buffer keeps holding them until it
    // completes, as Metal's do. WAS: only the part held them, so a texture the app had released died when that part
    // completed and the next dispatch wrote its destroyed image view (NVK abort in get_sampled_image_view_desc under
    // nvk_UpdateDescriptorSets: mediaanalysisd, Safari, wallpapers).
    if (restart) for (id o in (NVMTLResSet *)part->resources) [(NVMTLResSet *)_resources addObject:o];
    if (restart && nvmtl_vk_cmd_begin(&_queue->_q, &_c)) {
        _cbError = [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorOutOfMemory
            userInfo:@{NSLocalizedDescriptionKey:@"Could not allocate recording after event boundary"}];
    }
}
- (void)nvmtlRecordWait:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        BOOL self_ = NO;
        for (NSArray *p in _g79Promised) if (p[0] == event && [p[1] unsignedLongLongValue] >= value) { self_ = YES; break; }
        BOOL held = !self_ && [event respondsToSelector:@selector(signaledValue)]
            && ((uint64_t(*)(id,SEL))objc_msgSend)(event, @selector(signaledValue)) >= value;
        if (self_ || held) {
            if (_g79C2C && nvmtl_g79_on(NVMTL_G79_WFOLD)) { _g79Owed = YES; nvmtl_g79_count(G79C_WAITFOLD); }
            else if (_c.cb) { nvmtl_vk_cmd_barrier(&_c); _g79Owed = NO; _g79C2C = NO; }
            nvmtl_g79_count(self_ ? G79C_WAITSELF : G79C_WAITHELD);
            return;
        }
        nvmtl_g79_count(G79C_WAITSPLIT);
    }
    [self nvmtlSealPartWithSignal:nil value:0 restart:YES];
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->waitEvent = event; part->value = value; [_parts addObject:part];
    _hasEventWait = YES;
}
- (void)nvmtlRecordSignal:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        if (!_g79Sig) _g79Sig = [NSMutableArray new];
        if (!_g79Promised) _g79Promised = [NSMutableArray new];
        [_g79Sig addObject:@[event, @(value)]]; [_g79Promised addObject:@[event, @(value)]];
        nvmtl_g79_count(G79C_SIGRIDE);
        return;
    }
    [self nvmtlSealPartWithSignal:event value:value restart:YES];
}
- (void)nvmtlDispatchHandlers:(NSArray *)handlers scheduled:(BOOL)scheduled {
    if (!handlers.count) return;
    dispatch_queue_t order;
    dispatch_queue_t target;
    // the class, not the queue: apps may hold @synchronized(queue) while they wait for this command buffer
    @synchronized ([NVMTLCommandQueue class]) {
        if (!_queue->_callbackOrderQueue)
            _queue->_callbackOrderQueue = dispatch_queue_create("com.nvmtl.command-callbacks", DISPATCH_QUEUE_SERIAL);
        order = _queue->_callbackOrderQueue;
        target = _queue->_completionQueue ?: dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    }
    for (NSUInteger i = 0; i < handlers.count; ++i) {
        dispatch_group_enter(_callbackGroup);
        if (scheduled) dispatch_group_enter(_scheduledGroup);
    }
    dispatch_async(order, ^{
        dispatch_sync(target, ^{
            for (MTLCommandBufferHandler handler in handlers) {
                handler(self);
                if (scheduled) dispatch_group_leave(self->_scheduledGroup);
                dispatch_group_leave(self->_callbackGroup);
            }
        });
    });
}
- (void)nvmtlMarkScheduled {
    if (_scheduleAfterPublish) return;
    [_completionCondition lock];
    if (!_wasScheduled) {
        _wasScheduled = YES; _cbstatus = MTLCommandBufferStatusScheduled;
        NSArray *handlers = [_scheduledHandlers copy]; [_scheduledHandlers removeAllObjects];
        [self nvmtlDispatchHandlers:handlers scheduled:YES];
        [_completionCondition broadcast];
    }
    [_completionCondition unlock];
}
- (void)nvmtlCollectDeviceTiming:(nvk_cmdbuf *)commands {
    if (!commands->timing.valid) { _gpuTimingInvalid = YES; return; }
    if (!_gpuTimingSeen) { _gpuTiming = commands->timing; _gpuTimingSeen = YES; }
    else {
        _gpuTiming.end_tick = commands->timing.end_tick;
        _gpuTiming.host_after_ns = commands->timing.host_after_ns;
    }
}
- (void)nvmtlFinishExecution:(NSError *)error {
    // The ahead pass can run on another thread (nvmtl_ahead_kick). Close the parts to it first, so it cannot submit a
    // part this loop has already passed: that part's fence and its in-flight slot would never come back.
    @synchronized ([NVMTLCommandBuffer class]) { _partsRetiring = YES; }
    if (_scheduleAfterPublish) { _scheduleAfterPublish = NO; [self nvmtlMarkScheduled]; }
    for (NSUInteger i = _nextPart; i < _parts.count; i++) {
        NVMTLSubmissionPart *p = _parts[i];
        if (![p isKindOfClass:[NVMTLSubmissionPart class]] || (!p->inflight && p->aheadFailed != -2)) continue;
        int result = p->inflight ? nvmtl_gsub_finish(p) : p->aheadFailed;
        nvmtl_part_settle(self,p,result);
        if (!result) [self nvmtlCollectDeviceTiming:&p->commands];
        else _gpuTimingInvalid = YES;
        if (result && !error)
            error=[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"GPU submission has no confirmed completion"}];
    }
    if (!error && _presentations.count) {
        // Present on a serial queue of its own, in order, not on the execution queue: -[CAMetalDrawable present] takes the
        // layer's lock, which -[CAMetalLayer nextDrawable] holds on the app's thread, and a hook inside nextDrawable (the
        // Metal HUD creating its font texture) waits for a command buffer queued behind this one (upstream c4400dd,
        // NullMoth v2.6.5: a deadlock with MetalForceHudEnabled). NVMTL_PRESENT_INLINE=1: the old inline presents.
        static dispatch_queue_t presentQ; static int inl = -1; static dispatch_once_t once;
        dispatch_once(&once, ^{
            const char *e = getenv("NVMTL_PRESENT_INLINE"); inl = e && *e && *e != '0';
            presentQ = dispatch_queue_create("nvmtl.present", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        });
        if (inl) { for (dispatch_block_t action in _presentations) action(); }
        else { NSArray *actions = [_presentations copy]; dispatch_async(presentQ, ^{ for (dispatch_block_t action in actions) action(); }); }
    }
    [_presentations removeAllObjects]; _present = nil;
    if (nvmtl_e0_on() && objc_getAssociatedObject(self, nvmtl_e0_key)) nvmtl_e0("F cb %p%s", (__bridge void *)self, error ? " ERROR" : "");
    BOOL hasDisplay=objc_getAssociatedObject(self,nvmtl_ws_shown_key)!=nil;
    if (hasDisplay && nvmtl_ws_cdcopy_on()) {
        nvmtl_ws_cd_complete(self,error!=nil);
    } else if (hasDisplay && !error && nvmtl_ws_gpu_async_on()) {
        static long coalesceUs = -1;
        if (coalesceUs < 0) { const char *e = getenv("NVMTL_WS_COALESCE_US"); coalesceUs = e ? atol(e) : 0;
            if (coalesceUs > 0) nvlog("ws gpu present: a present waits %ld us for a later commit to the same surface (NVMTL_WS_COALESCE_US)", coalesceUs); }
        if (coalesceUs > 0) {
            IOSurfaceRef shown = (__bridge IOSurfaceRef)objc_getAssociatedObject(self, nvmtl_ws_shown_key);
            const uint64_t g = [objc_getAssociatedObject(self, nvmtl_ws_gen_key) unsignedLongLongValue];
            const uint32_t sid = IOSurfaceGetID(shown);
            static dispatch_queue_t q; static dispatch_once_t once;
            dispatch_once(&once, ^{ q = dispatch_queue_create("nvmtl.ws.present", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
            CFRetain(shown);
            objc_setAssociatedObject(self, nvmtl_ws_shown_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, coalesceUs * 1000), q, ^{
                if (atomic_load(&nvmtl_ws_gen[sid & 63]) == g) {
                    (void)nvmtl_vk_scanout_present(shown, sid, IOSurfaceGetBaseAddress(shown), (uint32_t)IOSurfaceGetWidth(shown),
                                                   (uint32_t)IOSurfaceGetHeight(shown), (uint32_t)IOSurfaceGetBytesPerRow(shown),
                                                   IOSurfaceGetPixelFormat(shown) == 0x6C313072u);
                } else nvmtl_e0("S sid %u superseded", sid);
                CFRelease(shown);
            });
        } else nvmtl_ws_gpu_present(self);
    }
    nvmtl_ws_direct_slot_release_cb(self);
    nvmtl_ws_scan_pend_dec(self);
    double deviceStart = 0, deviceEnd = 0;
    if (!error && _gpuTimingSeen && !_gpuTimingInvalid)
        (void)nvmtl_vk_interval_seconds(&_gpuTiming, &deviceStart, &deviceEnd);
    nvct_finish(self,error!=nil);
    nvmtl_finish_imports(self,error==nil);
    nvmtl_surface_finish_writes(self);
    nvmtl_busy_mark_done(self,error!=nil);
#if NVMTL_WS_TRANSFER
    n29_complete(self,error==nil);
#endif
    if (!error) nvmtl_managed_verify_check();
    if (!error) nvmtl_blit_sim_check(self);
    [_completionCondition lock];
    _gpuStart = deviceStart; _gpuEnd = deviceEnd;
    _legacyKernelEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    _cbError = error; _cbstatus = error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    _executionDone = YES;
    [_completionCondition unlock];
    @synchronized ([NVMTLCommandBuffer class]) { [_parts removeAllObjects]; }
    // Membership is sealed once committed. Releasing these outside the submission
    // lock also keeps the last release of a texture or buffer off that lock.
    _residencySnapshots = nil;
    _residencySets = nil;
    // A finished command buffer lets go of everything only its GPU work needed: the setBytes ring and the scratch
    // buffers it filled, and any resources still listed on it. Apple's command buffers do the same. An app's
    // autorelease pool can keep thousands of finished command buffers alive during a long loop (Geekbench 7 does),
    // and holding these until the command buffer itself died filled VRAM until allocations were refused.
    [_scratch removeAllObjects]; _e78Ring = nil; _e78RingOff = 0; memset(_g79BRing, 0, sizeof _g79BRing);
    [(NVMTLResSet *)_resources removeAllObjects]; [_stTwins removeAllObjects];
    // Applications may retain completed command buffers. Pending overwrite
    // bookkeeping must not keep their IOSurfaces and VRAM alive indefinitely.
    [_surfOverwrites removeAllObjects]; _surfOverwrites = nil; _readyFlow=nil;
    _surfGpuIn = nil; _surfSegGpuIn = nil;
    if (!error) nvmtl_res2_cb_done(self);
    [self nvmtlReleaseCapacity];
}
- (void)nvmtlFinishCallbacks {
    [_completionCondition lock];
    NSArray *handlers = [_handlers copy]; [_handlers removeAllObjects];
    [self nvmtlDispatchHandlers:handlers scheduled:NO];
    _completionReady = YES;
    [_completionCondition broadcast]; [_completionCondition unlock];
}
// A long composition and its immediate successor share one FIFO with other
// GPU clients. Bound speculative work on this Metal queue only. The normal
// completion path still owns the fence, resource publication and callbacks.
static BOOL nvmtl_commit_ahead_on(void);
static void nvmtl_ahead_kick(void);
static BOOL nvmtl_composite_yield_on(void) {
    static dispatch_once_t once;
    static BOOL on;
    dispatch_once(&once, ^{
        const char *e = getenv("NVMTL_COMPOSITE_YIELD");
        // Explicit experiment only. Late arrivals can miss the window,
        // and timer dispatch can extend the compositor's own tail.
        on = e && !strcmp(e, "1");
    });
    return on;
}
static unsigned nvmtl_gsub_cap(void) {
    static int cap = -1;
    if (cap < 0) { const char *e = getenv("NVMTL_GSUB_INFLIGHT"); int v = e ? atoi(e) : 16;
        cap = v < 1 ? 1 : v > 32 ? 32 : v;
        nvlog("commit: G-SUB submit-ahead %s, at most %d parts in flight (NVMTL_GSUB_INFLIGHT=%s)",
              nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) ? "ON" : "off", cap, e ? e : "unset"); }
    return (unsigned)cap;
}
static BOOL nvmtl_gsub_ahead_on(void) { return nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) && nvmtl_gsub_cap(); }
static NSMapTable *nvmtl_evfold_submitted;
static _Atomic unsigned long long gEvFold, gEvFoldEmpty;
static BOOL nvmtl_evfold_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_EVFOLD"); on = !(e && e[0] == '0');
        nvlog("commit: sub1 EVFOLD %s - an event wait whose signal is already in the channel %s (NVMTL_EVFOLD=%s)",
              on ? "ON" : "off", on ? "is ordered by the channel, no CPU hold" : "is held until the CPU reads the signal", e ? e : "unset"); }
    return on;
}
static uint64_t nvmtl_evfold_promised(id event) {
    return event ? [[nvmtl_evfold_submitted objectForKey:event] unsignedLongLongValue] : 0;
}
static void nvmtl_evfold_promise(id event, uint64_t value) {
    if (!event || !nvmtl_evfold_on()) return;
    if (!nvmtl_evfold_submitted) nvmtl_evfold_submitted = [NSMapTable weakToStrongObjectsMapTable];
    if (value > nvmtl_evfold_promised(event)) [nvmtl_evfold_submitted setObject:@(value) forKey:event];
}
static void nvmtl_evfold_promise_part(NVMTLSubmissionPart *part) {
    if (part->signalEvent) nvmtl_evfold_promise(part->signalEvent, part->value);
    for (NSArray *s in part->signals) nvmtl_evfold_promise(s[0], [s[1] unsignedLongLongValue]);
}
static void nvmtl_evfold_census(_Atomic unsigned long long *c, const char *what) {
    const unsigned long long k = atomic_fetch_add(c, 1) + 1;
    if (!(k & (k - 1))) nvlog("commit: sub1 EVFOLD %llu %s", k, what);
}
static void nvmtl_gsub_census(void) {
    const unsigned long long k = atomic_load(&gsub_ahead);
    if (k & (k - 1)) return;
    uint64_t s[9]; nvmtl_vk_gsub_nvk_stats(s, 9);
    nvlog("commit: G-SUB %llu parts submitted ahead, peak %llu in flight | NVK %s submits %llu acquires %llu cpuwaits %llu slotwaits %llu fifowaits %llu deferred %llu reaped %llu waits %llu",
          k, (unsigned long long)atomic_load(&gsub_peak), s[0] == ~0ull ? "G-SUB ABSENT" : s[0] ? "async" : "SYNC (NVRM_ASYNC=0)",
          (unsigned long long)s[1], (unsigned long long)s[2], (unsigned long long)s[3], (unsigned long long)s[4],
          (unsigned long long)s[5], (unsigned long long)s[6], (unsigned long long)s[7], (unsigned long long)s[8]);
}
// A texture over a copy-backed buffer must refresh the same bytes as a direct
// buffer binding. Keep direct managed-buffer writeback and copy each backing once.
static NSArray<NVMTLBuffer *> *nvmtl_submission_copies(NSSet *resources, BOOL writtenOnly) {
    NSMutableSet<NVMTLBuffer *> *copies = nil;
    for (id resource in resources) {
        NVMTLBuffer *buffer = nil;
        if ([resource isKindOfClass:[NVMTLBuffer class]]) buffer = resource;
        else if ([resource isKindOfClass:[NVMTLTexture class]]) {
            NVMTLTexture *texture = resource;
            if (writtenOnly && texture->_usage != MTLTextureUsageUnknown &&
                !(texture->_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget))) continue;
            buffer = texture->_backBuf ?: (texture->_parent ? texture->_parent->_backBuf : nil);
        }
        if (!buffer || (!buffer->_hostPtr && !buffer->_shadow.map)) continue;
        if (!writtenOnly && buffer->_hostManaged) continue;   // didModifyRange already refreshed it
        if (!copies) copies = [NSMutableSet new];
        [copies addObject:buffer];
    }
    return copies.allObjects;
}
static void nvmtl_prepare_submission_copies(NVMTLSubmissionPart *part) {
    if (part->copyInputsPrepared) return;
    // A sealed part's membership and its buffers' backing modes do not change.
    // The ahead pass can retry a held part many times: discover its upload
    // backings once, but refresh their bytes only when it actually submits.
    part->copyInputs = nvmtl_submission_copies(part->resources, NO);
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (buffer->_hostPtr) { part->hasHostCopies = YES; break; }
    }
    part->copyInputsPrepared = YES;
}
- (BOOL)nvmtlSubmitAhead {
    // a commit still putting its kernel marks in (nvmtlSubmitWithEvents) must not reach the GPU before them
    if (_executionDone || _partsRetiring || _cbError || !_committed || _commitMarking) return NO;
    if (_nextSubmit < _nextPart) _nextSubmit = _nextPart;
    while (_nextSubmit < _parts.count) {
        if (atomic_load(&gsub_inflight) >= nvmtl_gsub_cap()) return NO;
        NVMTLSubmissionPart *part = _parts[_nextSubmit];
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) return NO;
        if (part->claimed) return NO;
        if (nvmtl_ws_scan_pend_blocks(part)) return NO;
        if (part->waitEvent) {
            if (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value) return NO;
            part->waitFolded = YES; _nextSubmit++; nvmtl_evfold_census(&gEvFold, "event waits ordered by the channel (no CPU hold)");
            continue;
        }
        if (!part->commands.cb) return NO;
        if (!part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
            if (!nvmtl_evfold_on() || _nextSubmit + 1 >= _parts.count) return NO;
            [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            nvmtl_vk_cmd_abandon(&part->commands);
            part->aheadEmpty = YES; _nextSubmit++;
            nvmtl_evfold_promise_part(part);
            nvmtl_evfold_census(&gEvFoldEmpty, "empty split parts retired by the ahead pass");
            continue;
        }
        nvmtl_prepare_submission_copies(part);
        {
            static int hold = -1;
            if (hold < 0) { const char *e = getenv("NVMTL_GSUB_HOSTPTR_LIFT"); hold = (e && *e && *e != '0') ? 0 : 1; }
            if (hold && part->hasHostCopies) return NO;
        }
        nvmtl_inflight *f = nvmtl_vk_inflight_new();
        if (!f) return NO;
        for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_ws_scan_pend_inc(self);
        const int r = nvmtl_vk_submit_begin(&part->commands, f);
        _nextSubmit++;
        if (r) {
            nvmtl_vk_inflight_free(f);
            part->aheadFailed = r;
            return NO;
        }
        part->inflight = f;
        nvmtl_evfold_promise_part(part);
        const unsigned long long n = atomic_fetch_add(&gsub_inflight, 1) + 1;
        if (n > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, n);
        atomic_fetch_add(&gsub_ahead, 1);
        nvmtl_gsub_census();
        // Leave one short opportunity for an unrelated client to enter
        // the hardware FIFO. Never delay this buffer or a split/event part.
        if (_largeCompositePasses >= 2 && _parts.count == 1 &&
            !part->signalEvent && !part->signals.count && nvmtl_commit_ahead_on())
            _compositeYieldEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 200000ull;
    }
    return YES;
}
static BOOL nvmtl_ws_batch_enabled(void) {
    static int env = -1;
    if (env < 0) {
        const char *me = getprogname();
        const char *e = getenv("NVMTL_WS_SUBMIT_BATCH");
        env = (me && !strcmp(me, "WindowServer") && !(e && e[0] == '0')) ? 1 : 0;
        nvlog("commit: WS submit micro-batching %s (NVMTL_WS_SUBMIT_BATCH=%s)",
              env ? "ON" : "off", e ? e : "unset");
    }
    if (env != 1) return NO;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-batch-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return atomic_load_explicit(&off, memory_order_relaxed) ? NO : YES;
}
static uint64_t nvmtl_ws_batch_us(void) {
    if (!nvmtl_ws_batch_enabled()) return 0;
    static int us = -1;
    if (us < 0) {
        const char *e = getenv("NVMTL_WS_BATCH_US");
        int v = e ? atoi(e) : 150;
        if (v < 0) v = 0;
        if (v > 500) v = 500;
        us = v;
        nvlog("commit: WS submit micro-batch window %d us (NVMTL_WS_BATCH_US=%s)", us, e ? e : "unset");
    }
    return (uint64_t)us;
}
static uint64_t g_ws_batch_deadline_ns, g_ws_batch_gen;
static BOOL g_ws_batch_timer_armed;
static _Atomic int g_ws_batch_holding;
static BOOL nvmtl_ws_cb_is_display(NVMTLCommandBuffer *cb) {
    return cb && (cb->_directSlotActive || objc_getAssociatedObject(cb, nvmtl_ws_shown_key) != nil);
}
static BOOL nvmtl_ws_cb_is_flush_trigger(NVMTLCommandBuffer *cb) {
    if (!cb) return YES;
    if (nvmtl_ws_cb_is_display(cb) || cb->_presentations.count || cb->_nWait || cb->_cbError ||
        cb->_executionDone || cb->_partsRetiring || cb->_commitMarking ||
        cb->_nextSubmit > 0 || cb->_nextPart > 0 || cb->_parts.count != 1)
        return YES;
    NVMTLSubmissionPart *part = cb->_parts[0];
    if (![part isKindOfClass:[NVMTLSubmissionPart class]]) return YES;
    if (part->claimed || part->inflight || part->aheadFailed || part->waitEvent ||
        part->signalEvent || part->signals.count || !part->commands.cb ||
        part->commands.in_rp || part->commands.counter_error)
        return YES;
    nvmtl_prepare_submission_copies(part);
    if (part->hasHostCopies) return YES;
    return NO;
}
static BOOL nvmtl_ws_all_pending_deferrable(unsigned *outUnsub) {
    unsigned unsub = 0;
    for (NVMTLCommandBuffer *cb in nvmtl_pending_buffers) {
        if (nvmtl_ws_cb_is_flush_trigger(cb)) return NO;
        unsub++;
    }
    if (outUnsub) *outUnsub = unsub;
    return unsub > 0 && unsub < 6;
}
static void nvmtl_pump_buffers(void);
static void nvmtl_ws_batch_flush_now(void) {
    if (!atomic_load_explicit(&g_ws_batch_holding, memory_order_acquire)) return;
    @synchronized ([NVMTLCommandBuffer class]) {
        if (g_ws_batch_deadline_ns || atomic_load_explicit(&g_ws_batch_holding, memory_order_relaxed)) {
            g_ws_batch_deadline_ns = 0;
            g_ws_batch_timer_armed = NO;
            g_ws_batch_gen++;
            atomic_store_explicit(&g_ws_batch_holding, 0, memory_order_release);
            nvmtl_pump_buffers();
        }
    }
}
static void nvmtl_gsub_submit_batch(NVMTLCommandBuffer * __unsafe_unretained *cbs,
                                    NVMTLSubmissionPart * __unsafe_unretained *parts,
                                    unsigned bn) {
    if (!bn) return;
    if (bn == 1) {
        NVMTLCommandBuffer *cb = cbs[0];
        NVMTLSubmissionPart *part = parts[0];
        nvmtl_inflight *f = nvmtl_vk_inflight_new();
        if (!f) return;
        for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
        [cb nvmtlMarkScheduled];
        if (!cb->_legacyKernelStart) cb->_legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_ws_scan_pend_inc(cb);
        const int r = nvmtl_vk_submit_begin(&part->commands, f);
        cb->_nextSubmit++;
        if (r) {
            nvmtl_vk_inflight_free(f);
            part->aheadFailed = r;
            return;
        }
        part->inflight = f;
        nvmtl_evfold_promise_part(part);
        const unsigned long long n = atomic_fetch_add(&gsub_inflight, 1) + 1;
        if (n > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, n);
        atomic_fetch_add(&gsub_ahead, 1);
        nvmtl_gsub_census();
        if (cb->_largeCompositePasses >= 2 && cb->_parts.count == 1 &&
            !part->signalEvent && !part->signals.count && nvmtl_commit_ahead_on())
            cb->_compositeYieldEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 200000ull;
        return;
    }
    nvk_cmdbuf *vks[NVMTL_SUBMIT_BATCH_MAX];
    nvmtl_inflight *fs[NVMTL_SUBMIT_BATCH_MAX];
    for (unsigned i = 0; i < bn; i++) {
        fs[i] = nvmtl_vk_inflight_new();
        if (!fs[i]) {
            for (unsigned j = 0; j < i; j++) nvmtl_vk_inflight_free(fs[j]);
            return;
        }
        vks[i] = &parts[i]->commands;
    }
    const double nowSec = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    for (unsigned i = 0; i < bn; i++) {
        for (NVMTLBuffer *buffer in parts[i]->copyInputs) nvmtl_buffer_sync_in(buffer);
        [cbs[i] nvmtlMarkScheduled];
        if (!cbs[i]->_legacyKernelStart) cbs[i]->_legacyKernelStart = nowSec;
        nvmtl_ws_scan_pend_inc(cbs[i]);
    }
    const int r = nvmtl_vk_submit_batch_begin(vks, fs, bn);
    for (unsigned i = 0; i < bn; i++) cbs[i]->_nextSubmit++;
    if (r) {
        for (unsigned i = 0; i < bn; i++) {
            nvmtl_vk_inflight_free(fs[i]);
            parts[i]->aheadFailed = r;
        }
        return;
    }
    for (unsigned i = 0; i < bn; i++) {
        parts[i]->inflight = fs[i];
        nvmtl_evfold_promise_part(parts[i]);
    }
    const unsigned long long n = atomic_fetch_add(&gsub_inflight, bn) + bn;
    if (n > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, n);
    atomic_fetch_add(&gsub_ahead, bn);
    nvmtl_gsub_census();
}
static void nvmtl_gsub_ahead_pass1(void);
static void nvmtl_gsub_ahead_pass(void) {
    for (int round = 0; round < 64; round++) {
        const unsigned long long before = atomic_load(&gEvFold);
        nvmtl_gsub_ahead_pass1();
        if (atomic_load(&gEvFold) == before) break;
    }
}
static void nvmtl_gsub_ahead_pass1(void) {
    const BOOL batchOn = nvmtl_ws_batch_enabled();
    const unsigned cap = nvmtl_gsub_cap();
    static int holdHost = -1;
    if (holdHost < 0) { const char *e = getenv("NVMTL_GSUB_HOSTPTR_LIFT"); holdHost = (e && *e && *e != '0') ? 0 : 1; }
    NSMutableSet *queues = [NSMutableSet new];
    for (NVMTLCommandBuffer *cb in nvmtl_pending_buffers) {
        id q = cb->_queue;
        if (!q || [queues containsObject:q]) continue;
        [queues addObject:q];
        NVMTLCommandBuffer *previous = nil;
        if (!batchOn) {
            for (NVMTLQueueReservation *r in [cb->_queue->_reservations copy]) {
                NVMTLCommandBuffer *b = r->buffer;
                if (!b) continue;
                if (previous && previous->_compositeYieldEnd && b->_committed && !b->_commitMarking &&
                    !b->_partsRetiring && !b->_executionDone && !b->_cbError &&
                    !b->_nextSubmit && b->_parts.count == 1 && !b->_nextPart) {
                    NVMTLSubmissionPart *next = b->_parts[0];
                    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                    if (now < previous->_compositeYieldEnd && [next isKindOfClass:[NVMTLSubmissionPart class]] &&
                        !next->waitEvent &&
                        !next->signalEvent && !next->signals.count) {
                        if (!previous->_compositeKickPending) {
                            previous->_compositeKickPending = YES;
                            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, previous->_compositeYieldEnd - now),
                                dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{ nvmtl_ahead_kick(); });
                        }
                        break;
                    }
                }
                if (![b nvmtlSubmitAhead]) break;
                previous = b->_compositeYieldEnd ? b : nil;
            }
            continue;
        }
        // WindowServer batch submit path: coalesce consecutive ready parts across back-to-back CBs on one queue
        // into a single vkQueueSubmit + single shared VkFence.
        NVMTLCommandBuffer * __unsafe_unretained batchCbs[NVMTL_SUBMIT_BATCH_MAX];
        NVMTLSubmissionPart * __unsafe_unretained batchParts[NVMTL_SUBMIT_BATCH_MAX];
        unsigned bn = 0;
        for (NVMTLQueueReservation *r in [cb->_queue->_reservations copy]) {
            NVMTLCommandBuffer *b = r->buffer;
            if (!b) continue;
            if (b->_executionDone || b->_partsRetiring || b->_cbError || !b->_committed || b->_commitMarking) {
                if (bn) { nvmtl_gsub_submit_batch(batchCbs, batchParts, bn); bn = 0; }
                break;
            }
            if (b->_nextSubmit < b->_nextPart) b->_nextSubmit = b->_nextPart;
            BOOL stopped = NO;
            while (b->_nextSubmit < b->_parts.count) {
                if (atomic_load(&gsub_inflight) + bn >= cap) { stopped = YES; break; }
                NVMTLSubmissionPart *part = b->_parts[b->_nextSubmit];
                if (![part isKindOfClass:[NVMTLSubmissionPart class]]) { stopped = YES; break; }
                if (part->claimed) { stopped = YES; break; }
                if (nvmtl_ws_scan_pend_blocks(part)) { stopped = YES; break; }
                if (part->waitEvent) {
                    if (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value) { stopped = YES; break; }
                    part->waitFolded = YES; b->_nextSubmit++; nvmtl_evfold_census(&gEvFold, "event waits ordered by the channel (no CPU hold)");
                    continue;
                }
                if (!part->commands.cb) { stopped = YES; break; }
                if (!part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
                    if (!nvmtl_evfold_on() || b->_nextSubmit + 1 >= b->_parts.count) { stopped = YES; break; }
                    [b nvmtlMarkScheduled];
                    if (!b->_legacyKernelStart) b->_legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
                    nvmtl_vk_cmd_abandon(&part->commands);
                    part->aheadEmpty = YES; b->_nextSubmit++;
                    nvmtl_evfold_promise_part(part);
                    nvmtl_evfold_census(&gEvFoldEmpty, "empty split parts retired by the ahead pass");
                    continue;
                }
                nvmtl_prepare_submission_copies(part);
                if (holdHost && part->hasHostCopies) { stopped = YES; break; }
                if (part->commands.in_rp || part->commands.counter_error) {
                    if (bn) { nvmtl_gsub_submit_batch(batchCbs, batchParts, bn); bn = 0; }
                    if (![b nvmtlSubmitAhead]) stopped = YES;
                    break;
                }
                // Advance _nextSubmit only once submitted; avoid duplicating the same part within a single batch.
                BOOL alreadyQueued = NO;
                for (unsigned k = 0; k < bn; k++) {
                    if (batchParts[k] == part) { alreadyQueued = YES; break; }
                }
                if (alreadyQueued) break;
                batchCbs[bn] = b;
                batchParts[bn] = part;
                bn++;
                const BOOL isDisp = nvmtl_ws_cb_is_display(b);
                const BOOL hasMoreParts = (b->_nextSubmit + 1 < b->_parts.count);
                const BOOL hasSignal = (part->signalEvent != nil || part->signals.count > 0);
                if (bn >= NVMTL_SUBMIT_BATCH_MAX || isDisp || hasMoreParts || hasSignal) {
                    nvmtl_gsub_submit_batch(batchCbs, batchParts, bn);
                    bn = 0;
                    if (part->aheadFailed) { stopped = YES; break; }
                    if (isDisp) break;
                } else {
                    break; // single-part CB collected; advance to next CB on this queue
                }
            }
            if (stopped) break;
        }
        if (bn) nvmtl_gsub_submit_batch(batchCbs, batchParts, bn);
    }
}
#include "NVMTLE0Timeline.m"
- (BOOL)nvmtlAdvancePart {
    if (_executionDone) return NO;
    if (_cbError) { [self nvmtlFinishExecution:_cbError]; return YES; }
    if (_nextPart >= _parts.count) { [self nvmtlFinishExecution:nil]; return YES; }
    NVMTLSubmissionPart *part = _parts[_nextPart];
    const uint64_t pickNs = nvmtl_e0_on() ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;   // E0 timeline only
    BOOL ahead;   // claimed under the class lock: the commit-time pass stops at a claimed part
    @synchronized ([NVMTLCommandBuffer class]) { ahead = part->inflight || part->aheadFailed; part->claimed = YES; }
    if (part->waitEvent && !ahead && !part->waitFolded) {
        if (![part->waitEvent respondsToSelector:@selector(signaledValue)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot wait on an event from another backend"}]];
            return YES;
        }
        uint64_t have = ((uint64_t(*)(id,SEL))objc_msgSend)(part->waitEvent,@selector(signaledValue));
        if (have < part->value) { @synchronized ([NVMTLCommandBuffer class]) { part->claimed = NO; } return NO; }
    }
    if (!ahead && part->commands.cb && !part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_vk_cmd_abandon(&part->commands);
        const unsigned long long k = atomic_fetch_add(&gSkipEmpty, 1);
        if (!k || ((k + 1) & 0xFFF) == 0) nvlog("commit: %llu empty submission parts NOT submitted (no encoder, no resources) - each WAS a full submit + wait", k + 1);
    }
    if (part->commands.cb || ahead) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        int result;
        if (part->inflight) result = nvmtl_gsub_finish(part);
        else if (part->aheadFailed) result = part->aheadFailed;
        else {
            nvmtl_prepare_submission_copies(part);
            for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
            nvmtl_ws_scan_pend_inc(self);
            result = nvmtl_vk_submit_wait(&part->commands);
        }
        nvmtl_part_settle(self,part,result);
        if (result == 0) [self nvmtlCollectDeviceTiming:&part->commands];
        BOOL published = result == 0;
        if (published) {
            // the GPU has finished this part: its surfaces' kernel marks are released (nvmtl_ws_part_landed) before the
            // surface work below, which takes the surface's own lock
            NSMutableArray *settled = [NSMutableArray new];
            for (NVMTLTexture *texture in nvmtl_ws_part_landed(self, _nextPart, settled)) {
                BOOL copied = [part->copiedSurfaces containsObject:texture];
                if (!(copied ? nvmtl_hidpi_publish(texture) : [texture nvmtlSurfaceOut])) published=NO;
                else {
#if NVMTL_WS_TRANSFER
                    n36_landed(self,texture);
#endif
                    if (!_busyMarks) continue;
                    NSArray *mark=_busyMarks[nvmtl_surface_writer_key(texture)];
                    if(mark.count==3)((nvr_record *)[(NSMutableData *)mark[2] mutableBytes])->publish=nvct_now();
                    if(mark)nvct_write_event(texture,[mark[1] unsignedLongLongValue],NVCT_PUBLISH);
                }
            }
            if (!nvmtl_ws_publish_settled(settled, self)) published = NO;
            for (NVMTLBuffer *buffer in nvmtl_submission_copies(part->resources, YES)) nvmtl_buffer_sync_out(buffer);
        }
        if (!published) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:result ? @"GPU event segment submission failed" : @"Could not publish event segment writes"}]];
            return YES;
        }
        if (nvmtl_e0_on() && objc_getAssociatedObject(self, nvmtl_e0_key)) nvmtl_e0_part(self, _nextPart, _parts.count, &part->commands, pickNs, ahead, part);
    }
    if (part->signalEvent) {
        if (![part->signalEvent respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(part->signalEvent,@selector(setSignaledValue:),part->value);
    }
    for (NSArray *s in part->signals) {
        id event = s[0];
        if (![event respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(event, @selector(setSignaledValue:), [s[1] unsignedLongLongValue]);
    }
    @synchronized ([NVMTLCommandBuffer class]) { _parts[_nextPart++] = [NSNull null]; }
    if (_nextPart == _parts.count) { nvtrace("COMPLETE cb %p t=%llu", (__bridge void *)self, (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000));
        [self nvmtlFinishExecution:nil]; }
    return YES;
}
- (void)nvmtlSubmitWithEvents {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (_committed) return;
        [self nvmtlReserveQueue];
        // Queue membership is captured at commit. Keep the current allocation snapshot
        // even when the app edits the set while this command is pending on the GPU.
        if (_queue->_residencySets.count) {
            if (!_residencySets) _residencySets = [NSMutableSet new];
            [_residencySets unionSet:_queue->_residencySets];
        }
#if NVMTL_WS_TRANSFER
        if(!_cbError && _readReceipts.count && !n33_submit_ready(self))
            _cbError = [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Incomplete private composition"}];
#endif
        _committed = YES; _commitMarking = YES;
        if (!__atomic_load_n(&_rep, __ATOMIC_ACQUIRE)) __atomic_store_n(&_rep, nvmtl_ep_enter(), __ATOMIC_RELEASE);
        [_completionCondition lock]; _cbstatus = MTLCommandBufferStatusCommitted; [_completionCondition unlock];
        [self nvmtlSealPartWithSignal:nil value:0 restart:NO];
        if (nvmtl_ws_cdcopy_on()) nvmtl_ws_note_display(self, nvmtl_probe_waitcommit);
        else if (nvmtl_probe_waitcommit) nvmtl_ws_note_shown(self);
        nvct_commit(self);
        nvmtl_e0_commit(self, nvmtl_probe_waitcommit);
    }
    // the commit's kernel marks can wait for the accelerator lock, so they go in outside the class lock (see
    // nvmtl_ws_mark_pending). This command buffer is committed and holds its queue reservation, but nothing submits it
    // (_commitMarking stops the submit-ahead pass) or completes it (it is not pending yet) before its marks are in.
    // The queue reservation is sealed and submit-ahead is waiting on _commitMarking.
    // Acquiring a migration pin may wait for an in-progress move, outside the queue lock.
    if (_residencySets.count) {
        _residencySnapshots = [NSMutableArray arrayWithCapacity:_residencySets.count];
        for (NVMTLResidencySet *set in _residencySets) {
            id pins = [set nvmtlPinnedAllocations];
            if (pins) [_residencySnapshots addObject:pins];
        }
    }
#if NVMTL_WS_TRANSFER
    const BOOL rejected=_readReceipts.count && (_cbError || !n34_check_inputs(self));
#endif
    nvmtl_ws_mark_pending(self);
    @synchronized ([NVMTLCommandBuffer class]) {
#if NVMTL_WS_TRANSFER
        if(rejected){
            if(!_cbError)_cbError=[NSError errorWithDomain:MTLCommandBufferErrorDomain
                code:MTLCommandBufferErrorInternal userInfo:@{NSLocalizedDescriptionKey:@"Composition inputs changed"}];
            if(_commitMarking&&!_nextSubmit&&!_nextPart&&!_uncertainReads)n34_rejected(self);
        }
#endif
        _commitMarking = NO;
        nvmtl_surface_register_writes(self);
        nvmtl_busy_mark_commit(self);
        if (!nvmtl_pending_buffers) nvmtl_pending_buffers = [NSMutableArray new];
        [nvmtl_pending_buffers addObject:self];
        nvmtl_pump_buffers();
    }
}
@end

static void nvmtl_pump_buffers_sync(void) {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (nvmtl_pumping) return;
        nvmtl_pumping = YES;
        BOOL progress;
        do {
            progress = NO;
            for (NVMTLCommandBuffer *cb in [nvmtl_pending_buffers copy]) {
                NSMutableArray *reservations = cb->_queue->_reservations;
                while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                    [reservations removeObjectAtIndex:0];
                if (reservations.firstObject != cb->_reservation) continue;
                if ([cb nvmtlAdvancePart]) progress = YES;
                if (cb->_executionDone) {
                    [cb nvmtlReleaseReservation];
                    [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                    [cb nvmtlFinishCallbacks];
                }
            }
        } while (progress);
        nvmtl_pumping = NO;
    }
}

static uint64_t nvmtl_pump_generation;
static BOOL nvmtl_commit_ahead_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_COMMIT_AHEAD"); on = !(e && e[0] == '0');
        nvlog("commit: submit-ahead %s (NVMTL_COMMIT_AHEAD=%s)", on ? "also runs at commit while the worker waits" : "runs on the worker only", e ? e : "unset"); }
    return on;
}
// The commit-time ahead pass submits (host copies in, vkQueueSubmit) with the class lock held. On the committing thread
// that stalled WindowServer's window drags on the 2.3.6 kexts within a few thousand flips (I-069, N-160 against N-166),
// so a commit only asks for a pass and returns; one pass at a time runs on nvmtl.ahead. A request that arrives while a
// pass runs makes it run once more, so no commit is left waiting for the worker.
static atomic_int nvmtl_ahead_state; // 0 idle, 1 running, 2 running and asked again
static void nvmtl_ahead_kick(void) {
    static dispatch_once_t once; static dispatch_queue_t ahead;
    dispatch_once(&once, ^{ ahead = dispatch_queue_create("nvmtl.ahead", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
    if (atomic_exchange(&nvmtl_ahead_state, 2) != 0) return;
    dispatch_async(ahead, ^{
        do {
            atomic_store(&nvmtl_ahead_state, 1);
            @autoreleasepool { @synchronized ([NVMTLCommandBuffer class]) { if (nvmtl_pumping) nvmtl_gsub_ahead_pass(); } }
            int running = 1;
            if (atomic_compare_exchange_strong(&nvmtl_ahead_state, &running, 0)) break;
        } while (1);
    });
}
static void nvmtl_pump_buffers(void) {
    static dispatch_once_t once; static dispatch_queue_t worker;
    const BOOL async = nvmtl_async_commit_on();
    if (async) dispatch_once(&once, ^{ worker = dispatch_queue_create("nvmtl.execution",
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
    if (!async) { nvmtl_vk_clock_refresh(); nvmtl_pump_buffers_sync(); return; }
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_pending_buffers.count) return;
        ++nvmtl_pump_generation;
        const uint64_t batchUs = nvmtl_gsub_ahead_on() ? nvmtl_ws_batch_us() : 0;
        if (batchUs > 0) {
            unsigned unsub = 0;
            BOOL deferrable = NO;
            if (!nvmtl_pumping) {
                deferrable = nvmtl_ws_all_pending_deferrable(&unsub);
            } else {
                // Worker is busy retiring an earlier frame; hold ahead-kick briefly if all newly queued
                // unsubmitted CBs are intermediate non-display passes so they coalesce into one vkQueueSubmit.
                BOOL anyTrigger = NO;
                for (NVMTLCommandBuffer *cb in nvmtl_pending_buffers) {
                    if (cb->_nextSubmit > 0 || cb->_nextPart > 0) continue;
                    if (nvmtl_ws_cb_is_flush_trigger(cb)) { anyTrigger = YES; break; }
                    unsub++;
                }
                deferrable = !anyTrigger && unsub > 0 && unsub < 6;
            }
            if (deferrable) {
                const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (!g_ws_batch_deadline_ns) g_ws_batch_deadline_ns = now + batchUs * 1000ull;
                if (now < g_ws_batch_deadline_ns) {
                    atomic_store_explicit(&g_ws_batch_holding, 1, memory_order_release);
                    if (!g_ws_batch_timer_armed) {
                        g_ws_batch_timer_armed = YES;
                        const uint64_t myGen = ++g_ws_batch_gen;
                        const uint64_t waitNs = g_ws_batch_deadline_ns - now;
                        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)waitNs),
                                       dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                            @synchronized ([NVMTLCommandBuffer class]) {
                                if (myGen != g_ws_batch_gen) return;
                                g_ws_batch_timer_armed = NO;
                                g_ws_batch_deadline_ns = 0;
                                atomic_store_explicit(&g_ws_batch_holding, 0, memory_order_release);
                                nvmtl_pump_buffers();
                            }
                        });
                    }
                    return;
                }
            }
            if (g_ws_batch_deadline_ns || g_ws_batch_timer_armed) {
                g_ws_batch_deadline_ns = 0;
                g_ws_batch_timer_armed = NO;
                g_ws_batch_gen++;
            }
            atomic_store_explicit(&g_ws_batch_holding, 0, memory_order_release);
        }
        if (nvmtl_pumping) {
            // the worker may be blocked on an earlier part; without this the commit is scheduled only after that wait
            if (nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
            return;
        }
        nvmtl_pumping = YES;
        dispatch_async(worker, ^{
            for (;;) { @autoreleasepool {
                nvmtl_vk_clock_refresh();
                NSArray *batch; uint64_t generation;
                @synchronized ([NVMTLCommandBuffer class]) {
                    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                    if (g_ws_batch_timer_armed && g_ws_batch_deadline_ns && now < g_ws_batch_deadline_ns &&
                        nvmtl_ws_all_pending_deferrable(NULL)) {
                        nvmtl_pumping = NO;
                        return;
                    }
                    if (g_ws_batch_deadline_ns || g_ws_batch_timer_armed) {
                        g_ws_batch_deadline_ns = 0;
                        g_ws_batch_timer_armed = NO;
                        g_ws_batch_gen++;
                    }
                    atomic_store_explicit(&g_ws_batch_holding, 0, memory_order_release);
                    if (nvmtl_gsub_ahead_on()) nvmtl_gsub_ahead_pass();
                    batch = [nvmtl_pending_buffers copy]; generation = nvmtl_pump_generation;
                }
                BOOL progress = NO;
                for (NVMTLCommandBuffer *cb in batch) {
                    BOOL eligible;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        NSMutableArray *reservations = cb->_queue->_reservations;
                        while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                            [reservations removeObjectAtIndex:0];
                        eligible = reservations.firstObject == cb->_reservation;
                    }
                    if (!eligible) continue;
                    if ([cb nvmtlAdvancePart]) progress = YES;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        if (cb->_executionDone) {
                            [cb nvmtlReleaseReservation];
                            [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                            [cb nvmtlFinishCallbacks];
                        }
                    }
                }
                @synchronized ([NVMTLCommandBuffer class]) {
                    if (!progress && generation == nvmtl_pump_generation) {
                        nvmtl_pumping = NO; return;
                    }
                }
            } }
        });
    }
}

static uint64_t nvmtl_event_read(NSCondition *condition, uint64_t *storage) {
    [condition lock]; uint64_t value = *storage; [condition unlock]; return value;
}
static void nvmtl_event_signal(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, uint64_t value) {
    NSMutableArray *ready = [NSMutableArray new];
    [condition lock];
    if (value > *storage) *storage = value;
    value = *storage;
    for (NSArray *notification in notifications)
        if ([notification[1] unsignedLongLongValue] <= value) [ready addObject:notification];
    [notifications removeObjectsInArray:ready];
    [condition broadcast]; [condition unlock];
    for (NSArray *notification in ready) {
        MTLSharedEventListener *listener = notification[0];
        MTLSharedEventNotificationBlock block = notification[2];
        dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
    }
    nvmtl_pump_buffers();
}
static void nvmtl_event_notify(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, MTLSharedEventListener *listener,
                              uint64_t wanted, MTLSharedEventNotificationBlock block) {
    if (!listener || !block) return;
    [condition lock]; uint64_t value = *storage;
    if (value < wanted) [notifications addObject:@[listener, @(wanted), [block copy]]];
    [condition unlock];
    if (value >= wanted) dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
}
static BOOL nvmtl_event_wait(NSCondition *condition, uint64_t *storage, uint64_t wanted, uint64_t milliseconds) {
    NSDate *deadline = milliseconds == UINT64_MAX ? nil : [NSDate dateWithTimeIntervalSinceNow:(double)milliseconds / 1000.0];
    [condition lock];
    while (*storage < wanted) {
        if (!milliseconds) break;
        if (deadline) { if (![condition waitUntilDate:deadline]) break; }
        else [condition wait];
    }
    BOOL done = *storage >= wanted; [condition unlock]; return done;
}

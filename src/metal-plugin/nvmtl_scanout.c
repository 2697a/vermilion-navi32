// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/* Our code (Vermilion, RX 7900 XT): WindowServer GPU present through the PhxBringup scanout selectors. Included at the end
   of nvmtl_vk.c (one translation unit with it: uses g_dev, g_queue, the pvk* table, nvmtl_submit_mutex, memtype,
   g_host_align). Diagnostics live in nvmtl_scan_diag.c, included in the middle so the order of definitions is unchanged. */
/*
 * WindowServer GPU present (PhxBringup scanout selectors 9..14, through RADV's radv_darwin_scanout_* exports).
 * The display pipe copied each WindowServer frame on the CPU, and could read one the GPU was still drawing: Apple's
 * family waits for a plane surface's last GPU write before its performTransaction, which never fires on our stack
 * (RE'd 2026-10-25). Here, once WindowServer's swap-preceding command buffer has finished on the GPU, its display
 * surface is copied on the GPU into one of three VRAM slots and HUBP0 flips to that slot at the next vblank, as
 * Cobalt64 does. The display pipe's own copies keep going to the console surface, which is off screen meanwhile.
 * Any failure gives the plane back and leaves this process on the CPU copy for good.
 */
#include <syslog.h>
#include "nvmtl_cd_trace.h"
#include "scan_l10r_spv.h"   /* glslangValidator -V --vn scan_l10r_spv scan_l10r.comp -o scan_l10r_spv.h */
#include "scan_scale_spv.h"  /* glslangValidator -V --vn scan_scale_spv scan_scale.comp -o scan_scale_spv.h */
struct nvmtl_scan_query { uint32_t h_active, v_active, h_total, v_total, pitch_px, hubp_format, sw_mode, otg, refresh_mhz, pix_clk_khz, dcc_en, flags;
                          uint64_t frame_count, console_mc, plane_mc, earliest_mc; uint32_t acquired, plane_w, plane_h, reserved; };
struct nvmtl_scan_slot { uint64_t mc, latched_frame; uint32_t used, flags, presents, latches; };
#define NVMTL_SCANST_FMT10 (1u << 1)   /* kext b149+ (PHXN_SCANST_FMT10): HUBP0 scans ARGB2101010 (10-bit HDR) */
/* An 8-bit BGRA pixel on the 10-bit scan-out: each channel's 8 bits on top of its 10, the top two repeated below, alpha 3.
   PhxAccel has the same function as phxhead::bgraTo2101010 (src/vermilion-accel/accel/phxhead.h) for its CPU copy. Two
   copies on purpose: this plugin is a C unit built without any kext header (it mirrors the kernel ABI above the same
   way), and phxhead.h is C++. Not a licence boundary (both sides are PolyForm Noncommercial). Change both together. */
static inline uint32_t nvmtl_bgra_to_2101010(uint32_t v)
{
    return 0xC0000000u | (((v >> 16) & 0xffu) << 22) | (((v >> 22) & 0x3u) << 20) | (((v >> 8) & 0xffu) << 12) |
           (((v >> 14) & 0x3u) << 10) | ((v & 0xffu) << 2) | ((v >> 6) & 0x3u);
}
struct nvmtl_scan_status { uint32_t acquired, flags, front_slot, pending_slot; uint64_t frame_count, console_mc, plane_mc, earliest_mc;
                           uint64_t presents, latched, replaced, repeats, vupdates, latch_irq, latch_poll, refused, first_latch_ns, last_latch_ns;
                           uint64_t idle_ms, watchdog_restores, storm_trips, geom_refused; struct nvmtl_scan_slot slot[3]; };
static int nvmtl_scan_async_wait_on(void) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_SCANOUT_ASYNC_WAIT");
        env = (e && e[0] == '1') ? 1 : 0;
        nvlog("ws gpu present: async fence wait %s (NVMTL_WS_SCANOUT_ASYNC_WAIT=%s)",
              env ? "ON (3-slot pipelined, non-blocking on nvmtl.execution)" : "OFF (default synchronous)",
              e ? e : "unset");
    }
    if (!env) return 0;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-scanout-async-wait-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return atomic_load_explicit(&off, memory_order_relaxed) ? 0 : 1;
}
static int nvmtl_scan_direct_vram_on(void) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_SCANOUT_DIRECT_VRAM");
        env = (e && e[0] == '1') ? 1 : 0;
        nvlog("ws gpu present: direct GDDR6 scanout %s (NVMTL_WS_SCANOUT_DIRECT_VRAM=%s)",
              env ? "ON (zero PCIe round-trip)" : "OFF (default host import)",
              e ? e : "unset");
    }
    if (!env) return 0;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-scanout-direct-vram-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return atomic_load_explicit(&off, memory_order_relaxed) ? 0 : 1;
}
static int nvmtl_scan_direct_slot_on(void) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_SCANOUT_DIRECT_SLOT");
        env = (e && e[0] == '0') ? 0 : 1;
        nvlog("ws gpu present: direct-to-slot scanout %s (NVMTL_WS_SCANOUT_DIRECT_SLOT=%s)",
              env ? "ON (single submit straight into VRAM slot)" : "OFF (2-stage _scanSrcVram copy)",
              e ? e : "unset");
    }
    if (!env) return 0;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-direct-slot-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return !atomic_load_explicit(&off, memory_order_relaxed) && nvmtl_scan_direct_vram_on();
}
/* Metal43R: per-slot GPU scanout state for two-phase non-blocking fence wait */
static struct {
    int state;                                   /* 0 untried (or retrying), 1 presenting, -1 off for this process */
    int restarts; uint64_t retryAt;              /* restarts after the kernel took the plane back; no try before retryAt (ns) */
    int (*query)(VkDevice, struct nvmtl_scan_query *);
    int (*acquire)(VkDevice, uint64_t *, uint64_t *);
    int (*reg)(VkDevice, VkDeviceMemory, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t *, uint64_t *);
    int (*present)(VkDevice, uint32_t, uint64_t[3]);
    int (*status)(VkDevice, struct nvmtl_scan_status *);
    int (*release)(VkDevice, uint64_t[2]);
    uint32_t w, h, pitch, next, slotId[3];
    uint32_t planeW, planeH, planePitch;         /* the scan-out plane; 3:2 of the surface in the scaled case */
    int scaled;                                  /* the surface is exactly 3/2 of the plane: present via scan_scale.comp */
    VkBuffer slot[3]; VkDeviceMemory slotMem[3];
    VkCommandPool pool; VkCommandBuffer cb[3]; VkFence fence[3];
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline conv, scale; VkDescriptorPool dp; VkDescriptorSet ds[3];   /* l10r -> 8-bit, 3:2 scaled */
    uint8_t slotBusy[3];                         /* 1 while Phase-2 waiter owns cb[k], fence[k], ds[k], slot[k] */
    uint64_t gen;                                /* incremented on off/teardown to invalidate in-flight Phase-2 waiters */
    int tearingDown;
    int pendingRecover;                          /* set on waitQ when plane is lost; drained & torn down once inflightWaits == 0 */
    uint32_t inflightWaits;
    pthread_cond_t drainCv;
    dispatch_queue_t waitQ;
    struct { const void *ref; uint32_t sid; void *base; nvk_buffer buf; uint32_t inflightRefs; } src[8];
    unsigned srcNext;
    struct { const void *owner; uint32_t sid; nvk_buffer buf; uint32_t inflightRefs; } vsrc[4];
    unsigned vsrcNext;
    uint64_t presents, drops, copyUs, vramPresents, directSlotPresents;
    uint64_t waitUs, probeUs, flipUs, lastT, gapBin[5];   /* present split + present-to-present interval buckets (<8, <16, <33, <100, >=100 ms) */
    uint64_t asyncSubmits, asyncDropsBusy;
    dispatch_source_t keepalive;
} g_scan = { .drainCv = PTHREAD_COND_INITIALIZER };
static pthread_mutex_t g_scan_lock = PTHREAD_MUTEX_INITIALIZER;

/* the plane did not match the display surface (a resolution change): retrying, not counted as a loss */
static int g_scan_geom_wait;
/* The plane GPU present first ran at: GPU present runs only while the plane keeps this geometry. The surface may be the
   plane (1x) or its exact 3:2 HiDPI backing (same plane, same slot layout). Why: the XTX machine froze ~0.5 s after a
   switch to 1280x1024, the one place where GPU present could restart at another *plane* size (Linux's pitch equals the
   width there) and the first use of the small slot layout on that card. The cause is not known
   (.agents/findings/2026-11-20-b138-freeze-and-squat-loop.md); a different plane size is still refused. */
static uint32_t g_scan_first_pw, g_scan_first_ph;

static int nvmtl_scan_defer_drain_off(void) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_DEFER_DRAIN_OFF");
        env = (e && e[0] == '1') ? 1 : 0;
        nvlog("ws gpu present: defer catch-up drain %s (NVMTL_WS_DEFER_DRAIN_OFF=%s)",
              env ? "OFF" : "ON", e ? e : "unset");
    }
    if (env == 1) return 1;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-defer-drain-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return atomic_load_explicit(&off, memory_order_relaxed);
}
static int nvmtl_scan_vbl_pace_off(void) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("NVMTL_WS_SCAN_PACE_OFF");
        env = (e && e[0] == '1') ? 1 : 0;
    }
    if (env == 1) return 1;
    static _Atomic uint64_t next_check;
    static _Atomic int off;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= atomic_load_explicit(&next_check, memory_order_relaxed)) {
        atomic_store_explicit(&next_check, now + 1000000000ull, memory_order_relaxed);
        atomic_store_explicit(&off, access("/Library/GPUBundles/nvmtl/ws-scan-pace-off", F_OK) == 0 ? 1 : 0, memory_order_relaxed);
    }
    return atomic_load_explicit(&off, memory_order_relaxed);
}
// A parked item owns only immutable slot pixels and a value ticket. Never
// retain the CB, re-import its IOSurface, or delay the GPU worker for vblank.
// All state here is serialized with slot writes and teardown by g_scan_lock.
static nvcd_frame nvcd_parked;
static uint64_t nvcd_parked_mc;
static uint32_t nvcd_parked_fmt;
static int nvcd_scheduled;
static uint32_t nvcd_consec_deferred;
static int nvcd_parked_catchup_held;
static uint64_t nvcd_parked_hold_until;
static uint64_t nvcd_last_vbl_num, nvcd_last_latch_ns, nvcd_vbl_ns;
static uint64_t nvcd_vbl_cand_ns, nvcd_last_hold_ns, nvcd_sched_gen, nvcd_sched_delay;
static uint64_t nvcd_drain_hits, nvcd_drain_timeouts;
static void nvcd_update_vbl_locked(const struct nvmtl_scan_status *st){
    if(st->last_latch_ns && st->frame_count){
        if(nvcd_last_latch_ns && st->frame_count==nvcd_last_vbl_num+1 && st->last_latch_ns>nvcd_last_latch_ns){
            const uint64_t dt=st->last_latch_ns-nvcd_last_latch_ns;
            if(dt>=6000000ull && dt<=20000000ull){
                if(!nvcd_vbl_ns){
                    nvcd_vbl_ns=dt;
                    nvcd_vbl_cand_ns=0;
                } else if(dt>=(nvcd_vbl_ns*4ull)/5ull && dt<=(nvcd_vbl_ns*6ull)/5ull){
                    nvcd_vbl_ns=(nvcd_vbl_ns*3ull+dt)/4ull;
                    nvcd_vbl_cand_ns=0;
                } else if(nvcd_vbl_cand_ns && dt>=(nvcd_vbl_cand_ns*9ull)/10ull && dt<=(nvcd_vbl_cand_ns*11ull)/10ull){
                    nvcd_vbl_ns=(nvcd_vbl_cand_ns+dt)/2ull;
                    nvcd_vbl_cand_ns=0;
                } else {
                    nvcd_vbl_cand_ns=dt;
                }
            }
        }
        if(st->last_latch_ns!=nvcd_last_latch_ns || st->frame_count!=nvcd_last_vbl_num){
            nvcd_last_vbl_num=st->frame_count;
            nvcd_last_latch_ns=st->last_latch_ns;
        }
    }
}
static void nvcd_cancel_locked(unsigned why){
    nvcd_parked_catchup_held=0;
    nvcd_parked_hold_until=0;
    nvcd_scheduled=0;
    nvcd_sched_delay=0;
    nvcd_sched_gen++;
    if(why==NVCD_RESET){
        nvcd_consec_deferred=0;
        nvcd_last_vbl_num=0;
        nvcd_last_latch_ns=0;
        nvcd_vbl_ns=0;
        nvcd_vbl_cand_ns=0;
        nvcd_last_hold_ns=0;
    }
    if(!nvcd_parked.seq)return;
    nvcd_frame f=nvcd_parked;
    nvcd_parked.seq=0;
    nvcd_finish(&f,why);
}
static void nvmtl_scan_off_locked(const char *why)
{
    g_scan.gen++;
    nvcd_cancel_locked(NVCD_RESET);
    nvcd_reset(); // delayed callbacks from this acquisition cannot restart the plane
    if (g_scan.state == 1 && g_scan.release) { uint64_t o[2] = { 0, 0 }; g_scan.release(g_dev, o);
        nvlog("ws gpu present: OFF (%s) - plane back on the console (restore %s), %llu presents, %llu dropped", why, o[0] ? "verified" : "NOT verified",
              (unsigned long long)g_scan.presents, (unsigned long long)g_scan.drops); }
    else nvlog("ws gpu present: OFF (%s)", why);
    if (g_scan.keepalive) { dispatch_source_cancel(g_scan.keepalive); g_scan.keepalive = NULL; }
    g_scan.state = -1;
}

/* Everything nvmtl_scan_start_locked made, after the plane was given back: the slot BOs must be freed before the next
   acquire (freeing a slot BO while a new acquisition holds the plane would release that one). Any in-flight Phase-2
   waiters are drained first with g_scan_lock released by pthread_cond_wait. */
static void nvmtl_scan_teardown_locked(void)
{
    g_scan.gen++;
    g_scan.tearingDown = 1;
    nvcd_cancel_locked(NVCD_RESET);
    while (g_scan.inflightWaits > 0)
        pthread_cond_wait(&g_scan.drainCv, &g_scan_lock);
    for (int k = 0; k < 3; k++) {
        if (g_scan.cb[k] && g_scan.pool) pvkFreeCommandBuffers(g_dev, g_scan.pool, 1, &g_scan.cb[k]);
        if (g_scan.fence[k]) pvkDestroyFence(g_dev, g_scan.fence[k], NULL);
        g_scan.cb[k] = VK_NULL_HANDLE; g_scan.fence[k] = VK_NULL_HANDLE; g_scan.ds[k] = VK_NULL_HANDLE;
        g_scan.slotBusy[k] = 0;
    }
    if (g_scan.pool) pvkDestroyCommandPool(g_dev, g_scan.pool, NULL);
    if (g_scan.conv) pvkDestroyPipeline(g_dev, g_scan.conv, NULL);
    if (g_scan.scale) pvkDestroyPipeline(g_dev, g_scan.scale, NULL);
    if (g_scan.pl) pvkDestroyPipelineLayout(g_dev, g_scan.pl, NULL);
    if (g_scan.dp) pvkDestroyDescriptorPool(g_dev, g_scan.dp, NULL);
    if (g_scan.dsl) pvkDestroyDescriptorSetLayout(g_dev, g_scan.dsl, NULL);
    for (int k = 0; k < 3; k++) {
        if (g_scan.slot[k]) pvkDestroyBuffer(g_dev, g_scan.slot[k], NULL);
        if (g_scan.slotMem[k]) pvkFreeMemory(g_dev, g_scan.slotMem[k], NULL);
        g_scan.slot[k] = VK_NULL_HANDLE; g_scan.slotMem[k] = VK_NULL_HANDLE; g_scan.slotId[k] = 0;
    }
    for (int i = 0; i < 8; i++) {
        if (g_scan.src[i].buf.buf) nvmtl_vk_buffer_destroy(&g_scan.src[i].buf);
        if (g_scan.src[i].ref) CFRelease(g_scan.src[i].ref);
        memset(&g_scan.src[i], 0, sizeof g_scan.src[i]);
    }
    for (int i = 0; i < 4; i++) {
        if (g_scan.vsrc[i].owner) CFRelease(g_scan.vsrc[i].owner);
        memset(&g_scan.vsrc[i], 0, sizeof g_scan.vsrc[i]);
    }
    g_scan.pool = VK_NULL_HANDLE; g_scan.conv = VK_NULL_HANDLE; g_scan.scale = VK_NULL_HANDLE;
    g_scan.scaled = 0; g_scan.planeW = g_scan.planeH = g_scan.planePitch = 0;
    g_scan.pl = VK_NULL_HANDLE; g_scan.dp = VK_NULL_HANDLE; g_scan.dsl = VK_NULL_HANDLE;
    g_scan.next = 0; g_scan.lastT = 0;
    g_scan.tearingDown = 0;
    g_scan.pendingRecover = 0;
}
/* The kernel gave the plane back to the console (its watchdog: HUBP0 pointed elsewhere, as at the login-session switch,
   or 5 s without a call). That used to end GPU present for the life of WindowServer, so after login the desktop ran on
   the CPU copy (2026-10-26). Now everything is torn down and acquired again 2 s later, up to 50 times per process. */
static void nvmtl_scan_lose_from_waitq_locked(const char *why, const struct nvmtl_scan_status *st);
static void nvmtl_scan_lost_locked(const char *why, const struct nvmtl_scan_status *st)
{
    if (g_scan.inflightWaits > 0) { nvmtl_scan_lose_from_waitq_locked(why, st); return; }
    if (st) nvlog("ws gpu present: plane lost (%s) - kernel: acquired %u, watchdog restores %llu, idle %llu ms, plane 0x%llx console 0x%llx, refused %llu",
                  why, st->acquired, (unsigned long long)st->watchdog_restores, (unsigned long long)st->idle_ms,
                  (unsigned long long)st->plane_mc, (unsigned long long)st->console_mc, (unsigned long long)st->refused);
    nvmtl_scan_off_locked(why);
    nvmtl_scan_teardown_locked();
    if (g_scan.restarts < 50) { g_scan.state = 0; g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull; }
}
/* Deadlock-free plane-loss path for blocks running ON serial g_scan.waitQ:
   never wait on drainCv while inflightWaits includes this block (or jobs queued behind us on waitQ).
   Instead stop new submissions immediately and let async_done tear down + schedule 2s recovery once inflightWaits == 0. */
static void nvmtl_scan_lose_from_waitq_locked(const char *why, const struct nvmtl_scan_status *st)
{
    if (st) nvlog("ws gpu present: plane lost on waitQ (%s) - kernel: acquired %u, watchdog restores %llu, idle %llu ms, plane 0x%llx console 0x%llx, refused %llu",
                  why, st->acquired, (unsigned long long)st->watchdog_restores, (unsigned long long)st->idle_ms,
                  (unsigned long long)st->plane_mc, (unsigned long long)st->console_mc, (unsigned long long)st->refused);
    nvmtl_scan_off_locked(why);
    g_scan.pendingRecover = 1;
}

/* the kernel restores the console after 5 s without a call: an idle desktop presents nothing, so Status keeps it */
#include <errno.h>
// Status clears the output even on a failed request. Re-read once on
// contention only. Never use output from a failed ownership check.
static int nvmtl_scan_owned_core_locked(struct nvmtl_scan_status *st, const char *origin, int fromWaitQ)
{
    memset(st,0,sizeof *st);
    int rc=g_scan.status(g_dev,st);
    if (rc==-EBUSY) {
        memset(st,0,sizeof *st);
        rc=g_scan.status(g_dev,st);
        static unsigned retries;
        if (++retries<=8 || !(retries%256))
            nvlog("ws gpu present: %s status busy retry=%u rc=%d acquired=%d",origin,retries,rc,rc?-1:(int)st->acquired);
    }
    if (rc) {
        nvlog("ws gpu present: %s status failed rc=%d ownership unknown",origin,rc);
        if (fromWaitQ) nvmtl_scan_lose_from_waitq_locked("status unavailable",NULL);
        else nvmtl_scan_lost_locked("status unavailable",NULL);
        return 0;
    }
    if (!st->acquired) {
        if (fromWaitQ) nvmtl_scan_lose_from_waitq_locked("the plane was taken back",st);
        else nvmtl_scan_lost_locked("the plane was taken back",st);
        return 0;
    }
    return 1;
}
static int nvmtl_scan_owned_locked(struct nvmtl_scan_status *st, const char *origin)
{
    return nvmtl_scan_owned_core_locked(st, origin, 0);
}
static void nvmtl_scan_keepalive(void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&g_scan_lock);
    if (g_scan.state==1) {
        struct nvmtl_scan_status st;
        (void)nvmtl_scan_owned_locked(&st,"keepalive");
    }
    pthread_mutex_unlock(&g_scan_lock);
}

static int nvmtl_scan_start_locked(uint32_t w, uint32_t h, uint32_t pitch)
{
    g_scan.query = dlsym(g_lib, "radv_darwin_scanout_query"); g_scan.acquire = dlsym(g_lib, "radv_darwin_scanout_acquire");
    g_scan.reg = dlsym(g_lib, "radv_darwin_scanout_register"); g_scan.present = dlsym(g_lib, "radv_darwin_scanout_present");
    g_scan.status = dlsym(g_lib, "radv_darwin_scanout_status"); g_scan.release = dlsym(g_lib, "radv_darwin_scanout_release");
    if (!g_scan.query || !g_scan.acquire || !g_scan.reg || !g_scan.present || !g_scan.status || !g_scan.release) { nvmtl_scan_off_locked("no scanout exports in the ICD"); return -1; }
    struct nvmtl_scan_query q;
    int r = g_scan.query(g_dev, &q);
    const int exact = !r && q.plane_w == w && q.plane_h == h && q.pitch_px * 4 == pitch;
    /* HiDPI: WindowServer composites 3840x2160 onto the 2560x1440 plane; present that with scan_scale.comp (exact 3:2) */
    const int scaled = !exact && !r && 2ull * w == 3ull * q.plane_w && 2ull * h == 3ull * q.plane_h;
    if (!exact && !scaled) {
        /* The plane may follow later (a resolution change: the kext's pitch is Linux's, wider than WindowServer's rows
           below 1440p, so those modes run on the CPU copy). Not off for the session: query again in 2 s (cheap). */
        static unsigned said; if (said++ < 8) nvlog("ws gpu present: plane %ux%u pitch %u vs surface %ux%u pitch %u (query %d) - CPU copy, trying again in 2 s",
                                                    q.plane_w, q.plane_h, q.pitch_px * 4, w, h, pitch, r);
        g_scan_geom_wait = 1;   /* these retries are not plane losses: they do not count toward the 50 restarts */
        g_scan.state = 0; g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull; return -1; }
    if (g_scan_first_pw && ((uint32_t)q.plane_w != g_scan_first_pw || (uint32_t)q.plane_h != g_scan_first_ph)) {
        static unsigned saidSize; if (saidSize++ < 8) nvlog("ws gpu present: plane %ux%u is not the first plane %ux%u - CPU copy (b139: GPU present runs on the first plane only)",
                                                            q.plane_w, q.plane_h, g_scan_first_pw, g_scan_first_ph);
        g_scan_geom_wait = 1;
        g_scan.state = 0; g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull; return -1; }
    g_scan_geom_wait = 0;
    uint64_t console = 0, frame = 0;
    if ((r = g_scan.acquire(g_dev, &console, &frame))) { nvlog("ws gpu present: acquire -> %d (debug.phxscan=1 and debug.phxfb_flip=0 needed)", r);
        /* transient busy (console flip pending or early boot race): retry 2 s later up to 50 times */
        if (g_scan.restarts < 50) { g_scan.restarts++; g_scan.state = 0; g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull; return -1; }
        g_scan.state = -1; return -1; }
    g_scan.state = 1;
    if (!g_scan_first_pw) { g_scan_first_pw = q.plane_w; g_scan_first_ph = q.plane_h; }
    g_scan.scaled = scaled ? 1 : 0;
    g_scan.planeW = q.plane_w; g_scan.planeH = q.plane_h; g_scan.planePitch = q.pitch_px * 4;
    /* the slot is the plane (both the exact and the 3:2 surface of this plane have this row layout) */
    const uint32_t slotPitch = g_scan.planePitch;
    const uint32_t slotW = g_scan.planeW;
    const uint32_t slotH = g_scan.planeH;
    const VkDeviceSize size = (VkDeviceSize)slotPitch * slotH;
    for (int k = 0; k < 3; k++) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                   VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        if (pvkCreateBuffer(g_dev, &bci, NULL, &g_scan.slot[k]) != VK_SUCCESS) { nvmtl_scan_off_locked("slot vkCreateBuffer failed"); return -1; }
        VkMemoryRequirements mr; pvkGetBufferMemoryRequirements(g_dev, g_scan.slot[k], &mr);
        const int mt = memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)(mt < 0 ? 0 : mt) };
        if (mt < 0 || pvkAllocateMemory(g_dev, &mai, NULL, &g_scan.slotMem[k]) != VK_SUCCESS || pvkBindBufferMemory(g_dev, g_scan.slot[k], g_scan.slotMem[k], 0) != VK_SUCCESS) {
            nvmtl_scan_off_locked("slot memory failed"); return -1; }
        uint64_t mc = 0;
        if ((r = g_scan.reg(g_dev, g_scan.slotMem[k], 0, slotPitch, slotW, slotH, &g_scan.slotId[k], &mc))) { nvlog("ws gpu present: register %d -> %d", k, r);
            nvmtl_scan_off_locked("slot register failed"); return -1; }
    }
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_qfam };
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 3 };
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    if (pvkCreateCommandPool(g_dev, &cpci, NULL, &g_scan.pool) != VK_SUCCESS) { nvmtl_scan_off_locked("command pool failed"); return -1; }
    cbai.commandPool = g_scan.pool;
    if (pvkAllocateCommandBuffers(g_dev, &cbai, g_scan.cb) != VK_SUCCESS) {
        nvmtl_scan_off_locked("command buffer failed"); return -1; }
    for (int k = 0; k < 3; k++) {
        if (pvkCreateFence(g_dev, &fci, NULL, &g_scan.fence[k]) != VK_SUCCESS) {
            nvmtl_scan_off_locked("fence failed"); return -1; }
        g_scan.slotBusy[k] = 0;
    }
    {   /* the l10r conversion pipeline: two storage buffers (surface, slot) and the pixel count / format as push constants */
        VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof scan_l10r_spv, scan_l10r_spv };
        VkShaderModule sm = VK_NULL_HANDLE;
        VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
                                              { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
        VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, b };
        VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 20 };
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 };
        VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 3, 1, &ps };
        int ok = pvkCreateShaderModule(g_dev, &smci, NULL, &sm) == VK_SUCCESS && pvkCreateDescriptorSetLayout(g_dev, &dslci, NULL, &g_scan.dsl) == VK_SUCCESS;
        if (ok) { VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_scan.dsl, 1, &pcr };
                  ok = pvkCreatePipelineLayout(g_dev, &plci, NULL, &g_scan.pl) == VK_SUCCESS; }
        if (ok) { VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL }, g_scan.pl, VK_NULL_HANDLE, 0 };
                  ok = pvkCreateComputePipelines(g_dev, VK_NULL_HANDLE, 1, &cpci, NULL, &g_scan.conv) == VK_SUCCESS; }
        if (ok) ok = pvkCreateDescriptorPool(g_dev, &dpci, NULL, &g_scan.dp) == VK_SUCCESS;
        if (ok) { VkDescriptorSetLayout dsls[3] = { g_scan.dsl, g_scan.dsl, g_scan.dsl };
                  VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_scan.dp, 3, dsls };
                  ok = pvkAllocateDescriptorSets(g_dev, &dsai, g_scan.ds) == VK_SUCCESS; }
        if (ok) {   /* the 3:2 scaled pipeline shares the layout (both shaders: surface in, slot out); built even when the
                       first surface is exact, since swap commits can mix the plane's two geometries in one session */
            VkShaderModule ssm = VK_NULL_HANDLE;
            VkShaderModuleCreateInfo ssci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof scan_scale_spv, scan_scale_spv };
            ok = pvkCreateShaderModule(g_dev, &ssci, NULL, &ssm) == VK_SUCCESS;
            if (ok) { VkComputePipelineCreateInfo scpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                          { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, ssm, "main", NULL }, g_scan.pl, VK_NULL_HANDLE, 0 };
                      ok = pvkCreateComputePipelines(g_dev, VK_NULL_HANDLE, 1, &scpci, NULL, &g_scan.scale) == VK_SUCCESS; }
            if (ssm) pvkDestroyShaderModule(g_dev, ssm, NULL); }
        if (sm) pvkDestroyShaderModule(g_dev, sm, NULL);
        if (!ok) { nvmtl_scan_off_locked("the ws gpu present pipelines would not build"); return -1; }
    }
    if (!g_scan.waitQ)
        g_scan.waitQ = dispatch_queue_create("nvmtl.ws.present",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    g_scan.w = w; g_scan.h = h; g_scan.pitch = pitch;
    g_scan.keepalive = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (g_scan.keepalive) { dispatch_source_set_timer(g_scan.keepalive, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), NSEC_PER_SEC, NSEC_PER_SEC / 10);
        dispatch_set_context(g_scan.keepalive, NULL); dispatch_source_set_event_handler_f(g_scan.keepalive, nvmtl_scan_keepalive); dispatch_resume(g_scan.keepalive); }
    if (g_scan.scaled) nvlog("ws gpu present: ON - %ux%u scaled to %ux%u (3:2 compute), console MC 0x%llx, three VRAM slots registered",
                             w, h, g_scan.planeW, g_scan.planeH, (unsigned long long)console);
    else nvlog("ws gpu present: ON - %ux%u, console MC 0x%llx, three VRAM slots registered", w, h, (unsigned long long)console);
    return 0;
}

#include "nvmtl_scan_diag.c"
static unsigned nvcd_latch_action(const struct nvmtl_scan_status *st,unsigned slot,int late){
    if(slot>=3)return NVCD_SLOT_CHANGED;
    return nvcd_slot_action(st->front_slot,st->pending_slot,slot,st->slot[slot].used,st->slot[slot].flags,late);
}
// Single outstanding callback. Never schedule a new task per incoming frame.
static void nvcd_retry_locked(void);
static void nvcd_schedule_delay_locked(uint64_t delay_ns){
    if(delay_ns<200000ull)delay_ns=200000ull;
    if(nvcd_scheduled && delay_ns>=nvcd_sched_delay)return;
    nvcd_scheduled=1;
    nvcd_sched_delay=delay_ns;
    const uint64_t gen=++nvcd_sched_gen;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,(int64_t)delay_ns),
                   dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE,0),^{
        pthread_mutex_lock(&g_scan_lock);
        if(gen==nvcd_sched_gen){
            nvcd_scheduled=0;
            nvcd_sched_delay=0;
            nvcd_retry_locked();
        }
        pthread_mutex_unlock(&g_scan_lock);
    });
}
static void nvcd_schedule_for_vbl_locked(const struct nvmtl_scan_status *st){
    if(nvmtl_scan_vbl_pace_off()){ nvcd_schedule_delay_locked(200000ull); return; }
    uint64_t delay=500000ull;
    if(st && st->last_latch_ns && nvcd_vbl_ns>=4000000ull && nvcd_vbl_ns<=25000000ull){
        const uint64_t now_t=nvcd_time();
        if(st->last_latch_ns<=now_t && (now_t-st->last_latch_ns)<nvcd_vbl_ns){
            const uint64_t next_vbl=st->last_latch_ns+nvcd_vbl_ns;
            if(next_vbl>now_t+700000ull){
                delay=next_vbl-now_t-450000ull;
                if(delay>5000000ull)delay=5000000ull;
            } else {
                delay=250000ull;
            }
        }
    }
    nvcd_schedule_delay_locked(delay);
}
static void nvcd_retry_locked(void){
    if(!nvcd_parked.seq)return;
    if(g_scan.state!=1){nvcd_cancel_locked(NVCD_RESET);return;}
    struct nvmtl_scan_status st;
    if(!nvmtl_scan_owned_locked(&st,"latch"))return; // loss cancels the ticket
    nvcd_update_vbl_locked(&st);
    unsigned act=nvcd_latch_action(&st,nvcd_parked.slot,nvcd_time()-nvcd_parked.ready>=16000000ull);
    if(st.slot[nvcd_parked.slot].mc!=nvcd_parked_mc ||
       ((st.flags^nvcd_parked_fmt)&NVMTL_SCANST_FMT10))act=NVCD_SLOT_CHANGED;
    if(act==NVCD_DEFER){nvcd_schedule_for_vbl_locked(&st);return;}
    if(act){nvcd_cancel_locked(act);return;}
    const uint64_t now_t=nvcd_time();
    if(!nvmtl_scan_defer_drain_off() && nvcd_consec_deferred>=2 &&
       nvcd_vbl_ns>=7500000ull && nvcd_vbl_ns<=20000000ull &&
       now_t>=nvcd_parked.ready && (now_t-nvcd_parked.ready)<14500000ull){
        if(!nvcd_parked_catchup_held){
            const uint64_t margin_ns=1400000ull;
            const uint64_t vbl_base=(st.last_latch_ns && st.last_latch_ns<=now_t &&
                                     (now_t-st.last_latch_ns)<1000000ull)
                                    ? st.last_latch_ns : now_t;
            uint64_t hold_ns=(nvcd_vbl_ns>margin_ns)?(nvcd_vbl_ns-margin_ns):((nvcd_vbl_ns*80ull)/100ull);
            if(hold_ns>13000000ull)hold_ns=13000000ull;
            uint64_t deadline=vbl_base+hold_ns;
            const uint64_t max_age_deadline=nvcd_parked.ready+14500000ull;
            if(deadline>max_age_deadline)deadline=max_age_deadline;
            if(deadline>now_t+200000ull){
                nvcd_parked_catchup_held=1;
                nvcd_parked_hold_until=deadline;
                nvcd_last_hold_ns=deadline-now_t;
                nvcd_schedule_delay_locked(deadline-now_t);
                return;
            }
        } else if(now_t<nvcd_parked_hold_until){
            nvcd_schedule_delay_locked(nvcd_parked_hold_until-now_t);
            return;
        } else {
            nvcd_drain_timeouts++;
            if(nvcd_drain_timeouts<=4 || (nvcd_drain_timeouts & (nvcd_drain_timeouts-1))==0 || (nvcd_drain_timeouts%256)==0)
                syslog(LOG_NOTICE,"NVMTL: ws defer catch-up: timeout #%llu (drains=%llu vbl=%.2f ms hold=%.2f ms)",
                       (unsigned long long)nvcd_drain_timeouts,(unsigned long long)nvcd_drain_hits,
                       nvcd_vbl_ns/1e6,nvcd_last_hold_ns/1e6);
        }
    }
    nvcd_parked_catchup_held=0;
    nvcd_parked_hold_until=0;
    nvcd_frame f=nvcd_parked;nvcd_parked.seq=0;
    // Source writes after the fence cannot modify this private copy.
    // Only an accepted newer frame, a slot write or teardown can retire it.
    pthread_mutex_lock(&nvcd_mu);
    int retired=f.seq<=nvcd_state.accepted || f.seq<=nvcd_state.reset;
    pthread_mutex_unlock(&nvcd_mu);
    if(retired){nvcd_finish(&f,NVCD_OLDER);return;}
    uint64_t o[3];f.pending_at_flip=st.pending_slot;f.flip=nvcd_time();
    int rc=g_scan.present(g_dev,f.slot,o);
    f.end=nvcd_time();nvcd_publish(&f,rc);
    nvcd_finish(&f,rc?NVCD_REFUSED:NVCD_OK);
    if(rc)nvmtl_scan_lost_locked("latch refused",&st);
    else {g_scan.presents++;g_scan.lastT=f.end;}
}

/* `base` is the display surface's own pages (WindowServer's process), `sid` its IOSurface id, `ref` the IOSurfaceRef (the
   cache retains it); call once the GPU work that
   drew the frame has finished. 0 presented, 1 dropped (no free slot), -1 off (the caller keeps the CPU copy's safeguards). */
int nvmtl_vk_scanout_present(const void *ref, uint32_t sid, void *base, uint32_t w, uint32_t h, uint32_t pitch, int l10r)
{
    return nvmtl_vk_scanout_tracked(ref,sid,base,w,h,pitch,l10r,NULL);
}
int nvmtl_vk_scanout_tracked(const void *ref,uint32_t sid,void *base,uint32_t w,uint32_t h,uint32_t pitch,int l10r,nvcd_frame *f)
{
    return nvmtl_vk_scanout_tracked_vram(ref,sid,base,w,h,pitch,l10r,NULL,NULL,f);
}
int nvmtl_vk_scanout_tracked_vram(const void *ref,uint32_t sid,void *base,uint32_t w,uint32_t h,uint32_t pitch,int l10r,
                                  const nvk_buffer *directBuf,const void *directOwner,nvcd_frame *f)
{
    if(f){
        f->enter=nvcd_time(); f->width=w; f->height=h; f->reason=NVCD_OFF;
        if(!f->done || f->sid!=sid || !ref || !base){nvcd_finish(f,NVCD_INVALID);return 1;}
    }
    if (nvmtl_vk_init() || !g_lib) { if(f)nvcd_finish(f,NVCD_OFF); return -1; }
    pthread_mutex_lock(&g_scan_lock);
    int ret = -1;
    if (g_scan.tearingDown) { if (f) f->reason = NVCD_RESET; goto out; }
    if(f){
        f->locked=nvcd_time();
        if(nvcd_stale(f) || nvcd_coalesce(f)){ret=1;goto out;}
    }
    /* M7 S4b head gate (nvmtl_headmap_gate.c), before the start and geometry checks: another head's surface must never
       start the plane or trip "the display surface changed size" */
    { const int g = nvmtl_hm_gate_present(sid);
      if (g < 0) { nvmtl_scan_off_locked("head map stall"); goto out; }
      if (g == 0) { if(f)f->reason=NVCD_HEAD; ret = 1; goto out; } }
    if (g_scan.state == 0 && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= g_scan.retryAt) {
        if (g_scan.retryAt && !g_scan_geom_wait) { g_scan.restarts++; nvlog("ws gpu present: restart %d after the plane was lost", g_scan.restarts); }
        nvmtl_scan_start_locked(w, h, pitch);
    }
    if (g_scan.state != 1) goto out;
    /* The swap commits of a HiDPI session mix two surface geometries for this one plane: WindowServer's exact-3:2
       backing (scaled here) and, from CoreDisplay, display-sized surfaces (exact copy). Both are complete frames for
       the plane, so each present is classified by its own geometry. Anything else (a capture stream's 3200x1376
       surface, say) is not a frame this plane can show: skip it, the session stays ours and the next display-surface
       commit presents normally; a real plane change is handled by the kernel watchdog and the next start. */
    int scaled_now = 0;
    const int exact_now = w == g_scan.planeW && h == g_scan.planeH && pitch == g_scan.planePitch;
    if (!exact_now) {
        if (2ull * w == 3ull * g_scan.planeW && 2ull * h == 3ull * g_scan.planeH) scaled_now = 1;
        else {
            if(f)f->reason=NVCD_GEOM;
            g_scan.drops++;
            { static unsigned said; if (said++ < 8) nvlog("ws gpu present: surface %u %ux%u pitch %u is neither the %ux%u plane nor its 3:2 backing - skipped",
                                                          sid, w, h, pitch, g_scan.planeW, g_scan.planeH); }
            ret = 1; goto out; } }
    { static int lastG = -1; const int g = scaled_now + 1;
      if (g != lastG) { lastG = g; nvlog("ws gpu present: swap commit surface %ux%u pitch %u on the %ux%u plane - %s", w, h, pitch,
                                         g_scan.planeW, g_scan.planeH, scaled_now ? "3:2 compute" : "exact copy"); } }
    nvk_buffer *src = NULL;
    int srcIdx = -1;
    int srcIsVram = 0;
    /* Metal44R: direct GDDR6 source buffer (zero PCIe readback when NVMTL_WS_SCANOUT_DIRECT_VRAM=1). */
    if (directBuf && directBuf->buf && directOwner && nvmtl_scan_direct_vram_on() &&
        directBuf->size >= (size_t)pitch * h) {
        for (unsigned i = 0; i < 4; i++) {
            if (g_scan.vsrc[i].owner == directOwner && g_scan.vsrc[i].sid == sid &&
                g_scan.vsrc[i].buf.buf == directBuf->buf) {
                src = &g_scan.vsrc[i].buf; srcIdx = (int)i; srcIsVram = 1; break;
            }
        }
        if (!src) {
            int pick = -1;
            for (unsigned n = 0; n < 4; n++) {
                const unsigned cand = (g_scan.vsrcNext + n) % 4;
                if (g_scan.vsrc[cand].inflightRefs == 0) { pick = (int)cand; g_scan.vsrcNext = cand + 1; break; }
            }
            if (pick >= 0) {
                const unsigned i = (unsigned)pick;
                if (g_scan.vsrc[i].owner) CFRelease(g_scan.vsrc[i].owner);
                g_scan.vsrc[i].owner = CFRetain(directOwner);
                g_scan.vsrc[i].sid = sid;
                g_scan.vsrc[i].buf = *directBuf;
                g_scan.vsrc[i].inflightRefs = 0;
                src = &g_scan.vsrc[i].buf; srcIdx = (int)i; srcIsVram = 1;
                g_scan.vramPresents++;
            }
        } else {
            g_scan.vramPresents++;
        }
    }
    /* WindowServer frees its BGRA display surfaces and makes l10r ones that can get the same id at the same address.
       An entry matched by id and address alone then kept the old import: the freed surface's pages, still wired, so
       the slot showed its last BGRA frame read as l10r (red bands, 2026-10-25 14:05). The cache holds a reference to
       each surface, so none of them is freed (and its id or address reused) while its import is cached. */
    if (!src) for (unsigned i = 0; i < 8; i++) {
        if (!g_scan.src[i].buf.buf || g_scan.src[i].sid != sid || g_scan.src[i].base != base) continue;
        if (g_scan.src[i].ref == ref) { src = &g_scan.src[i].buf; srcIdx = (int)i; break; }
        /* Never destroy an import buffer while an async Phase-2 copy still reads it. */
        if (g_scan.src[i].inflightRefs > 0) continue;
        static unsigned said; if (said++ < 8) nvlog("ws gpu present: surface %u at %p is a NEW surface with a cached id and address - old import dropped", sid, base);
        nvmtl_vk_buffer_destroy(&g_scan.src[i].buf);
        if (g_scan.src[i].ref) CFRelease(g_scan.src[i].ref);
        memset(&g_scan.src[i], 0, sizeof g_scan.src[i]);
    }
    if (!src) {
        int pick = -1;
        for (unsigned n = 0; n < 8; n++) {
            const unsigned cand = (g_scan.srcNext + n) % 8;
            if (g_scan.src[cand].inflightRefs == 0) { pick = (int)cand; g_scan.srcNext = cand + 1; break; }
        }
        if (pick < 0) { if (f) f->reason = NVCD_BUSY; g_scan.drops++; ret = 1; goto out; }
        const unsigned i = (unsigned)pick;
        if (g_scan.src[i].buf.buf) nvmtl_vk_buffer_destroy(&g_scan.src[i].buf);
        if (g_scan.src[i].ref) CFRelease(g_scan.src[i].ref);
        memset(&g_scan.src[i], 0, sizeof g_scan.src[i]);
        const size_t bytes = ((size_t)pitch * h + g_host_align - 1) & ~(size_t)(g_host_align - 1);
        if (nvmtl_vk_buffer_import_host(base, bytes, &g_scan.src[i].buf)) { nvmtl_scan_off_locked("the display surface would not import"); goto out; }
        g_scan.src[i].sid = sid; g_scan.src[i].base = base; g_scan.src[i].ref = ref ? CFRetain(ref) : NULL;
        src = &g_scan.src[i].buf; srcIdx = (int)i;
    }
    struct nvmtl_scan_status st;
    if (!nvmtl_scan_owned_locked(&st,"frame")) goto out;
    nvcd_update_vbl_locked(&st);
    if(f){
        f->vbl=st.frame_count; f->presents=st.presents; f->latched=st.latched;
        f->replaced=st.replaced; f->front=st.front_slot; f->pending=st.pending_slot;
    }
    /* 10-bit HDR: with HUBP0 on ARGB2101010 an l10r surface goes to the slot as it is (MPCC0 blends with global alpha:
       l10r's top two bits are not used) and a BGRA one is widened; the 8-bit scan-out narrows l10r (scan_l10r.comp) */
    const int fmt10 = (st.flags & NVMTL_SCANST_FMT10) != 0;
    { static int lastFmt10 = -1;
      if (fmt10 != lastFmt10) { nvlog("ws gpu present: scan-out %s, surface %s", fmt10 ? "ARGB2101010 (10-bit HDR)" : "ARGB8888",
                                      l10r ? "l10r" : "BGRA"); lastFmt10 = fmt10; } }
    uint32_t k = UINT32_MAX;
    for (uint32_t n = 0; n < 3 && k == UINT32_MAX; n++) { const uint32_t c = (g_scan.next + n) % 3; const unsigned id=g_scan.slotId[c];
        if(id<3 && !g_scan.slotBusy[c] && st.slot[id].used && (st.slot[id].flags&7u)==4u &&
           st.front_slot!=id && st.pending_slot!=id && !(nvcd_parked.seq && nvcd_parked.slot==id))k=c; }
    if (k == UINT32_MAX) {
        if (g_scan.slotBusy[0] || g_scan.slotBusy[1] || g_scan.slotBusy[2]) g_scan.asyncDropsBusy++;
        if(f)f->reason=NVCD_BUSY; g_scan.drops++; nvmtl_e0("D sid %u dropped", sid); ret = 1; goto out;
    }
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if(f && nvcd_stale(f)){ret=1;goto out;}
    nvmtl_e0("P sid %u present %llu slot %u", sid, (unsigned long long)g_scan.presents, k);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    /* a fresh command buffer per frame (the loader table has no vkResetCommandBuffer); slotBusy[k]==0 guarantees the last one finished */
    if (g_scan.cb[k]) pvkFreeCommandBuffers(g_dev, g_scan.pool, 1, &g_scan.cb[k]);
    g_scan.cb[k] = VK_NULL_HANDLE;
    { VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_scan.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
      if (pvkAllocateCommandBuffers(g_dev, &cbai, &g_scan.cb[k]) != VK_SUCCESS) { g_scan.cb[k] = VK_NULL_HANDLE; nvmtl_scan_off_locked("command buffer failed"); goto out; } }
    VkCommandBuffer curCb = g_scan.cb[k];
    VkDescriptorSet curDs = g_scan.ds[k];
    VkFence curFence = g_scan.fence[k];
    pvkBeginCommandBuffer(curCb, &bi);
    VkMemoryBarrier before = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT };
    pvkCmdPipelineBarrier(curCb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, NULL, 0, NULL);
    if (scaled_now) {
        if (fmt10) {
            /* A 10-bit HDR scan-out (HUBP0 on ARGB2101010) gets no scaled present: the 3:2 shader writes 8-bit
               ARGB and there is no 10-bit variant of it (l10r narrows, scan_l10r.comp semantics) */
            pvkEndCommandBuffer(curCb);
            nvmtl_scan_off_locked("3:2 scaled present: 8-bit scan-out only");
            nvmtl_scan_teardown_locked();
            goto out;
        }
        VkDescriptorBufferInfo dbi[2] = { { (VkBuffer)src->buf, 0, (VkDeviceSize)pitch * h }, { g_scan.slot[k], 0, (VkDeviceSize)g_scan.planePitch * g_scan.planeH } };
        VkWriteDescriptorSet wds[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, curDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[0], NULL },
                                        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, curDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[1], NULL } };
        pvkUpdateDescriptorSets(g_dev, 2, wds, 0, NULL);   /* slotBusy[k]==0 guarantees curDs is free */
        const uint32_t pc[5] = { pitch / 4, g_scan.planePitch / 4, g_scan.planeW, g_scan.planeH, l10r ? 1u : 0u };
        pvkCmdBindPipeline(curCb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.scale);
        pvkCmdBindDescriptorSets(curCb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.pl, 0, 1, &curDs, 0, NULL);
        pvkCmdPushConstants(curCb, g_scan.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        pvkCmdDispatch(curCb, (pc[2] * pc[3] + 255) / 256, 1, 1);
        VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT };
        pvkCmdPipelineBarrier(curCb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &after, 0, NULL, 0, NULL);
    } else if (fmt10 && !l10r) {
        /* BGRA on the 10-bit scan-out: widened on the CPU into the slot (host-visible VRAM). Rare: WindowServer draws l10r
           once colour management is up; no 10-bit variant of scan_l10r.comp is built for it */
        void *dp = NULL;
        if (pvkMapMemory(g_dev, g_scan.slotMem[k], 0, VK_WHOLE_SIZE, 0, &dp) != VK_SUCCESS || !dp) {
            pvkEndCommandBuffer(curCb); nvmtl_scan_off_locked("slot map failed (10-bit widen)"); goto out; }
        const uint32_t *sp = (const uint32_t *)base; uint32_t *wp = (uint32_t *)dp;
        for (size_t i = 0, n = (size_t)pitch / 4 * h; i < n; i++) wp[i] = nvmtl_bgra_to_2101010(sp[i]);
        pvkUnmapMemory(g_dev, g_scan.slotMem[k]);
        { static unsigned saidWiden; if (saidWiden++ < 4) nvlog("ws gpu present: BGRA surface %u widened to 10 bits on the CPU", sid); }
    } else if (l10r && !fmt10) {
        VkDescriptorBufferInfo dbi[2] = { { (VkBuffer)src->buf, 0, (VkDeviceSize)pitch * h }, { g_scan.slot[k], 0, (VkDeviceSize)pitch * h } };
        VkWriteDescriptorSet wds[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, curDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[0], NULL },
                                        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, curDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[1], NULL } };
        pvkUpdateDescriptorSets(g_dev, 2, wds, 0, NULL);   /* slotBusy[k]==0 guarantees curDs is free */
        const uint32_t pc[2] = { pitch / 4 * h, 1 };
        pvkCmdBindPipeline(curCb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.conv);
        pvkCmdBindDescriptorSets(curCb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.pl, 0, 1, &curDs, 0, NULL);
        pvkCmdPushConstants(curCb, g_scan.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        pvkCmdDispatch(curCb, (pc[0] + 255) / 256, 1, 1);
        VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT };
        pvkCmdPipelineBarrier(curCb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &after, 0, NULL, 0, NULL);
    } else {
        VkBufferCopy rg = { 0, 0, (VkDeviceSize)pitch * h };
        pvkCmdCopyBuffer(curCb, (VkBuffer)src->buf, g_scan.slot[k], 1, &rg);
        VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT };
        pvkCmdPipelineBarrier(curCb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &after, 0, NULL, 0, NULL);
    }
    pvkEndCommandBuffer(curCb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &curCb, 0, NULL };
    pthread_mutex_lock(&nvmtl_submit_mutex);
    // Commits can supersede a frame while we select a slot, encode the
    // transfer or queue behind other submissions. No fence reset on discard.
    if(f && (nvcd_stale(f) || nvcd_coalesce(f))){pthread_mutex_unlock(&nvmtl_submit_mutex);ret=1;goto out;}
    if(nvcd_parked.seq && f && f->seq<=nvcd_parked.seq){
        pthread_mutex_unlock(&nvmtl_submit_mutex);f->reason=NVCD_OLDER;ret=1;goto out;
    }
    if(f){f->copy=nvcd_time();f->slot=g_scan.slotId[k];}
    pvkResetFences(g_dev, 1, &curFence);
    VkResult sr = g_state == 1 ? pvkQueueSubmit(g_queue, 1, &si, curFence) : VK_ERROR_DEVICE_LOST;
    pthread_mutex_unlock(&nvmtl_submit_mutex);
    if(sr==VK_SUCCESS && nvcd_parked.seq && nvcd_parked.slot==g_scan.slotId[k])
        nvcd_cancel_locked(NVCD_COALESCED);
    if (sr != VK_SUCCESS) { nvmtl_scan_off_locked("the copy did not submit"); goto out; }

    /* Metal43R: Phase-2 async completion path (NVMTL_WS_SCANOUT_ASYNC_WAIT=1) */
    const int useAsync = nvmtl_scan_async_wait_on() && g_scan.waitQ != NULL && !(NVMTL_DIAG_BUILD && getenv("NVMTL_FLICK_PROBE"));
    if (useAsync) {
        const uint64_t jobGen = g_scan.gen;
        const uint32_t jobSlot = k;
        const uint32_t jobSlotId = g_scan.slotId[k];
        const uint64_t jobSlotMc = st.slot[jobSlotId].mc;
        const uint32_t jobFlags = st.flags;
        const uint32_t jobSrcIdx = (uint32_t)srcIdx;
        const int jobSrcIsVram = srcIsVram;
        const uint32_t jobSid = sid;
        const int hasF = (f != NULL);
        nvcd_frame jobF = {0};
        if (f) { jobF = *f; f = NULL; } /* Phase 2 now owns nvcd_finish */
        g_scan.slotBusy[jobSlot] = 1;
        if (jobSrcIsVram) g_scan.vsrc[jobSrcIdx].inflightRefs++;
        else g_scan.src[jobSrcIdx].inflightRefs++;
        g_scan.inflightWaits++;
        g_scan.next = jobSlot + 1;
        g_scan.asyncSubmits++;
        dispatch_async(g_scan.waitQ, ^{
            const VkResult wr = pvkWaitForFences(g_dev, 1, &curFence, VK_TRUE, 1000000000ull);
            const uint64_t t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            nvcd_frame lf = jobF;
            nvcd_frame *pf = hasF ? &lf : NULL;
            int doFinish = 0;
            pthread_mutex_lock(&g_scan_lock);
            g_scan.slotBusy[jobSlot] = 0;
            if (jobSrcIsVram) { if (g_scan.vsrc[jobSrcIdx].inflightRefs > 0) g_scan.vsrc[jobSrcIdx].inflightRefs--; }
            else { if (g_scan.src[jobSrcIdx].inflightRefs > 0) g_scan.src[jobSrcIdx].inflightRefs--; }
            const int staleGen = (jobGen != g_scan.gen) || g_scan.tearingDown || g_scan.state != 1;
            if (staleGen) {
                if (pf) { pf->reason = NVCD_RESET; doFinish = 1; }
                goto async_done;
            }
            if (wr != VK_SUCCESS) {
                if (pf) { pf->reason = NVCD_RESET; doFinish = 1; }
                if (wr == VK_TIMEOUT) nvmtl_scan_lose_from_waitq_locked("copy fence timeout", NULL);
                else nvmtl_scan_off_locked("the copy did not complete");
                goto async_done;
            }
            if (pf) { pf->ready = t1; if (nvcd_stale(pf)) { doFinish = 1; goto async_done; } }
            struct nvmtl_scan_status fresh;
            if (!nvmtl_scan_owned_core_locked(&fresh, "pre-flip", 1)) {
                if (pf) { pf->reason = NVCD_RESET; doFinish = 1; }
                goto async_done;
            }
            nvcd_update_vbl_locked(&fresh);
            unsigned action = nvcd_latch_action(&fresh, jobSlotId, !pf);
            if (((jobFlags ^ fresh.flags) & NVMTL_SCANST_FMT10) ||
                jobSlotMc != fresh.slot[jobSlotId].mc) action = NVCD_SLOT_CHANGED;
            if (pf && nvcd_stale(pf)) { doFinish = 1; goto async_done; }
            if (action == NVCD_DEFER && pf) {
                nvcd_cancel_locked(NVCD_COALESCED);
                nvcd_consec_deferred++;
                nvcd_parked = *pf;
                nvcd_parked.deferred = 1;
                nvcd_parked_mc = fresh.slot[pf->slot].mc;
                nvcd_parked_fmt = fresh.flags;
                nvcd_schedule_for_vbl_locked(&fresh);
                pf = NULL;
                goto async_done;
            }
            if (action) { if (pf) { pf->reason = action; doFinish = 1; } goto async_done; }
            const int drained = (nvcd_parked.seq && nvcd_parked_catchup_held);
            nvcd_cancel_locked(NVCD_COALESCED);
            nvcd_consec_deferred = 0;
            if (drained && (++nvcd_drain_hits <= 8 || (nvcd_drain_hits & (nvcd_drain_hits - 1)) == 0 || (nvcd_drain_hits % 256) == 0))
                syslog(LOG_NOTICE, "NVMTL: ws defer catch-up: drain #%llu (timeouts=%llu vbl=%.2f ms hold=%.2f ms)",
                       (unsigned long long)nvcd_drain_hits, (unsigned long long)nvcd_drain_timeouts,
                       nvcd_vbl_ns / 1e6, nvcd_last_hold_ns / 1e6);
            uint64_t o[3];
            if (pf) { pf->pending_at_flip = fresh.pending_slot; pf->flip = nvcd_time(); }
            int present_rc = g_scan.present(g_dev, jobSlotId, o);
            if (pf) {
                pf->end = nvcd_time(); pf->reason = present_rc ? NVCD_REFUSED : NVCD_OK;
                nvcd_publish(pf, present_rc);
                doFinish = 1;
            }
            if (present_rc) {
                struct nvmtl_scan_status ls = {0};
                int status_rc = g_scan.status(g_dev, &ls);
                nvlog("ws gpu present: refused rc=%d status rc=%d acquired=%d", present_rc, status_rc, status_rc ? -1 : (int)ls.acquired);
                nvmtl_scan_lose_from_waitq_locked("present refused", status_rc ? NULL : &ls);
                goto async_done;
            }
            { const uint64_t t3 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
              g_scan.waitUs += (t1 - t0) / 1000; g_scan.flipUs += (t3 - t1) / 1000;
              if (g_scan.lastT) { const uint64_t gap = (t3 - g_scan.lastT) / 1000000;
                  g_scan.gapBin[gap < 8 ? 0 : gap < 16 ? 1 : gap < 33 ? 2 : gap < 100 ? 3 : 4]++; }
              g_scan.lastT = t3; }
            nvmtl_e0("Q sid %u flipped slot %u", jobSid, jobSlot);
            g_scan.copyUs += (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000;
            if (++g_scan.presents % 3000 == 0)
                nvlog("ws gpu present (async): %llu presents, %llu dropped (%llu busy), copy+wait %llu us, flip %llu us avg; gaps <8 %llu <16 %llu <33 %llu <100 %llu >=100 %llu",
                      (unsigned long long)g_scan.presents, (unsigned long long)g_scan.drops, (unsigned long long)g_scan.asyncDropsBusy,
                      (unsigned long long)(g_scan.waitUs / g_scan.presents), (unsigned long long)(g_scan.flipUs / g_scan.presents),
                      (unsigned long long)g_scan.gapBin[0], (unsigned long long)g_scan.gapBin[1],
                      (unsigned long long)g_scan.gapBin[2], (unsigned long long)g_scan.gapBin[3], (unsigned long long)g_scan.gapBin[4]);
        async_done:
            if (g_scan.inflightWaits > 0) g_scan.inflightWaits--;
            if (g_scan.inflightWaits == 0) {
                if (g_scan.tearingDown) {
                    g_scan.pendingRecover = 0;
                    pthread_cond_broadcast(&g_scan.drainCv);
                } else if (g_scan.pendingRecover) {
                    g_scan.pendingRecover = 0;
                    nvmtl_scan_teardown_locked();
                    if (g_scan.restarts < 50) {
                        g_scan.state = 0;
                        g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull;
                    }
                }
            }
            pthread_mutex_unlock(&g_scan_lock);
            if (doFinish && pf) nvcd_finish(pf, pf->reason);
        });
        ret = 0;
        goto out;
    }

    /* Legacy synchronous wait path (default when NVMTL_WS_SCANOUT_ASYNC_WAIT != 1) */
    if (pvkWaitForFences(g_dev, 1, &curFence, VK_TRUE, 1000000000ull) != VK_SUCCESS) { nvmtl_scan_off_locked("the copy did not complete"); goto out; }
    uint64_t o[3];
    const uint64_t t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    nvmtl_flick_probe(sid, base, w, h, pitch, l10r);
    const uint64_t t2 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    // Status polls the latch. Never replace an outstanding flip,
    // even when the original status sample preceded a long GPU fence.
    if(f){f->ready=t1;if(nvcd_stale(f)){ret=1;goto out;}}
    struct nvmtl_scan_status fresh;
    if(!nvmtl_scan_owned_locked(&fresh,"pre-flip"))goto out;
    nvcd_update_vbl_locked(&fresh);
    unsigned action=nvcd_latch_action(&fresh,g_scan.slotId[k],!f);
    if(((st.flags^fresh.flags)&NVMTL_SCANST_FMT10) ||
       st.slot[g_scan.slotId[k]].mc!=fresh.slot[g_scan.slotId[k]].mc)action=NVCD_SLOT_CHANGED;
    if(f && nvcd_stale(f)){ret=1;goto out;}
    if(action==NVCD_DEFER && f){
        nvcd_cancel_locked(NVCD_COALESCED);
        nvcd_consec_deferred++;
        nvcd_parked=*f;
        nvcd_parked.deferred=1;
        nvcd_parked_mc=fresh.slot[f->slot].mc;
        nvcd_parked_fmt=fresh.flags;
        nvcd_schedule_for_vbl_locked(&fresh);
        g_scan.next=k+1;
        f=NULL;ret=1;goto out; // retry owns the only completion
    }
    if(action){if(f)f->reason=action;ret=1;goto out;}
    {
        const int drained = (nvcd_parked.seq && nvcd_parked_catchup_held);
        nvcd_cancel_locked(NVCD_COALESCED);
        nvcd_consec_deferred = 0;
        if (drained && (++nvcd_drain_hits <= 8 || (nvcd_drain_hits & (nvcd_drain_hits - 1)) == 0 || (nvcd_drain_hits % 256) == 0))
            syslog(LOG_NOTICE, "NVMTL: ws defer catch-up: drain #%llu (timeouts=%llu vbl=%.2f ms hold=%.2f ms)",
                   (unsigned long long)nvcd_drain_hits, (unsigned long long)nvcd_drain_timeouts,
                   nvcd_vbl_ns / 1e6, nvcd_last_hold_ns / 1e6);
    }
    if(f){f->pending_at_flip=fresh.pending_slot;f->flip=nvcd_time();}
    int present_rc=g_scan.present(g_dev,g_scan.slotId[k],o);
    if(f){
        f->end=nvcd_time(); f->reason=present_rc ? NVCD_REFUSED : NVCD_OK;
        nvcd_publish(f,present_rc);
    }
    if (present_rc) {
        struct nvmtl_scan_status ls={0};
        int status_rc=g_scan.status(g_dev,&ls);
        nvlog("ws gpu present: refused rc=%d status rc=%d acquired=%d",present_rc,status_rc,status_rc?-1:(int)ls.acquired);
        nvmtl_scan_lost_locked("present refused",status_rc?NULL:&ls);
        goto out;
    }
    { const uint64_t t3 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      g_scan.waitUs += (t1 - t0) / 1000; g_scan.probeUs += (t2 - t1) / 1000; g_scan.flipUs += (t3 - t2) / 1000;
      if (g_scan.lastT) { const uint64_t gap = (t3 - g_scan.lastT) / 1000000;
          g_scan.gapBin[gap < 8 ? 0 : gap < 16 ? 1 : gap < 33 ? 2 : gap < 100 ? 3 : 4]++; }
      g_scan.lastT = t3; }
    nvmtl_e0("Q sid %u flipped slot %u", sid, k);
    g_scan.next = k + 1;
    g_scan.copyUs += (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000;
    if (++g_scan.presents % 3000 == 0)
        nvlog("ws gpu present: %llu presents, %llu dropped, copy+present %llu us average", (unsigned long long)g_scan.presents,
              (unsigned long long)g_scan.drops, (unsigned long long)(g_scan.copyUs / g_scan.presents)),
        nvlog("ws gpu present split: copy+wait %llu us, flicker probe %llu us, flip %llu us average; present gaps <8ms %llu, <16 %llu, <33 %llu, <100 %llu, longer %llu",
              (unsigned long long)(g_scan.waitUs / g_scan.presents), (unsigned long long)(g_scan.probeUs / g_scan.presents),
              (unsigned long long)(g_scan.flipUs / g_scan.presents), (unsigned long long)g_scan.gapBin[0], (unsigned long long)g_scan.gapBin[1],
              (unsigned long long)g_scan.gapBin[2], (unsigned long long)g_scan.gapBin[3], (unsigned long long)g_scan.gapBin[4]);
    ret = 0;
out:
    pthread_mutex_unlock(&g_scan_lock);
    if(f)nvcd_finish(f,f->reason);
    return ret;
}
void nvmtl_vk_scanout_stop(const char *why)
{
    pthread_mutex_lock(&g_scan_lock);
    if (g_scan.state == 1) nvmtl_scan_off_locked(why);
    pthread_mutex_unlock(&g_scan_lock);
}
int nvmtl_vk_scanout_on(void) { return g_scan.state == 1; }
int nvmtl_vk_scanout_async_wait_on(void) { return nvmtl_scan_async_wait_on(); }
int nvmtl_vk_scanout_direct_vram_on(void) { return nvmtl_scan_direct_vram_on(); }
int nvmtl_vk_scanout_direct_slot_on(void) { return nvmtl_scan_direct_slot_on(); }

static void nvmtl_scan_direct_finish_locked(uint32_t slotIdx)
{
    if (slotIdx < 3) g_scan.slotBusy[slotIdx] = 0;
    if (g_scan.inflightWaits > 0) g_scan.inflightWaits--;
    if (g_scan.inflightWaits == 0) {
        if (g_scan.tearingDown) {
            g_scan.pendingRecover = 0;
            pthread_cond_broadcast(&g_scan.drainCv);
        } else if (g_scan.pendingRecover) {
            g_scan.pendingRecover = 0;
            nvmtl_scan_teardown_locked();
            if (g_scan.restarts < 50) {
                g_scan.state = 0;
                g_scan.retryAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 2000000000ull;
            }
        }
    }
}

int nvmtl_vk_scanout_direct_reserve(uint32_t sid, uint32_t w, uint32_t h, uint32_t pitch, int l10r,
                                    uint32_t *outSlotIdx, uint32_t *outSlotId, uint64_t *outGen,
                                    uint64_t *outSlotMc, uint32_t *outFlags, int *outNeedL10r,
                                    nvk_buffer *outSlotBuf)
{
    if (!nvmtl_scan_direct_slot_on() || g_scan.state != 1) return -1;
    pthread_mutex_lock(&g_scan_lock);
    int ret = -1;
    if (g_scan.state != 1 || g_scan.tearingDown || g_scan.pendingRecover) goto out;
    if (nvmtl_hm_gate_present(sid) <= 0) goto out;
    if (w != g_scan.planeW || h != g_scan.planeH || pitch != g_scan.planePitch) goto out;
    struct nvmtl_scan_status st;
    if (!nvmtl_scan_owned_locked(&st, "direct-reserve")) goto out;
    const int fmt10 = (st.flags & NVMTL_SCANST_FMT10) != 0;
    if (fmt10 && !l10r) goto out;
    const int needL10r = (l10r && !fmt10) ? 1 : 0;
    if (needL10r && (!g_scan.conv || !g_scan.pl || !g_scan.ds[0])) goto out;
    uint32_t k = UINT32_MAX;
    uint32_t id = 0;
    for (uint32_t n = 0; n < 3; n++) {
        const uint32_t c = (g_scan.next + n) % 3;
        const uint32_t cid = g_scan.slotId[c];
        if (cid < 3 && !g_scan.slotBusy[c] && g_scan.slot[c] &&
            st.slot[cid].used && (st.slot[cid].flags & 7u) == 4u &&
            st.front_slot != cid && st.pending_slot != cid &&
            !(nvcd_parked.seq && nvcd_parked.slot == cid)) {
            k = c; id = cid; break;
        }
    }
    if (k == UINT32_MAX) goto out;
    g_scan.slotBusy[k] = 1;
    g_scan.inflightWaits++;
    g_scan.next = k + 1;
    if (outSlotIdx) *outSlotIdx = k;
    if (outSlotId) *outSlotId = id;
    if (outGen) *outGen = g_scan.gen;
    if (outSlotMc) *outSlotMc = st.slot[id].mc;
    if (outFlags) *outFlags = st.flags;
    if (outNeedL10r) *outNeedL10r = needL10r;
    if (outSlotBuf) {
        memset(outSlotBuf, 0, sizeof *outSlotBuf);
        outSlotBuf->buf = g_scan.slot[k];
        outSlotBuf->size = (size_t)g_scan.planePitch * g_scan.planeH;
    }
    ret = 0;
out:
    pthread_mutex_unlock(&g_scan_lock);
    return ret;
}

void nvmtl_vk_scanout_encode_barrier(nvk_cmdbuf *c)
{
    if (!c || !c->cb) return;
    VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT };
    pvkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &after, 0, NULL, 0, NULL);
}

int nvmtl_vk_scanout_encode_l10r(nvk_cmdbuf *c, const nvk_buffer *src, uint32_t slotIdx, uint32_t pitch, uint32_t h)
{
    if (!c || !c->cb || c->in_rp || !src || !src->buf || slotIdx >= 3 ||
        !g_scan.slot[slotIdx] || !g_scan.ds[slotIdx] || !g_scan.conv || !g_scan.pl)
        return -1;
    VkDescriptorBufferInfo dbi[2] = {
        { (VkBuffer)src->buf, 0, (VkDeviceSize)pitch * h },
        { g_scan.slot[slotIdx], 0, (VkDeviceSize)pitch * h }
    };
    VkWriteDescriptorSet wds[2] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_scan.ds[slotIdx], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[0], NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_scan.ds[slotIdx], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[1], NULL }
    };
    pvkUpdateDescriptorSets(g_dev, 2, wds, 0, NULL);
    VkMemoryBarrier pre = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT };
    pvkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &pre, 0, NULL, 0, NULL);
    const uint32_t pc[2] = { (pitch / 4) * h, 1 };
    pvkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.conv);
    pvkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_scan.pl, 0, 1, &g_scan.ds[slotIdx], 0, NULL);
    pvkCmdPushConstants(c->cb, g_scan.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    pvkCmdDispatch(c->cb, (pc[0] + 255) / 256, 1, 1);
    VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT };
    pvkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &after, 0, NULL, 0, NULL);
    return 0;
}

void nvmtl_vk_scanout_direct_release(uint32_t slotIdx, uint64_t slotGen)
{
    (void)slotGen;
    pthread_mutex_lock(&g_scan_lock);
    nvmtl_scan_direct_finish_locked(slotIdx);
    pthread_mutex_unlock(&g_scan_lock);
}

int nvmtl_vk_scanout_direct_present(uint32_t slotIdx, uint32_t slotId, uint64_t slotGen,
                                    uint64_t slotMc, uint32_t slotFlags, uint32_t sid, nvcd_frame *f)
{
    const uint64_t now = nvcd_time();
    if (f) {
        f->enter = now;
        f->width = g_scan.planeW;
        f->height = g_scan.planeH;
        f->slot = slotId;
        f->copy = f->done;
        f->ready = f->done;
    }
    pthread_mutex_lock(&g_scan_lock);
    int doFinish = 0;
    int ret = 1;
    if (f) f->locked = nvcd_time();
    if (slotGen != g_scan.gen || g_scan.tearingDown || g_scan.state != 1) {
        if (f) { f->reason = NVCD_RESET; doFinish = 1; }
        goto done;
    }
    if (f && (nvcd_stale(f) || nvcd_coalesce(f))) { doFinish = 1; goto done; }
    if (nvcd_parked.seq && f && f->seq <= nvcd_parked.seq) {
        f->reason = NVCD_OLDER; doFinish = 1; goto done;
    }
    struct nvmtl_scan_status fresh;
    if (!nvmtl_scan_owned_core_locked(&fresh, "direct-pre-flip", 1)) {
        if (f) { f->reason = NVCD_RESET; doFinish = 1; }
        goto done;
    }
    nvcd_update_vbl_locked(&fresh);
    if (f) {
        f->vbl = fresh.frame_count; f->presents = fresh.presents; f->latched = fresh.latched;
        f->replaced = fresh.replaced; f->front = fresh.front_slot; f->pending = fresh.pending_slot;
    }
    unsigned action = nvcd_latch_action(&fresh, slotId, !f);
    if (((slotFlags ^ fresh.flags) & NVMTL_SCANST_FMT10) ||
        slotMc != fresh.slot[slotId].mc) action = NVCD_SLOT_CHANGED;
    if (f && nvcd_stale(f)) { doFinish = 1; goto done; }
    if (action == NVCD_DEFER && f) {
        nvcd_cancel_locked(NVCD_COALESCED);
        nvcd_consec_deferred++;
        nvcd_parked = *f;
        nvcd_parked.deferred = 1;
        nvcd_parked_mc = fresh.slot[slotId].mc;
        nvcd_parked_fmt = fresh.flags;
        nvcd_schedule_for_vbl_locked(&fresh);
        f = NULL;
        ret = 0;
        goto done;
    }
    if (action) {
        if (f) { f->reason = action; doFinish = 1; }
        goto done;
    }
    {
        const int drained = (nvcd_parked.seq && nvcd_parked_catchup_held);
        nvcd_cancel_locked(NVCD_COALESCED);
        nvcd_consec_deferred = 0;
        if (drained && (++nvcd_drain_hits <= 8 || (nvcd_drain_hits & (nvcd_drain_hits - 1)) == 0 || (nvcd_drain_hits % 256) == 0))
            syslog(LOG_NOTICE, "NVMTL: ws defer catch-up: drain #%llu (timeouts=%llu vbl=%.2f ms hold=%.2f ms)",
                   (unsigned long long)nvcd_drain_hits, (unsigned long long)nvcd_drain_timeouts,
                   nvcd_vbl_ns / 1e6, nvcd_last_hold_ns / 1e6);
    }
    uint64_t o[3];
    if (f) { f->pending_at_flip = fresh.pending_slot; f->flip = nvcd_time(); }
    int present_rc = g_scan.present(g_dev, slotId, o);
    if (f) {
        f->end = nvcd_time(); f->reason = present_rc ? NVCD_REFUSED : NVCD_OK;
        nvcd_publish(f, present_rc);
        doFinish = 1;
    }
    if (present_rc) {
        struct nvmtl_scan_status ls = {0};
        int status_rc = g_scan.status(g_dev, &ls);
        nvlog("ws gpu present: direct refused rc=%d status rc=%d acquired=%d", present_rc, status_rc, status_rc ? -1 : (int)ls.acquired);
        nvmtl_scan_lose_from_waitq_locked("direct present refused", status_rc ? NULL : &ls);
        ret = -1;
        goto done;
    }
    { const uint64_t t3 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      g_scan.flipUs += (t3 - now) / 1000;
      if (g_scan.lastT) { const uint64_t gap = (t3 - g_scan.lastT) / 1000000;
          g_scan.gapBin[gap < 8 ? 0 : gap < 16 ? 1 : gap < 33 ? 2 : gap < 100 ? 3 : 4]++; }
      g_scan.lastT = t3; }
    nvmtl_e0("Q sid %u direct-flipped slot %u", sid, slotIdx);
    g_scan.directSlotPresents++;
    if (++g_scan.presents % 3000 == 0)
        nvlog("ws gpu present (direct-slot): %llu presents (%llu direct), %llu dropped (%llu busy), flip %llu us avg; gaps <8 %llu <16 %llu <33 %llu <100 %llu >=100 %llu",
              (unsigned long long)g_scan.presents, (unsigned long long)g_scan.directSlotPresents,
              (unsigned long long)g_scan.drops, (unsigned long long)g_scan.asyncDropsBusy,
              (unsigned long long)(g_scan.flipUs / g_scan.presents),
              (unsigned long long)g_scan.gapBin[0], (unsigned long long)g_scan.gapBin[1],
              (unsigned long long)g_scan.gapBin[2], (unsigned long long)g_scan.gapBin[3], (unsigned long long)g_scan.gapBin[4]);
    ret = 0;
done:
    nvmtl_scan_direct_finish_locked(slotIdx);
    pthread_mutex_unlock(&g_scan_lock);
    if (doFinish && f) nvcd_finish(f, f->reason);
    return ret;
}

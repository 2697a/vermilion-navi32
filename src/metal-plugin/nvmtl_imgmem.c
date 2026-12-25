// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/* Our code (Vermilion, RX 7900 XT), included by nvmtl_vk.c at this exact place (one translation unit with the plugin;
   definitions keep their order): device-local image memory recycling (NVMTL_IMGMEM_RECYCLE, NVMTL_IMGMEM_NOEVICT) and the
   MEMCENSUS allocation census (NVMTL_MEMCENSUS, log only, measurement build only). */
// Drag lag (NVMTL_IMGMEM_RECYCLE=1): device-local image memory freed by a destroyed image is kept (<= 64 blocks, 256 MB)
// and handed to the next image of the same size and memory type. Core Animation makes and drops the same small offscreen
// textures every frame; each was a kernel BO create (radv_alloc_memory, ~0.5 ms of WindowServer's frame, 10-27).
// WP5 10-28: 64 entries filled with small blocks (the Wallpaper pane misses were ~50-120 blocks of <= 1 MB per 2 s with
// ~60 parked holding 2-6 MB), and a pair of 16 + 32 MB blocks hit the byte cap: 512 entries, 512 MB
// 2026-12-12: in production the pool sat at the 512 MB cap (WindowServer's 4K offscreen images are ~32 MB each) and
// evicted every few frames; 2 GB holds ~64 of them and the 512-entry limit never binds for blocks that size.
#define NVMTL_IMGMEM_N 512
#define NVMTL_IMGMEM_CAP (2048ull << 20)
static pthread_mutex_t g_imgmem_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { VkDeviceMemory mem; VkDeviceSize size; int mt; uint32_t observed_s; } g_imgmem[NVMTL_IMGMEM_N];
// Count only requests eligible for the single large exact-size slot, under
// g_imgmem_lock. A batch of simultaneous returns is not a sequence of misses.
static uint64_t g_imgmem_large_serial;
static VkDeviceSize g_imgmem_large_request, g_imgmem_large_origin, g_imgmem_overlap_origin;
static unsigned g_imgmem_shrink_min = 4, g_imgmem_restore;
static int g_imgmem_repeat_guard;
static VkDeviceSize g_imgmem_recovery_size;
static int g_imgmem_paired_return;
static unsigned g_imgmem_large_hits = 4;
static unsigned g_imgmem_n; static uint64_t g_imgmem_bytes, g_imgmem_hit, g_imgmem_miss, g_imgmem_kept, g_imgmem_evicted;
// Only one block above 32 MiB can be parked. Track its array index
// under g_imgmem_lock. All removals (including pressure trim) use the
// same compaction routine. This does not change admission or capacity.
static unsigned g_imgmem_large_at = NVMTL_IMGMEM_N;
// Newest returned upper endpoint of the proven fit interval, or invalid.
// A later unrelated put need not evict the hint. Keep LIFO for equal fits.
static unsigned g_imgmem_fit_at = NVMTL_IMGMEM_N;
static void nvmtl_imgmem_remove_locked(unsigned at, unsigned count)
{
    if (g_imgmem_large_at != NVMTL_IMGMEM_N && g_imgmem_large_at >= at) {
        if (g_imgmem_large_at < at + count) g_imgmem_large_at = NVMTL_IMGMEM_N;
        else g_imgmem_large_at -= count;
    }
    if (g_imgmem_fit_at != NVMTL_IMGMEM_N && g_imgmem_fit_at >= at) {
        if (g_imgmem_fit_at < at + count) g_imgmem_fit_at = NVMTL_IMGMEM_N;
        else g_imgmem_fit_at -= count;
    }
    g_imgmem_n -= count;
    if (at < g_imgmem_n)
        memmove(g_imgmem + at, g_imgmem + at + count, (g_imgmem_n - at) * sizeof g_imgmem[0]);
}
// One exact return across a pause. This remains a normal accounted pool entry.
static VkDeviceMemory g_imgmem_large_borrowed, g_imgmem_shrink_loan;
static uint64_t g_imgmem_borrowed_ns, g_imgmem_resume_ns;
// A provisional return is always last: every put consumes this marker,
// and pressure trimming only removes a prefix. Called under g_imgmem_lock.
static VkDeviceMemory nvmtl_end_resume_locked(VkDeviceSize size, int mt, int *cold)
{
    const uint64_t at = g_imgmem_resume_ns;
    g_imgmem_resume_ns = 0;
    g_imgmem_paired_return = 0;
    if (!g_imgmem_n) return VK_NULL_HANDLE;
    const unsigned i = g_imgmem_n - 1;
    if (g_imgmem[i].size == size && g_imgmem[i].mt == mt) {
        if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - at <= 1000000000ull)
            return VK_NULL_HANDLE;
        // The admission history expired, but the exact retired allocation
        // is already paid for. Consume it now, treating its next return
        // like a cold allocation. No extension of the idle lifetime.
        if (cold && i == g_imgmem_large_at && size > (32ull << 20) && size <= (35ull << 20)) {
            *cold = 1;
            return VK_NULL_HANDLE;
        }
    }
    g_imgmem_bytes -= g_imgmem[i].size;
    VkDeviceMemory old = g_imgmem[i].mem;
    nvmtl_imgmem_remove_locked(i, 1); g_imgmem_evicted++;
    return old;
}
// log only (MEMCENSUS): recycler misses by size (<=1, <=4, <=16, <=32, <=64, >64 MB) and blocks it would not keep (too big)
static uint64_t g_imgmem_miss_b[6], g_imgmem_miss_last[6], g_imgmem_big, g_imgmem_big_last;
static int nvmtl_imgmem_bucket(VkDeviceSize z) { const VkDeviceSize m = 1ull << 20;
    return z <= m ? 0 : z <= 4 * m ? 1 : z <= 16 * m ? 2 : z <= 32 * m ? 3 : z <= 64 * m ? 4 : 5; }
static int nvmtl_imgmem_on(void)
{
    static int on = -1;
    // On by default: WindowServer's per-frame offscreen images were ~4 ms of BO create + VA ioctls per frame, gone in
    // the 2026-12-12 A/B (main thread CPU -20%, 99.7% reuse in steady state). NVMTL_IMGMEM_RECYCLE=0 restores the old path.
    if (on < 0) { const char *e = getenv("NVMTL_IMGMEM_RECYCLE"); on = !(e && e[0] == '0');
        nvlog("vk: image memory recycling %s (NVMTL_IMGMEM_RECYCLE=%s)", on ? "ON" : "off", e ? e : "unset"); }
    return on;
}
// the blocks of the recyclable type that live images hold (allocated or reused through nvmtl_vk_alloc_image_mem)
#define NVMTL_IMGMEM_LIVE 8192
static VkDeviceMemory g_imgmem_near_loan;
static uint64_t g_imgmem_pair_serial;
static VkDeviceMemory g_imgmem_live[NVMTL_IMGMEM_LIVE];
// On a hit, transfer ownership while removing the retired entry.
// A fresh allocation still enters through the locking wrapper.
// Aligned device handles can share all low bucket bits. Fold every
// 13-bit chunk before masking. Lookup and backward shift use the same home.
static inline uint32_t nvmtl_imgmem_hash(VkDeviceMemory m)
{
    _Static_assert(NVMTL_IMGMEM_LIVE == (1u << 13), "update handle folding with bucket count");
    uint64_t v = (uint64_t)(uintptr_t)m >> 4;
    v ^= v >> 26;
    v ^= v >> 13;
    v ^= v >> 52;
    return ((uint32_t)v * 2654435761u) & (NVMTL_IMGMEM_LIVE - 1);
}
static void nvmtl_imgmem_mark_locked(VkDeviceMemory m)
{
    uint32_t h = nvmtl_imgmem_hash(m);
    for (uint32_t k = 0; k < NVMTL_IMGMEM_LIVE; k++, h = (h + 1) & (NVMTL_IMGMEM_LIVE - 1))
        if (!g_imgmem_live[h] || g_imgmem_live[h] == m) { g_imgmem_live[h] = m; break; }
}
static void nvmtl_imgmem_mark(VkDeviceMemory m)
{
    if (!m) return;
    pthread_mutex_lock(&g_imgmem_lock);
    nvmtl_imgmem_mark_locked(m);
    pthread_mutex_unlock(&g_imgmem_lock);
}
// removes m from the live set (backward-shift delete); 1 if it was there
static int nvmtl_imgmem_unmark_locked(VkDeviceMemory m)
{
    // Also revoke on failed binds and other direct frees. A later fresh
    // allocation may be handed the same handle by the driver.
    if (m == g_imgmem_near_loan) g_imgmem_near_loan = VK_NULL_HANDLE;
    if (m == g_imgmem_large_borrowed) g_imgmem_large_borrowed = VK_NULL_HANDLE;
    if (m == g_imgmem_shrink_loan) g_imgmem_shrink_loan = VK_NULL_HANDLE;
    uint32_t h = nvmtl_imgmem_hash(m), k;
    for (k = 0; k < NVMTL_IMGMEM_LIVE && g_imgmem_live[h] != m; k++, h = (h + 1) & (NVMTL_IMGMEM_LIVE - 1))
        if (!g_imgmem_live[h]) return 0;
    if (k == NVMTL_IMGMEM_LIVE) return 0;
    uint32_t i = h, j = h;
    g_imgmem_live[i] = VK_NULL_HANDLE;
    for (;;) {
        j = (j + 1) & (NVMTL_IMGMEM_LIVE - 1);
        if (!g_imgmem_live[j]) break;
        uint32_t want = nvmtl_imgmem_hash(g_imgmem_live[j]);
        if ((j > i && (want <= i || want > j)) || (j < i && (want <= i && want > j))) { g_imgmem_live[i] = g_imgmem_live[j]; g_imgmem_live[j] = VK_NULL_HANDLE; i = j; }
    }
    return 1;
}
// Only retired, non-dedicated blocks of the default local type enter here.
// Return the original allocation size so a smaller image cannot shrink the
// ledger or prevent reuse by the original shape when it is retired again.
// Protected by g_imgmem_lock. No parked entry of this type lies in
// [low,high). Removal preserves the proof. Every insertion narrows it.
static struct { VkDeviceSize low,high; int mt; } g_imgmem_fit;
static VkDeviceSize nvmtl_imgmem_take(VkDeviceSize size, int mt, VkDeviceMemory *mem)
{
    VkDeviceSize got = 0;
    const VkDeviceSize slack = size < (4ull << 20) || size >= (32ull << 20) ? 0 :
                               size < (16ull << 20) ? size / 16 : (1ull << 20);
    pthread_mutex_lock(&g_imgmem_lock);
    // Accept a repeated two-request cadence only after observing the
    // whole pair twice. Never speculate on the first switch of a long run.
    static VkDeviceSize preceding,third,fourth,fifth;
    static uint64_t pair_at;
    static VkDeviceSize pair_big,pair_small;
    const int cadence = size == g_imgmem_large_request && preceding == third &&
                       size == fourth && size == fifth && preceding > size;
    const int paired = cadence && pair_at && pair_at + 4 == g_imgmem_large_serial &&
                       pair_big == preceding && pair_small == size;
    if (cadence && size > (32ull << 20)) {
        pair_at = g_imgmem_large_serial;
        pair_big = preceding;
        pair_small = size;
    }
    const VkDeviceSize partner = g_imgmem_near_loan ? 0 :
        size == preceding ? g_imgmem_large_request : paired ? preceding : 0;
    if (size > (32ull << 20) && size <= (35ull << 20)) {
        fifth=fourth; fourth=third; third=preceding;
        preceding = g_imgmem_large_request;
        g_imgmem_large_serial++;
        g_imgmem_restore = 0;
        if (size != g_imgmem_large_request) g_imgmem_shrink_loan = VK_NULL_HANDLE;
        g_imgmem_large_request = size;
        g_imgmem_large_borrowed = VK_NULL_HANDLE;
    }
    // After a pause only the very next request may use the returned
    // block. A different request drops it before allocating its memory.
    // The first speculative hit saves an allocation but should keep
    // the same recovery history as that fresh allocation on retirement.
    const int speculative = g_imgmem_paired_return && !g_imgmem_repeat_guard;
    int cold = 0;
    VkDeviceMemory expired = g_imgmem_resume_ns ? nvmtl_end_resume_locked(size, mt, &cold) : VK_NULL_HANDLE;
    unsigned pick = g_imgmem_n;
    VkDeviceSize lower = (4ull << 20);
    const int reuse = g_imgmem_fit.low && mt == g_imgmem_fit.mt &&
        size >= g_imgmem_fit.low && size <= g_imgmem_fit.high && g_imgmem_fit.high - size <= slack &&
        g_imgmem_fit_at < pick && g_imgmem[g_imgmem_fit_at].size == g_imgmem_fit.high &&
        g_imgmem[g_imgmem_fit_at].mt == mt;
    if (reuse) {
        got = g_imgmem_fit.high;
        pick = g_imgmem_fit_at;
    } else {
        // A large request cannot use a small block. Still visit the
        // large slot on a miss for the existing shrink/restore policy.
        const int large = size > (32ull << 20);
        const unsigned lo = large ? g_imgmem_large_at : 0;
        const unsigned hi = large ? lo + (lo < g_imgmem_n) : g_imgmem_n;
        for (unsigned i = hi; i-- > lo;) {
            if (g_imgmem[i].mt != mt) continue;
            const VkDeviceSize capacity = g_imgmem[i].size;
            if (capacity < size && capacity >= lower) lower = capacity + 1;
            if (capacity == size) { pick = i; got = size; break; }
            // Nearby 4K sizes can share the already retired large block.
            // Leave the pressured shrink/restore policy and its single slot
            // intact. Never hold a second large allocation in the recycler.
            if (large && capacity == partner && capacity > size && capacity - size <= 65536 &&
                capacity <= (35ull << 20) && !g_imgmem_large_origin &&
                !g_imgmem_overlap_origin && !g_imgmem_repeat_guard && !speculative &&
                g_imgmem_bytes <= (512ull << 20) - (35ull << 20)) {
                pick = i; got = capacity; break;
            }
            // When the original size is needed again, free its smaller
            // substitute before allocating, even if other blocks have grown.
            // Back off short shrinks that did not earn the cost of undo.
            if (capacity > (32ull << 20) && size > capacity && size == g_imgmem_large_origin && !expired) {
                expired = g_imgmem[i].mem;
                g_imgmem_bytes -= capacity;
                nvmtl_imgmem_remove_locked(i, 1); g_imgmem_evicted++;
                if (g_imgmem_large_hits >= 4) g_imgmem_shrink_min = 4;
                else if (g_imgmem_shrink_min < 64) g_imgmem_shrink_min *= 2;
                g_imgmem_large_origin = 0;
                g_imgmem_restore = 1;
                break;
            }
            if (capacity > size && capacity - size <= slack && capacity <= (32ull << 20) &&
                (!got || capacity < got)) {
                pick = i;
                got = capacity;
            }
        }
    }
    if (got) {
        if (got > (32ull << 20) && !speculative && !cold && !(paired && got > size)) {
            if (g_imgmem_large_hits < 4) ++g_imgmem_large_hits;
            g_imgmem_large_borrowed = g_imgmem[pick].mem;
            if (g_imgmem_large_origin || g_imgmem_overlap_origin)
                g_imgmem_shrink_loan = g_imgmem_large_borrowed;
            g_imgmem_borrowed_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        }
        // Returning the exact upper endpoint also preserves the prior interval.
        if (reuse || (got > size && got <= (32ull << 20))) {
            if (!reuse) {
                g_imgmem_fit_at = NVMTL_IMGMEM_N;
                g_imgmem_fit.low = lower;
            }
            g_imgmem_fit.mt = mt;
            g_imgmem_fit.high = got;
        }
        *mem = g_imgmem[pick].mem;
        if (got > size && got > (32ull << 20)) {
            g_imgmem_near_loan = *mem;
            g_imgmem_pair_serial = paired ? g_imgmem_large_serial : 0;
        }
        g_imgmem_bytes -= got;
        nvmtl_imgmem_remove_locked(pick, 1);
        nvmtl_imgmem_mark_locked(*mem);
    }
    if (got) g_imgmem_hit++; else { g_imgmem_miss++; g_imgmem_miss_b[nvmtl_imgmem_bucket(size)]++; }
    const uint64_t n = g_imgmem_hit + g_imgmem_miss;
    // Capture log fields before unlocking. Concurrent borrowers mutate them.
    const int report = n >= 64 && !(n & (n - 1));
    uint64_t hits=0, misses=0, kept=0, evicted=0, bytes=0;
    unsigned parked=0;
    if (report) {
        hits=g_imgmem_hit; misses=g_imgmem_miss; kept=g_imgmem_kept;
        evicted=g_imgmem_evicted; parked=g_imgmem_n; bytes=g_imgmem_bytes;
    }
    pthread_mutex_unlock(&g_imgmem_lock);
    if (expired) pvkFreeMemory(g_dev, expired, NULL);
    if (report) nvlog("vk: image memory recycling: %llu reused, %llu new, %llu kept, %llu evicted, %u parked (%llu MB)",
        (unsigned long long)hits,(unsigned long long)misses,(unsigned long long)kept,(unsigned long long)evicted,
        parked,(unsigned long long)(bytes >> 20));
    return got;
}
// Wallpaper pane lag, log only (NVMTL_MEMCENSUS=1): VkDeviceMemory allocations by kind, their CPU cost, and the IOSurface texture cache
// (NVMTLDevice.m), logged every 2 s while anything is counted. syslog directly: nvlog keeps only the first lines of a site.
// Plugin audit (10-30, measure before design): the IOSurface copies of textures that are not host imports, by
// direction: CPU copy-in (nvmtlSurfaceIn, upload of the surface's pages into the private image), CPU copy-out
// (nvmtlSurfaceOut, readback into the pages) and the GPU plane-in copy recorded in the command buffer (the plane-in copy),
// with bytes and, for the CPU ones, the CPU time spent (lock + copy + unlock). One more line per 2 s, only when non-zero.
// f18a (10-31): `pitch pre-rejects` = single-plane surfaces sent to a private image before the host import because their row
// pitch is not on the device's linear pitch alignment (nvmtl_pitch_align.c nvmtl_vk_surface_pitch_ok).
// nm458 (10-31): `late zero claims` = managed flushes (NVMTLObjects.m nvmtl_managed_flush, with uploads to make) that found
// GPU clears owed AFTER presubmit's first zero flush: NullMoth PR #458's window; without #458 those clears ran in the NEXT
// submission's prologue and could zero bytes uploaded now (an upper bound: the owed buffer need not be the uploaded one).
enum { MC_ALLOC, MC_ALLOC_HOST, MC_ALLOC_KB, MC_ALLOC_NS, MC_FREE, MC_FREE_NS, MC_SURF_HIT, MC_SURF_HOST, MC_SURF_PLANE,
       MC_SURF_PLANECOPY, MC_SURF_VRAM, MC_SURF_PRIVATE, MC_SURF_EVICT,
       MC_COPY_IN, MC_COPY_IN_KB, MC_COPY_IN_NS, MC_COPY_OUT, MC_COPY_OUT_KB, MC_COPY_OUT_NS, MC_COPY_PLANE, MC_COPY_PLANE_KB,
       MC_PITCH_PRE, MC_ZERO_LATE, MC_N };
static uint64_t g_mc[MC_N], g_mc_last[MC_N], g_mc_img_last[2], g_mc_t0;
static pthread_mutex_t g_mc_lock = PTHREAD_MUTEX_INITIALIZER;
static int nvmtl_memcensus_on(void)   /* measurement build only (NVMTL_DIAG, nvmtl_vk.h): constant 0 otherwise */
{ static int on = -1; if (!NVMTL_DIAG_BUILD) return 0; if (on < 0) { const char *e = getenv("NVMTL_MEMCENSUS"); on = e && *e == '1'; } return on; }
static void nvmtl_mc_add(int k, uint64_t n)
{
    if (!nvmtl_memcensus_on()) return;
    __atomic_fetch_add(&g_mc[k], n, __ATOMIC_RELAXED);
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now - __atomic_load_n(&g_mc_t0, __ATOMIC_RELAXED) < 2000000000ull || pthread_mutex_trylock(&g_mc_lock)) return;
    if (now - g_mc_t0 >= 2000000000ull) {
        uint64_t d[MC_N];
        for (int i = 0; i < MC_N; i++) { const uint64_t v = __atomic_load_n(&g_mc[i], __ATOMIC_RELAXED); d[i] = v - g_mc_last[i]; g_mc_last[i] = v; }
        const uint64_t ih = g_imgmem_hit - g_mc_img_last[0], im = g_imgmem_miss - g_mc_img_last[1];
        g_mc_img_last[0] = g_imgmem_hit; g_mc_img_last[1] = g_imgmem_miss;
        const double s = g_mc_t0 ? (now - g_mc_t0) / 1e9 : 2.0;
        syslog(LOG_NOTICE, "NVMTL: MEMCENSUS %s %.1f s: alloc %llu (host import %llu) %llu MB %.0f us each, free %llu %.0f us each; "
               "image memory reused %llu new %llu; surface textures: cache hit %llu, new host %llu plane %llu planecopy %llu vram %llu private %llu, evicted %llu; "
               "pitch pre-rejects %llu, late zero claims %llu",
               getprogname(), s, d[MC_ALLOC], d[MC_ALLOC_HOST], d[MC_ALLOC_KB] >> 10, d[MC_ALLOC] ? d[MC_ALLOC_NS] / 1e3 / d[MC_ALLOC] : 0,
               d[MC_FREE], d[MC_FREE] ? d[MC_FREE_NS] / 1e3 / d[MC_FREE] : 0, ih, im, d[MC_SURF_HIT], d[MC_SURF_HOST], d[MC_SURF_PLANE],
               d[MC_SURF_PLANECOPY], d[MC_SURF_VRAM], d[MC_SURF_PRIVATE], d[MC_SURF_EVICT], d[MC_PITCH_PRE], d[MC_ZERO_LATE]);
        if (d[MC_COPY_IN] || d[MC_COPY_OUT] || d[MC_COPY_PLANE])
            syslog(LOG_NOTICE, "NVMTL: MEMCENSUS %s %.1f s: surface copies: in %llu (%llu KB, %.0f us CPU), out %llu (%llu KB, %.0f us CPU), "
                   "plane-in GPU %llu (%llu KB)", getprogname(), s, d[MC_COPY_IN], d[MC_COPY_IN_KB], d[MC_COPY_IN_NS] / 1e3,
                   d[MC_COPY_OUT], d[MC_COPY_OUT_KB], d[MC_COPY_OUT_NS] / 1e3, d[MC_COPY_PLANE], d[MC_COPY_PLANE_KB]);
        if (im) {
            uint64_t b[6]; for (int i = 0; i < 6; i++) { b[i] = g_imgmem_miss_b[i] - g_imgmem_miss_last[i]; g_imgmem_miss_last[i] = g_imgmem_miss_b[i]; }
            const uint64_t big = g_imgmem_big - g_imgmem_big_last; g_imgmem_big_last = g_imgmem_big;
            syslog(LOG_NOTICE, "NVMTL: MEMCENSUS %s image memory misses by size: <=1 MB %llu, <=4 %llu, <=16 %llu, <=32 %llu, <=64 %llu, >64 %llu; "
                   "freed too big to park %llu; %u parked (%llu MB)", getprogname(), b[0], b[1], b[2], b[3], b[4], b[5], big, g_imgmem_n,
                   (unsigned long long)(g_imgmem_bytes >> 20));
        }
        __atomic_store_n(&g_mc_t0, now, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&g_mc_lock);
}
static void nvmtl_mc_zero_late(void) { if (atomic_load(&gZeroAny)) nvmtl_mc_add(MC_ZERO_LATE, 1); }   /* gZeroAny: NVMTLObjects.m */
// kind: 0 cache hit, 1 host, 2 plane, 3 planecopy, 4 vram, 5 private, 6 evicted (NVMTLDevice.m nvmtlNewSurfaceTexture)
static void nvmtl_mc_surf(int kind) { if (kind >= 0 && kind <= 6) nvmtl_mc_add(MC_SURF_HIT + kind, 1); }
// kind: 0 CPU copy-in, 1 CPU copy-out, 2 GPU plane-in (NVMTLObjects.m nvmtlSurfaceIn / nvmtlSurfaceOutDirtied: /
// nvmtl_surface_in_for_cb); ns = CPU time of the copy (0 for the GPU one). The count goes last: it may print the line.
static void nvmtl_mc_copy(int kind, uint64_t bytes, uint64_t ns)
{
    if (!nvmtl_memcensus_on() || kind < 0 || kind > 2) return;
    const int base = kind == 0 ? MC_COPY_IN : kind == 1 ? MC_COPY_OUT : MC_COPY_PLANE;
    __atomic_fetch_add(&g_mc[base + 1], bytes >> 10, __ATOMIC_RELAXED);
    if (kind < 2) __atomic_fetch_add(&g_mc[base + 2], ns, __ATOMIC_RELAXED);
    nvmtl_mc_add(base, 1);
}
static VKAPI_ATTR VkResult VKAPI_CALL nvmtl_mc_AllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const VkResult r = g_mc_real_alloc(dev, info, a, m);
    int host = 0;
    for (const VkBaseInStructure *p = info->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) host = 1;
    __atomic_fetch_add(&g_mc[MC_ALLOC_NS], clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0, __ATOMIC_RELAXED);
    if (r == VK_SUCCESS) { __atomic_fetch_add(&g_mc[MC_ALLOC_KB], info->allocationSize >> 10, __ATOMIC_RELAXED); if (host) __atomic_fetch_add(&g_mc[MC_ALLOC_HOST], 1, __ATOMIC_RELAXED); }
    nvmtl_mc_add(MC_ALLOC, 1);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL nvmtl_mc_FreeMemory(VkDevice dev, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    g_mc_real_free(dev, m, a);
    __atomic_fetch_add(&g_mc[MC_FREE_NS], clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0, __ATOMIC_RELAXED);
    if (m) nvmtl_mc_add(MC_FREE, 1);
}
static int nvmtl_imgmem_put(VkDeviceMemory mem, VkDeviceSize size)
{
    const int mt = memtype(0xffffffffu, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!nvmtl_imgmem_on() || !mem) return 0;
    // WP6 B6d: the parked blocks are kept oldest first; a full pool frees its oldest blocks to make room. Without that,
    // 64 blocks of sizes nobody asked for again filled it for good and Core Animation's per-frame 1 MB offscreen images
    // went back to a kernel BO create + map + free each (WindowServer on the Wallpaper pane, 10-27: 0 reused, 60 new
    // per 2 s). NVMTL_IMGMEM_NOEVICT=1 restores the old behaviour.
    static int noevict = -1;
    if (noevict < 0) { const char *e = getenv("NVMTL_IMGMEM_NOEVICT"); noevict = e && e[0] == '1'; }
    int kept = 0;
    VkDeviceMemory drop[NVMTL_IMGMEM_N]; unsigned nd = 0;
    pthread_mutex_lock(&g_imgmem_lock);
    if (g_imgmem_resume_ns) {
        VkDeviceMemory expired = nvmtl_end_resume_locked(0, -1, NULL);
        if (expired) drop[nd++] = expired;
    }
    const int same_pair = mem == g_imgmem_near_loan && g_imgmem_pair_serial &&
                          g_imgmem_pair_serial == g_imgmem_large_serial;
    const int borrowed = mem == g_imgmem_large_borrowed;
    const int shrink_loan = g_imgmem_shrink_loan != VK_NULL_HANDLE;
    const int live = nvmtl_imgmem_unmark_locked(mem);
    int fits = size <= (32ull << 20);
    if (live && !fits) {
        // A 3840 x 2160 RGBA8 private image on Navi 32 just crosses 32 MiB.
        // Admit one exact-size block only after a second retirement within a
        // second, with room under the trim threshold. Never evict a normal block.
        static VkDeviceSize last_size, pending, deferred, repeat_size;
        static uint64_t last_ns, first_ns, serial;
        static int pair_confirmed, last_reused;
        static unsigned count, threshold = 8;
        static uint64_t last_hit_serial;
        static unsigned hot_returns;
        static uint64_t restart_ns, denied_serial;
        static unsigned denied;
        static int visiting;
        if (mt >= 0 && !noevict && size <= (35ull << 20) && g_imgmem_n < NVMTL_IMGMEM_N &&
            g_imgmem_bytes <= (512ull << 20)) {
            const unsigned i = g_imgmem_large_at < g_imgmem_n ? g_imgmem_large_at : g_imgmem_n;
            // Near the trim threshold replace only the single existing
            // large block. Never spend another entry.
            const int tight = g_imgmem_bytes + size > (512ull << 20);
            const int shrink = tight && i < g_imgmem_n && !g_imgmem_large_origin && size < g_imgmem[i].size;
            // After a short reversal the smaller slot can stay hot while
            // every request for the larger member misses. Give that proven
            // pair another recovery window after four consecutive hits at the
            // smaller size. Require the last return to be a recent borrower.
            const int back = tight && i < g_imgmem_n && size > g_imgmem[i].size &&
                g_imgmem_bytes - g_imgmem[i].size + size <= (512ull << 20);
            const int repeat = back && !g_imgmem_overlap_origin && !g_imgmem_large_origin &&
                !g_imgmem_repeat_guard && !visiting && hot_returns >= 3 && g_imgmem_large_hits >= 4 &&
                size == g_imgmem_recovery_size && repeat_size == last_size &&
                last_size == g_imgmem[i].size && size == g_imgmem_large_request;
            const uint64_t now = (!tight || shrink || repeat ||
                (back && size == g_imgmem_overlap_origin)) ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;
            // The previous rejected run must already have paid a full
            // recovery cost. Only try a shorter run if both sizes were
            // busy during the same second. A pause erases that evidence.
            const int retry = repeat && restart_ns && last_hit_serial > denied_serial &&
                last_hit_serial - denied_serial >= 3 && now - restart_ns <= 1000000000ull &&
                now - last_ns <= 1000000000ull;
            const int recover = back && (size == g_imgmem_overlap_origin || retry);
            if (repeat && !retry) {
                if (denied_serial + 1 != g_imgmem_large_serial) restart_ns = denied = 0;
                denied_serial = g_imgmem_large_serial;
                if (now - last_ns <= 1000000000ull && denied < 4 && ++denied == 4) restart_ns = now;
            }
            if (tight && !shrink && !recover) count = 0;
            else if (i == g_imgmem_n) {
                // A recovery displaced the previously proven smaller size.
                // Snapshot that exact pair before a quick reversal clears
                // overlap history. A late borrower does not re-arm it.
                const int reversal = last_size == g_imgmem_overlap_origin &&
                    (last_reused || (!borrowed && !shrink_loan && !g_imgmem_large_hits));
                // A same-size burst can refill the slot before its first
                // borrower returns. Remember the old capacity for a full
                // sequence of misses, not an immediate size increase.
                if (!borrowed) {
                    // A fresh burst needs a live loan. Keep an already restored
                    // size provisional after intervening ordinary requests.
                    if (shrink_loan && size == last_size && size == g_imgmem_large_request &&
                        now - last_ns <= 1000000000ull) {
                        if (g_imgmem_large_origin) g_imgmem_overlap_origin = g_imgmem_large_origin;
                    } else if (size != g_imgmem_overlap_origin) {
                        // Only a productive recovery earns another attempt
                        // after a quick return to the exact smaller size.
                        if (size != repeat_size || size != g_imgmem_large_request ||
                            g_imgmem_large_hits < 4 || now - last_ns > 1000000000ull)
                            g_imgmem_overlap_origin = 0;
                    } else if (last_size == repeat_size) {
                        // One smaller request did not refill the slot.
                        g_imgmem_overlap_origin = 0;
                    }
                    g_imgmem_large_origin = 0;
                }
                g_imgmem_shrink_loan = VK_NULL_HANDLE;
                // A loan served the second smaller request. Keep the run
                // length so a longer burst still switches after four.
                if (same_pair && count == 1 && pending == g_imgmem_large_request &&
                    serial + 1 == g_imgmem_large_serial && now - first_ns <= 1000000000ull) {
                    serial = g_imgmem_large_serial;
                    count = 2;
                } else count = 0;
                // Only the immediately preceding large request can restore
                // the original size, under the same time and byte limits.
                fits = (last_size == size || (g_imgmem_restore && size == g_imgmem_large_request)) &&
                       now - last_ns <= 1000000000ull;
                // Restore the previously hot, exact smaller member on
                // return. Do not authorize a further visit unless the
                // larger slot was used and the smaller member remains hot.
                if (visiting && size != g_imgmem_recovery_size) {
                    if (size == repeat_size && size == g_imgmem_large_request &&
                        last_size == g_imgmem_recovery_size && now - last_ns <= 1000000000ull) {
                        fits = 1;
                        if (last_reused) {
                            restart_ns = now;
                            denied_serial = g_imgmem_large_serial;
                        }
                    }
                    visiting = 0;
                }
                // Admit only the next matching request, never a second slot.
                if (!fits && !g_imgmem_repeat_guard && reversal &&
                    last_size == g_imgmem_recovery_size && size == repeat_size &&
                    size == g_imgmem_large_request && now - last_ns <= 1000000000ull &&
                    g_imgmem_bytes + size + (35ull << 20) > (512ull << 20)) {
                    g_imgmem_paired_return = 1;
                    g_imgmem_resume_ns = now;
                    fits = 1;
                }
                // After two recoveries of this exact pair, the first return
                // of its other member need not warm up again. Require an
                // actual reuse at the previous size so one-off alternation
                // does not keep a block. Still provisional, never a second slot.
                if (!fits && g_imgmem_repeat_guard && pair_confirmed && last_reused &&
                    size == g_imgmem_large_request && now - last_ns <= 1000000000ull &&
                    g_imgmem_bytes + size + (35ull << 20) > (512ull << 20) &&
                    ((last_size == g_imgmem_recovery_size && size == repeat_size) ||
                     (last_size == repeat_size && size == g_imgmem_recovery_size))) {
                    fits = 1;
                    g_imgmem_paired_return = 1;
                }
                g_imgmem_restore = 0;
                if (!fits && size == last_size && borrowed &&
                    now - g_imgmem_borrowed_ns <= 1000000000ull) {
                    g_imgmem_resume_ns = now;
                    fits = 1;
                }
            } else if (size != g_imgmem[i].size && size == g_imgmem_large_request) {
                // Require consecutive requests and returns. Each group of
                // four must fit the one-second window even during backoff.
                if (!count || pending != size || serial + 1 != g_imgmem_large_serial ||
                    now - first_ns > 1000000000ull) {
                    count = 0;
                    first_ns = now;
                    pending = size;
                }
                serial = g_imgmem_large_serial;
                if (count && !(count & 3u)) first_ns = now;
                if (++count >= (size == deferred ? threshold : retry ? 2u : 4u) &&
                    (!shrink || count >= g_imgmem_shrink_min)) {
                    // A switch costs four misses to undo. If the slot did not
                    // earn those hits, back off only that capacity, leaving
                    // the previous hot size free to return at normal cost.
                    if (size != deferred) {
                        if (g_imgmem_large_hits < 4) {
                            if (deferred != g_imgmem[i].size) threshold = 8;
                            else if (threshold < 64) threshold *= 2;
                            deferred = g_imgmem[i].size;
                        } else deferred = 0;
                    }
                    g_imgmem_large_hits = 0;
                    restart_ns = denied = 0;
                    count = 0;
                    // Repeated recovery has displaced the old hot size.
                    // Guard against retaining either size across a reversal.
                    // A retry is one excursion, not permission to discard
                    // the smaller block on every subsequent size change.
                    visiting = retry;
                    if (!retry && recover && repeat_size == g_imgmem[i].size) g_imgmem_repeat_guard = 1;
                    pair_confirmed = !retry && recover && repeat_size == g_imgmem[i].size &&
                                     g_imgmem_recovery_size == size;
                    g_imgmem_recovery_size = recover ? size : 0;
                    repeat_size = recover ? g_imgmem[i].size : 0;
                    if (!recover) g_imgmem_overlap_origin = 0;
                    g_imgmem_large_origin = shrink ? g_imgmem[i].size : 0;
                    drop[nd++] = g_imgmem[i].mem;
                    g_imgmem_bytes -= g_imgmem[i].size;
                    nvmtl_imgmem_remove_locked(i, 1); g_imgmem_evicted++;
                    fits = 1;
                }
            } else count = 0;
            if (fits || (!tight && i == g_imgmem_n)) {
                // Release the larger substitute before any other request.
                // Limit temporary returns to the pressure window. Leave
                // this mode when any other large block would fit as well.
                if (fits && g_imgmem_bytes + size + (35ull << 20) <= (512ull << 20)) {
                    g_imgmem_repeat_guard = 0;
                    g_imgmem_recovery_size = 0;
                }
                if (!g_imgmem_recovery_size) visiting = 0;
                if (fits && (size == g_imgmem_overlap_origin || g_imgmem_repeat_guard || visiting))
                    g_imgmem_resume_ns = now;
                last_reused = borrowed && now - g_imgmem_borrowed_ns <= 1000000000ull;
                // Never combine hits across a miss, a gap in the large
                // request sequence, a capacity change or a long pause.
                if (!last_reused || !fits) hot_returns = 0;
                else if (size != last_size || last_hit_serial + 1 != g_imgmem_large_serial ||
                         now - last_ns > 1000000000ull) hot_returns = 1;
                else if (hot_returns < 4) ++hot_returns;
                last_hit_serial = g_imgmem_large_serial;
                last_size = size;
                last_ns = now;
            }
        } else count = 0;
        if (!fits) g_imgmem_big++;
    }
    if (live && mt >= 0 && fits && size <= NVMTL_IMGMEM_CAP) {
        // Only sample large pools, under the existing lock. New entries form
        // a suffix in this oldest-first list. Date them at observation, never
        // at the last sample, so a long pause cannot age a newly parked block.
        static unsigned large_puts;
        static uint64_t next_trim_ns;
        int stale = 0;
        unsigned first_drop = 0;
        if (!noevict && g_imgmem_n && g_imgmem_bytes + size > (512ull << 20) && !(++large_puts & 63u)) {
            const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            const uint32_t sec = (uint32_t)(now / 1000000000ull);
            for (unsigned i = g_imgmem_n; i && !g_imgmem[i - 1].observed_s; --i)
                g_imgmem[i - 1].observed_s = sec;
            const uint32_t oldest = g_imgmem[0].observed_s;
            if (sec > oldest && sec - oldest > 60 && now >= next_trim_ns) {
                stale = 1;
                next_trim_ns = now + 1000000000ull;
                // A queue of tiny retired blocks can delay reclaim for minutes.
                // Keep FIFO at the hard caps. Otherwise spend the same single
                // drop on a larger cold block only if it fits the excess.
                if (g_imgmem_n < NVMTL_IMGMEM_N && g_imgmem_bytes + size <= NVMTL_IMGMEM_CAP) {
                    const VkDeviceSize excess = g_imgmem_bytes + size - (512ull << 20);
                    for (unsigned k = 1; k < g_imgmem_n && g_imgmem[first_drop].size < excess; ++k) {
                        const uint32_t seen = g_imgmem[k].observed_s;
                        if (!seen || sec <= seen || sec - seen <= 60) break;
                        if (g_imgmem[k].size > g_imgmem[first_drop].size && g_imgmem[k].size <= excess)
                            first_drop = k;
                    }
                }
            }
        }
        // Release at most one extra block per second. The hard caps and the
        // separate out-of-memory retry still work even when trim is throttled.
        if (!noevict)
            while (g_imgmem_n && ((!nd && stale) || g_imgmem_n >= NVMTL_IMGMEM_N || g_imgmem_bytes + size > NVMTL_IMGMEM_CAP)) {
                const unsigned at = nd ? 0 : first_drop;
                drop[nd++] = g_imgmem[at].mem; g_imgmem_bytes -= g_imgmem[at].size;
                nvmtl_imgmem_remove_locked(at, 1); g_imgmem_evicted++; }
        if (g_imgmem_n < NVMTL_IMGMEM_N && g_imgmem_bytes + size <= NVMTL_IMGMEM_CAP) {
            if (mt == g_imgmem_fit.mt && size == g_imgmem_fit.high)
                g_imgmem_fit_at = g_imgmem_n;
            if (mt == g_imgmem_fit.mt && size >= g_imgmem_fit.low && size < g_imgmem_fit.high)
                g_imgmem_fit.low = size + 1;
            g_imgmem[g_imgmem_n].mem = mem; g_imgmem[g_imgmem_n].size = size; g_imgmem[g_imgmem_n].mt = mt;
            if (size > (32ull << 20)) g_imgmem_large_at = g_imgmem_n;
            g_imgmem[g_imgmem_n].observed_s = 0; g_imgmem_n++;
            g_imgmem_bytes += size; g_imgmem_kept++; kept = 1; }
    }
    pthread_mutex_unlock(&g_imgmem_lock);
    for (unsigned k = 0; k < nd; k++) pvkFreeMemory(g_dev, drop[k], NULL);
    return kept;
}
// Only after a real device-local allocation failure. Remove the oldest
// retired blocks under the recycler lock, then let the driver release them
// outside it. All entries came from the default device-local memory type.
static int nvmtl_imgmem_trim_for_retry(VkDeviceSize want)
{
    const char *e = getenv("NVMTL_IMGMEM_NOEVICT");
    if ((e && e[0] == '1') || !want) return 0;
    VkDeviceMemory drop[NVMTL_IMGMEM_N];
    unsigned n = 0;
    VkDeviceSize bytes = 0;
    pthread_mutex_lock(&g_imgmem_lock);
    while (n < g_imgmem_n && bytes < want) {
        bytes += g_imgmem[n].size;
        drop[n] = g_imgmem[n].mem;
        ++n;
    }
    if (n) {
        // A pressure reset must not tag the next cold admission.
        if (n == g_imgmem_n) {
            g_imgmem_overlap_origin = 0;
            g_imgmem_repeat_guard = 0;
            g_imgmem_recovery_size = 0;
            g_imgmem_paired_return = 0;
        }
        nvmtl_imgmem_remove_locked(0, n);
        g_imgmem_bytes -= bytes;
        g_imgmem_evicted += n;
    }
    pthread_mutex_unlock(&g_imgmem_lock);
    for (unsigned i = 0; i < n; ++i) pvkFreeMemory(g_dev, drop[i], NULL);
    return n != 0;
}
// A non-default image allocation bypasses take(). Do not leave a
// speculative first return consuming capacity alongside that image.
static void nvmtl_imgmem_cancel_pair(void)
{
    pthread_mutex_lock(&g_imgmem_lock);
    VkDeviceMemory expired = g_imgmem_paired_return ?
        nvmtl_end_resume_locked(0, -1, NULL) : VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_imgmem_lock);
    if (expired) pvkFreeMemory(g_dev, expired, NULL);
}

// SPDX-License-Identifier: MIT
#include <assert.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvmtl_vk.h"

#define TEST_POOL_N 96
#define TEST_POOL_BYTES (128ull << 20)
#define WS_IMGPOOL_EMPTY    0u
#define WS_IMGPOOL_CLEANING 1u
#define WS_IMGPOOL_READY    2u
#define WS_IMGPOOL_EVICT    3u
#define TEST_LAYOUT_SRO     5u /* VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */

typedef struct {
    nvk_image img;
    uint64_t seq;
    uint8_t state;
} ws_imgslot_t;

static ws_imgslot_t g_pool[TEST_POOL_N];
static unsigned g_pool_n;
static uint64_t g_pool_bytes, g_pool_seq;
static uint64_t g_pool_hit, g_pool_miss, g_pool_evict, g_pool_scrub_ok, g_pool_scrub_fail;
static unsigned g_bl_forgotten, g_freed;
static uintptr_t g_last_forgotten;

static void reset_pool(void) {
    memset(g_pool, 0, sizeof g_pool);
    g_pool_n = 0;
    g_pool_bytes = g_pool_seq = 0;
    g_pool_hit = g_pool_miss = g_pool_evict = g_pool_scrub_ok = g_pool_scrub_fail = 0;
    g_bl_forgotten = g_freed = 0;
    g_last_forgotten = 0;
}

static void fake_bl_forget(const void *view) {
    g_bl_forgotten++;
    g_last_forgotten = (uintptr_t)view;
}

static int is_color_fmt(uint32_t fmt) {
    /* VK_FORMAT_D16_UNORM(124)..VK_FORMAT_D32_SFLOAT_S8_UINT(130) are depth/stencil */
    return !(fmt >= 124u && fmt <= 130u);
}

static uint64_t pool_evict(uint32_t prefer_ws_rt, uint64_t need_bytes) {
    uint64_t freed = 0;
    while (need_bytes == 0 || freed < need_bytes) {
        int pick = -1;
        uint64_t best_seq = UINT64_MAX;
        for (unsigned i = 0; i < TEST_POOL_N; i++) {
            if (g_pool[i].state != WS_IMGPOOL_READY) continue;
            if (prefer_ws_rt != 0 && g_pool[i].img.ws_rt != prefer_ws_rt) continue;
            if (g_pool[i].seq < best_seq) {
                best_seq = g_pool[i].seq;
                pick = (int)i;
            }
        }
        if (pick < 0) break;
        freed += g_pool[pick].img.alloc;
        g_pool_bytes -= g_pool[pick].img.alloc;
        g_pool_evict++;
        g_freed++;
        g_pool_n--;
        memset(&g_pool[pick], 0, sizeof g_pool[pick]);
    }
    if (need_bytes == 0) {
        for (unsigned i = 0; i < TEST_POOL_N; i++) {
            if (g_pool[i].state != WS_IMGPOOL_CLEANING) continue;
            if (prefer_ws_rt != 0 && g_pool[i].img.ws_rt != prefer_ws_rt) continue;
            g_pool[i].state = WS_IMGPOOL_EVICT;
        }
    }
    return freed;
}

static void pool_scrub_slot(unsigned idx, uint64_t expected_seq, int scrub_rc) {
    if (idx >= TEST_POOL_N || g_pool[idx].seq != expected_seq) return;
    if (g_pool[idx].state == WS_IMGPOOL_EVICT) {
        g_pool_bytes -= g_pool[idx].img.alloc;
        g_pool_evict++;
        g_freed++;
        g_pool_n--;
        memset(&g_pool[idx], 0, sizeof g_pool[idx]);
        return;
    }
    if (g_pool[idx].state != WS_IMGPOOL_CLEANING) return;
    nvk_image work = g_pool[idx].img;
    if (scrub_rc == 0) work.layout = TEST_LAYOUT_SRO;

    if (g_pool[idx].seq == expected_seq && g_pool[idx].state == WS_IMGPOOL_CLEANING && scrub_rc == 0) {
        g_pool[idx].img.layout = work.layout;
        g_pool[idx].state = WS_IMGPOOL_READY;
        g_pool_scrub_ok++;
        return;
    }
    if (g_pool[idx].seq == expected_seq &&
        (g_pool[idx].state == WS_IMGPOOL_CLEANING || g_pool[idx].state == WS_IMGPOOL_EVICT)) {
        g_pool_bytes -= g_pool[idx].img.alloc;
        g_pool_n--;
        if (scrub_rc != 0) g_pool_scrub_fail++;
        else g_pool_evict++;
        g_freed++;
        memset(&g_pool[idx], 0, sizeof g_pool[idx]);
    }
}

static int pool_take(uint32_t ws_rt, uint32_t w, uint32_t h, uint32_t vkfmt, uint32_t bpp, int a8,
                     uint32_t mips, int storage, uint32_t mtl_type, uint32_t layers, nvk_image *out) {
    if (mtl_type != 2u || (mips && mips != 1u) || layers != 1u) return 0;
    const uint32_t nbpp = bpp ? bpp : 4;
    const uint32_t nmips = mips ? mips : 1;
    const uint32_t nst = (storage && !a8) ? 1u : 0u;
    int best = -1;
    uint64_t best_seq = 0;
    for (unsigned idx = 0; idx < TEST_POOL_N; idx++) {
        const ws_imgslot_t *s = &g_pool[idx];
        if (s->state != WS_IMGPOOL_READY) continue;
        const nvk_image *e = &s->img;
        if (e->ws_rt == ws_rt && e->w == w && e->h == h && e->fmt == vkfmt && e->bpp == nbpp &&
            e->ws_a8 == (uint32_t)a8 && e->mips == nmips && e->storage == nst &&
            e->mtl_type == mtl_type && e->layers == layers && e->bw <= 1 && e->bh <= 1) {
            if (s->seq > best_seq) {
                best_seq = s->seq;
                best = (int)idx;
            }
        }
    }
    if (best >= 0) {
        *out = g_pool[best].img;
        out->up_token = 0;
        g_pool_bytes -= out->alloc;
        g_pool_n--;
        memset(&g_pool[best], 0, sizeof g_pool[best]);
        g_pool_hit++;
        return 1;
    }
    g_pool_miss++;
    return 0;
}

static int pool_put(nvk_image *i, unsigned *out_idx, uint64_t *out_seq) {
    if ((i->ws_rt != 1u && i->ws_rt != 2u) ||
        i->placed || i->sysmem || i->vpair || i->samples > 1 ||
        i->bw > 1 || i->bh > 1 || i->mtl_type != 2u || i->mips != 1u || i->layers != 1u ||
        !is_color_fmt(i->fmt) ||
        !i->img || !i->mem || !i->view ||
        i->alloc == 0 || i->alloc > (64ull << 20))
        return 0;
    fake_bl_forget(i->view);
    while (g_pool_n >= TEST_POOL_N || g_pool_bytes + i->alloc > TEST_POOL_BYTES) {
        int ev = -1;
        uint64_t best_seq = UINT64_MAX;
        for (unsigned k = 0; k < TEST_POOL_N; k++) {
            if (g_pool[k].state == WS_IMGPOOL_READY && g_pool[k].seq < best_seq) {
                best_seq = g_pool[k].seq;
                ev = (int)k;
            }
        }
        if (ev < 0) break;
        g_pool_bytes -= g_pool[ev].img.alloc;
        g_pool_evict++;
        g_freed++;
        g_pool_n--;
        memset(&g_pool[ev], 0, sizeof g_pool[ev]);
    }
    int pick = -1;
    for (unsigned k = 0; k < TEST_POOL_N; k++) {
        if (g_pool[k].state == WS_IMGPOOL_EMPTY) { pick = (int)k; break; }
    }
    if (pick < 0 || g_pool_bytes + i->alloc > TEST_POOL_BYTES) return 0;
    nvk_image item = *i;
    item.up_token = 0;
    g_pool[pick].img = item;
    g_pool[pick].seq = ++g_pool_seq;
    g_pool[pick].state = WS_IMGPOOL_CLEANING;
    g_pool_n++;
    g_pool_bytes += item.alloc;
    if (out_idx) *out_idx = (unsigned)pick;
    if (out_seq) *out_seq = g_pool[pick].seq;
    memset(i, 0, sizeof *i);
    return 1;
}

static nvk_image make_img(uintptr_t tag, uint32_t ws_rt, uint32_t w, uint32_t h, uint32_t fmt, uint32_t bw, uint32_t bh, size_t alloc) {
    nvk_image im = {0};
    im.img = (void *)(0x1000u + tag);
    im.mem = (void *)(0x2000u + tag);
    im.view = (void *)(0x3000u + tag);
    im.ws_rt = ws_rt;
    im.w = w; im.h = h; im.fmt = fmt; im.bpp = 4; im.mips = 1;
    im.mtl_type = 2; im.layers = 1; im.bw = bw; im.bh = bh;
    im.alloc = alloc; im.layout = 2; im.up_token = 77;
    return im;
}

int main(void) {
    /* Case 1: put calls bl_forget and sets CLEANING; take MUST miss while CLEANING */
    {
        reset_pool();
        nvk_image im = make_img(1, 1, 2560, 1440, 44, 1, 1, 15u << 20);
        unsigned idx = 0; uint64_t seq = 0;
        assert(pool_put(&im, &idx, &seq) == 1);
        assert(g_bl_forgotten == 1 && g_last_forgotten == 0x3001u);
        assert(g_pool[idx].state == WS_IMGPOOL_CLEANING);
        assert(im.img == NULL);
        nvk_image got = {0};
        assert(pool_take(1, 2560, 1440, 44, 4, 0, 1, 0, 2, 1, &got) == 0);
        assert(g_pool_miss == 1 && g_pool_hit == 0);
    }

    /* Case 2: scrub succeeds -> READY, layout preserved (SRO, NOT 0), up_token=0, LIFO preferred */
    {
        reset_pool();
        unsigned i1 = 0, i2 = 0; uint64_t s1 = 0, s2 = 0;
        nvk_image a = make_img(10, 1, 1920, 1080, 44, 1, 1, 8u << 20);
        nvk_image b = make_img(11, 1, 1920, 1080, 44, 1, 1, 8u << 20);
        assert(pool_put(&a, &i1, &s1) == 1);
        assert(pool_put(&b, &i2, &s2) == 1);
        pool_scrub_slot(i1, s1, 0);
        pool_scrub_slot(i2, s2, 0);
        assert(g_pool_scrub_ok == 2);

        nvk_image got = {0};
        assert(pool_take(1, 1920, 1080, 44, 4, 0, 1, 0, 2, 1, &got) == 1);
        assert(got.img == (void *)(0x1000u + 11)); /* LIFO: b first */
        assert(got.layout == TEST_LAYOUT_SRO);
        assert(got.up_token == 0);
        assert(pool_take(1, 1920, 1080, 44, 4, 0, 1, 0, 2, 1, &got) == 1);
        assert(got.img == (void *)(0x1000u + 10));
        assert(got.layout == TEST_LAYOUT_SRO);
        assert(g_pool_n == 0 && g_pool_bytes == 0);
    }

    /* Case 3: scrub failure -> destroyed, scrub_fail=1, parked=0, bytes=0 */
    {
        reset_pool();
        unsigned idx = 0; uint64_t seq = 0;
        nvk_image a = make_img(20, 2, 2560, 1440, 44, 1, 1, 15u << 20);
        assert(pool_put(&a, &idx, &seq) == 1);
        pool_scrub_slot(idx, seq, -1);
        assert(g_pool_scrub_fail == 1 && g_pool_scrub_ok == 0);
        assert(g_freed == 1 && g_pool_n == 0 && g_pool_bytes == 0);
    }

    /* Case 4: evict(0,0) while CLEANING -> marks EVICT, does not free yet; scrub completion frees it */
    {
        reset_pool();
        unsigned idx = 0; uint64_t seq = 0;
        nvk_image a = make_img(30, 1, 1280, 720, 44, 1, 1, 4u << 20);
        assert(pool_put(&a, &idx, &seq) == 1);
        assert(pool_evict(0, 0) == 0);
        assert(g_pool[idx].state == WS_IMGPOOL_EVICT);
        assert(g_freed == 0 && g_pool_n == 1);
        pool_scrub_slot(idx, seq, 0);
        assert(g_pool_scrub_ok == 0 && g_pool_evict == 1 && g_freed == 1);
        assert(g_pool_n == 0 && g_pool_bytes == 0);
    }

    /* Case 5: Ineligible images rejected */
    {
        reset_pool();
        nvk_image bad;
        bad = make_img(40, 1, 256, 256, 44, 1, 1, 1u << 20); bad.mips = 2; assert(pool_put(&bad, NULL, NULL) == 0);
        bad = make_img(41, 1, 256, 256, 44, 1, 1, 1u << 20); bad.layers = 2; assert(pool_put(&bad, NULL, NULL) == 0);
        bad = make_img(42, 1, 256, 256, 44, 1, 1, 1u << 20); bad.mtl_type = 3; assert(pool_put(&bad, NULL, NULL) == 0);
        bad = make_img(43, 1, 256, 256, 126, 1, 1, 1u << 20); assert(pool_put(&bad, NULL, NULL) == 0); /* D32_SFLOAT */
        bad = make_img(44, 1, 256, 256, 129, 1, 1, 1u << 20); assert(pool_put(&bad, NULL, NULL) == 0); /* D24_S8 */
        bad = make_img(45, 1, 256, 256, 131, 4, 4, 1u << 20); assert(pool_put(&bad, NULL, NULL) == 0); /* BC */
        bad = make_img(46, 1, 256, 256, 44, 1, 1, 1u << 20); bad.placed = 1; assert(pool_put(&bad, NULL, NULL) == 0);
        bad = make_img(47, 1, 256, 256, 44, 1, 1, 1u << 20); bad.sysmem = 1; assert(pool_put(&bad, NULL, NULL) == 0);
        bad = make_img(48, 0, 256, 256, 44, 1, 1, 1u << 20); assert(pool_put(&bad, NULL, NULL) == 0);
        assert(g_bl_forgotten == 0 && g_pool_n == 0);
    }

    /* Case 6: FIFO eviction on >96 / >128MiB skips CLEANING; full of CLEANING -> put returns 0 */
    {
        reset_pool();
        for (unsigned k = 0; k < 96; k++) {
            nvk_image im = make_img(100 + k, 1, 64 + k, 64, 44, 1, 1, 1u << 20);
            unsigned idx = 0; uint64_t seq = 0;
            assert(pool_put(&im, &idx, &seq) == 1);
            if (k >= 1) pool_scrub_slot(idx, seq, 0); /* slot 0 remains CLEANING */
        }
        assert(g_pool_n == 96);
        nvk_image extra = make_img(300, 1, 512, 512, 44, 1, 1, 1u << 20);
        assert(pool_put(&extra, NULL, NULL) == 1);
        /* Slot 0 (CLEANING) must survive; oldest READY (k=1, w=65) was evicted */
        assert(g_pool[0].state == WS_IMGPOOL_CLEANING);
        assert(g_pool_evict == 1 && g_pool_n == 96);

        reset_pool();
        for (unsigned k = 0; k < 96; k++) {
            nvk_image im = make_img(400 + k, 1, 64 + k, 64, 44, 1, 1, 1u << 20);
            assert(pool_put(&im, NULL, NULL) == 1); /* all stay CLEANING */
        }
        nvk_image overflow = make_img(999, 1, 256, 256, 44, 1, 1, 1u << 20);
        assert(pool_put(&overflow, NULL, NULL) == 0);
        assert(overflow.img != NULL);

        /* Byte cap 128 MiB */
        reset_pool();
        for (unsigned k = 0; k < 4; k++) {
            nvk_image im = make_img(500 + k, 2, 1000 + k, 1000, 44, 1, 1, 32ull << 20);
            unsigned idx = 0; uint64_t seq = 0;
            assert(pool_put(&im, &idx, &seq) == 1);
            pool_scrub_slot(idx, seq, 0);
        }
        nvk_image fifth = make_img(504, 2, 1004, 1000, 44, 1, 1, 32ull << 20);
        assert(pool_put(&fifth, NULL, NULL) == 1);
        assert(g_pool_bytes == (128ull << 20) && g_pool_evict == 1 && g_pool_n == 4);
    }

    /* Case 7: Cross-bucket isolation (ws_rt=1 vs ws_rt=2) */
    {
        reset_pool();
        unsigned idx = 0; uint64_t seq = 0;
        nvk_image surf = make_img(600, 2, 3840, 2160, 44, 1, 1, 32u << 20);
        assert(pool_put(&surf, &idx, &seq) == 1);
        pool_scrub_slot(idx, seq, 0);
        nvk_image got = {0};
        assert(pool_take(1, 3840, 2160, 44, 4, 0, 1, 0, 2, 1, &got) == 0);
        assert(pool_take(2, 3840, 2160, 44, 4, 0, 1, 0, 2, 1, &got) == 1);
        assert(got.layout == TEST_LAYOUT_SRO);
    }

    puts("PASS test_m50r_ws_imgpool_scrub (all 7 cases)");
    return 0;
}

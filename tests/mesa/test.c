/* SPDX-License-Identifier: MIT */
#include "ac_darwin_kext.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

/* No IOKit connection in this test. */
int acd_kext_open_iokit(struct acd_kext **out) { (void)out; return -ENODEV; }
int acd_mock_open(struct acd_kext **out) { (void)out; return -ENODEV; }

enum { CAP = 16, ACK = 8, PRIVATE = 16, PREFER = 0x40000000, SYSTEM = 0x20000000 };
static const struct n48n_gem_create_in request = {34u << 20, 65536, 4, 64};

struct sim {
   unsigned flags, queries, allocs, nout;
   uint64_t bits, domain, handle, size;
   int query_error, bo_error;
   struct n48n_gem_create_in wire;
};

static int
dispatch(void *ctx, uint32_t sel, const uint64_t *si, uint32_t ni, const void *in, size_t len,
         uint64_t *out, uint32_t *nout, void *blob, size_t *bytes)
{
   struct sim *s = ctx;
   assert(!si && !ni);
   if (sel == 1) {
      assert(!in && !len && !out && !nout && blob && bytes && *bytes == 192);
      ++s->queries;
      struct n48n_info *q = blob;
      q->flags = s->flags;
      q->abi_version = 1;
      return s->query_error;
   }
   assert(sel == 3 && in && len == 32 && out && nout && *nout == 4 && !blob && !bytes);
   s->allocs++;
   memcpy(&s->wire, in, len);
   *nout = s->nout;
   out[0] = s->handle;
   out[1] = s->size;
   out[2] = s->domain;
   out[3] = s->bits;
   return s->bo_error;
}

static const struct acd_kext_ops ops = {.call=dispatch};
static const struct sim good = {
   .flags = CAP, .nout = 4, .bits = 6 | ACK | PRIVATE, .domain = 4, .handle = 17, .size = 34u << 20
};

static int
allocate(struct sim *s, struct n48n_gem_create_in wanted, int tagged)
{
   struct acd_kext *k = acd_kext_create(&ops, s);
   assert(k);
   const struct n48n_gem_create_in original = wanted;
   struct acd_bo_created got = {0};
   int r = acd_kext_bo_create(k, &wanted, &got);
   acd_kext_destroy(k);
   assert(!memcmp(&original, &wanted, sizeof(wanted)));
   if (tagged) wanted.domain_flags |= 2 | PREFER;
   assert(!memcmp(&s->wire, &wanted, sizeof(wanted)));
   if (!r) assert(got.handle == s->handle && got.bits == (uint32_t)s->bits && got.size == s->size);
   return r;
}

static void
trial(struct sim s, struct n48n_gem_create_in wanted, int queries, int tagged, int result, int placed)
{
   assert(radv_darwin_private_begin() == 1);
   assert(allocate(&s, wanted, tagged) == result);
   assert(s.queries == (unsigned)queries && s.allocs == 1);
   assert(radv_darwin_private_end() == placed);
   assert(radv_darwin_private_end() == 0);
}

static void *worker(void *unused)
{
   (void)unused;
   struct sim s = good;
   assert(!radv_darwin_private_end());
   assert(!allocate(&s, request, 0) && !s.queries);
   trial(good, request, 1, 1, 0, 1);
   return NULL;
}

int main(void)
{
   struct sim s = good;
   assert(!allocate(&s, request, 0) && !s.queries);
   assert(!radv_darwin_private_end());
   assert(radv_darwin_private_begin() && !radv_darwin_private_end());
   assert(radv_darwin_private_begin() && !radv_darwin_private_begin());
   assert(!allocate(&s, request, 0) && !radv_darwin_private_end());
   trial(good, request, 1, 1, 0, 1);
   struct n48n_gem_create_in alt = request;
   alt.domain_flags |= 2;
   trial(good, alt, 1, 1, 0, 1);
   for (int d = 2; d <= 6; d += 4) {
      alt = request; alt.domains = d;
      trial(good, alt, 0, 0, 0, 0);
   }
   /* Actual placement heap from RADV: preferred VRAM with GTT spill and NO_CPU_ACCESS. */
   const struct n48n_gem_create_in spill = {34u << 20, 65536, 6, 0xc2};
   s = good;
   assert(!allocate(&s, spill, 0) && !s.queries);
   trial(good, spill, 1, 1, 0, 1);
   s = good; s.flags = 0; trial(s, spill, 1, 0, 0, 0);
   s = good; s.bits = 3 | ACK; trial(s, spill, 1, 1, 0, 0);
   s = good; s.domain = 2; trial(s, spill, 1, 1, 0, 0);
   for (int d = 0; d < 16; ++d) {
      if (d == 4 || d == 6) continue;
      alt = spill; alt.domains = d;
      trial(good, alt, 0, 0, 0, 0);
   }
   const uint64_t reject[] = {1, 3, SYSTEM, PREFER, N48N_GEM_ENCRYPTED, N48N_GEM_PREEMPTIBLE,
                              N48N_GEM_CP_MQD_GFX9, N48N_GEM_VIRTIO_SHARED};
   for (size_t i = 0; i < sizeof(reject)/sizeof(*reject); ++i) {
      alt = spill; alt.domain_flags |= reject[i];
      trial(good, alt, 0, 0, 0, 0);
      alt = request; alt.domain_flags |= reject[i];
      trial(good, alt, 0, 0, 0, 0);
   }
   s = good; s.flags = 0; trial(s, request, 1, 0, 0, 0);
   s = good; s.flags |= 1; trial(s, request, 1, 0, 0, 0);
   s = good; s.query_error = (int)ACD_KR_NOT_PERMITTED; trial(s, request, 1, 0, 0, 0);
   s = good; s.bo_error = (int)ACD_KR_NO_MEMORY; trial(s, request, 1, 1, -ENOMEM, 0);
   s = good; s.nout = 3; trial(s, request, 1, 1, -EIO, 0);
   s = good; s.handle = 0; trial(s, request, 1, 1, -EIO, 0);
   s = good; s.size = 1024; trial(s, request, 1, 1, 0, 0);
   s = good; s.domain = 2; trial(s, request, 1, 1, 0, 0);
   const uint64_t bad[] = {0, 6, 6 | ACK, 6 | PRIVATE, 7 | ACK | PRIVATE};
   for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
      s = good; s.bits = bad[i]; trial(s, request, 1, 1, 0, 0);
   }
   s = good;
   assert(radv_darwin_private_begin());
   assert(!allocate(&s, request, 1));
   assert(!allocate(&s, request, 0));
   assert(!radv_darwin_private_end() && s.queries == 1 && s.allocs == 2);

   /* Another thread sees an idle window while this thread remains armed. */
   s = good;
   pthread_t t;
   assert(radv_darwin_private_begin());
   assert(!pthread_create(&t, NULL, worker, NULL) && !pthread_join(t, NULL));
   assert(!allocate(&s, request, 1) && radv_darwin_private_end());
   assert(!allocate(&s, request, 0) && s.queries == 1);
   puts("PASS policy capabilities, allocation flags, ACK, fallback, malformed replies, TLS and nesting");
}

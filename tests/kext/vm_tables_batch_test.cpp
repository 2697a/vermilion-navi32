// SPDX-License-Identifier: MIT
// vm_tables_batch_test.cpp: host test for cache-line coalesced PTE flushes, chunked map/unmap, and multi-chunk undo.
//
//   c++ -std=c++17 -Wall -Wextra -I src/vermilion-boot -o /tmp/vm_tables_batch_test \
//     tests/kext/vm_tables_batch_test.cpp && /tmp/vm_tables_batch_test
#include "PhxVmTables.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

using namespace phxvm;

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct SimEnv {
    static constexpr uint32_t kPoolTables = 256;
    static constexpr uint64_t kPoolPhys = 0x10000000ull;
    alignas(4096) uint8_t pool[kPoolTables * 4096];
    std::vector<uint8_t> shBuf;
    Shadow sh{};
    uint32_t nextChunk = 0;
    int reclaimMode = 1;
    uint32_t keepCnt = 1;
    uint64_t seqEmitted = 10, seqRetired = 10;
    uint32_t ev[EvCount] = {};
    uint64_t flushCalls = 0;
    std::set<uintptr_t> flushedLines;

    uint64_t poolPhys = kPoolPhys;
    uint8_t *poolCpu = nullptr;
    Shadow *shPtr = nullptr;

    SimEnv() {
        std::memset(pool, 0, sizeof(pool));
        shBuf.assign(Shadow::bytes(kPoolTables), 0);
        sh.carve(shBuf.data(), kPoolTables);
        poolCpu = pool;
        shPtr = &sh;
    }

    uint64_t tablePhys(Ctx &c, uint32_t i) {
        const uint32_t k = i / kChunkPages;
        if (k >= kChunks) return 0;
        if (!c.chunk[k]) {
            if ((nextChunk + 1) * kChunkPages > kPoolTables) return 0;
            const uint64_t off = static_cast<uint64_t>(nextChunk) * kChunkBytes;
            nextChunk++;
            c.chunk[k] = pool + off;
            c.chunkPhys[k] = kPoolPhys + off;
        }
        return c.chunkPhys[k] + static_cast<uint64_t>(i % kChunkPages) * 4096;
    }
    void flush(const volatile void *p) {
        flushCalls++;
        flushedLines.insert(reinterpret_cast<uintptr_t>(p) & ~uintptr_t{63});
    }
    void event(Ev e) { ev[e]++; }
    int mode() const { return reclaimMode; }
    uint32_t keep() const { return keepCnt; }
    uint64_t emitted() const { return seqEmitted; }
    uint64_t retired() const { return seqRetired; }
};

struct WrapEnv {
    SimEnv *s;
    Shadow *sh;
    uint64_t poolPhys;
    uint8_t *poolCpu;
    uint64_t tablePhys(Ctx &c, uint32_t i) { return s->tablePhys(c, i); }
    void flush(const volatile void *p) const { s->flush(p); }
    void event(Ev e) const { s->event(e); }
    int mode() const { return s->mode(); }
    uint32_t keep() const { return s->keep(); }
    uint64_t emitted() const { return s->emitted(); }
    uint64_t retired() const { return s->retired(); }
};

static std::set<uintptr_t> touchedLines(WrapEnv &e, Ctx &c, uint64_t va, uint64_t size) {
    std::set<uintptr_t> out;
    for (uint64_t p = 0; p < size; p += 4096) {
        uint64_t *pt = pte(e, c, va + p, false, nullptr);
        if (pt) out.insert(reinterpret_cast<uintptr_t>(pt) & ~uintptr_t{63});
    }
    return out;
}

int main() {
    SimEnv sim;
    WrapEnv e{&sim, sim.shPtr, sim.poolPhys, sim.poolCpu};
    Ctx c{};
    c.phys = sim.tablePhys(c, 0);
    c.pages = SimEnv::kPoolTables;
    c.used = 1;
    c.busy = true;
    reset(e, c);

    // 1. Unaligned start (3 pages into a cache line) across 2 leaf tables (3 MiB = 768 pages).
    const uint64_t va0 = 0x10000000ull + 3 * 4096ull;
    const uint64_t sz0 = 3ull << 20;
    bool noPage = false;
    sim.flushCalls = 0;
    sim.flushedLines.clear();
    const uint64_t mapped = map(e, c, va0, sz0, [](uint64_t p) { return (0x20000000ull + p) | 0x77ull; }, &noPage);
    CHECK(mapped == sz0);
    CHECK(!noPage);
    // Every modified 64-byte PTE cache line must be flushed, and coalescing should cut flushes ~8x (<= 105 vs 768).
    auto lines = touchedLines(e, c, va0, sz0);
    CHECK(lines.size() >= 96);
    for (uintptr_t ln : lines)
        CHECK(sim.flushedLines.count(ln) == 1);
    CHECK(sim.flushCalls <= lines.size() + 4);
    CHECK(sim.flushCalls < 120);

    // Verify all 768 PTE values.
    for (uint64_t p = 0; p < sz0; p += 4096) {
        uint64_t *pt = pte(e, c, va0 + p, false, nullptr);
        CHECK(pt && *pt == ((0x20000000ull + p) | 0x77ull));
    }

    // 2. Chunked 2 MiB unmap: flushes every cache line, leaves 0 live PTEs, and reclaims empty leaves.
    sim.flushCalls = 0;
    sim.flushedLines.clear();
    const uint64_t slice = 2ull << 20;
    for (uint64_t off = 0; off < sz0; off += slice) {
        const uint64_t n = sz0 - off > slice ? slice : (sz0 - off);
        (void)unmap(e, c, va0 + off, n);
    }
    for (uintptr_t ln : lines)
        CHECK(sim.flushedLines.count(ln) == 1);
    CHECK(sim.flushCalls < 130);
    Census z = census(e, c, sim.seqRetired);
    CHECK(z.livePtes == 0);
    CHECK(c.parked >= 1);

    // 3. Multi-chunk map with mid-second-chunk failure + full undo across both chunks.
    const uint64_t va1 = 0x40000000ull;
    const uint64_t chunk = 512ull << 10;   // 128 pages, matching kVmBatchPages
    const uint64_t m1 = map(e, c, va1, chunk, [](uint64_t p) { return (0x30000000ull + p) | 0x77ull; }, &noPage);
    CHECK(m1 == chunk);
    // Second chunk fails at page 17 (value returns 0).
    sim.flushedLines.clear();
    const uint64_t m2 = map(e, c, va1 + chunk, chunk,
                            [](uint64_t p) { return p == 17 * 4096 ? 0ull : ((0x30080000ull + p) | 0x77ull); },
                            &noPage);
    CHECK(m2 == 17 * 4096);
    CHECK(noPage);
    // Caller undoes first chunk (matching PhxBringup::vmMap failure path).
    auto firstLines = touchedLines(e, c, va1, chunk);
    sim.flushedLines.clear();
    undo(e, c, va1, chunk);
    for (uintptr_t ln : firstLines)
        CHECK(sim.flushedLines.count(ln) == 1);
    for (uint64_t p = 0; p < 2 * chunk; p += 4096) {
        uint64_t *pt = pte(e, c, va1 + p, false, nullptr);
        CHECK(!pt || *pt == 0);
    }
    z = census(e, c, sim.seqRetired);
    CHECK(z.livePtes == 0);

    // 4. Per-context cap constants & directory reuse from retired parked tables at c.used == c.pages.
    CHECK(kChunks == 512);
    CHECK(kTables == 8192);
    CHECK(kTables < kNil);

    {
        SimEnv sim2;
        sim2.keepCnt = 0;   // park every emptied leaf immediately
        sim2.seqEmitted = 100;
        sim2.seqRetired = 100;
        WrapEnv e2{&sim2, sim2.shPtr, sim2.poolPhys, sim2.poolCpu};
        Ctx c2{};
        c2.phys = sim2.tablePhys(c2, 0);
        c2.pages = 16;      // tight per-context cap to force c2.used == c2.pages
        c2.used = 1;
        c2.busy = true;
        reset(e2, c2);

        // Fill all remaining 15 tables: 1 PDB1 + 1 PDB0 + 13 leaves (26 MiB) -> c2.used == 16 == c2.pages.
        const uint64_t fillVa = 0x10000000ull;
        const uint64_t fillSz = 13ull * (2ull << 20);
        bool np = false;
        CHECK(map(e2, c2, fillVa, fillSz, [](uint64_t p) { return (0x40000000ull + p) | 0x77ull; }, &np) == fillSz);
        CHECK(c2.used == c2.pages);

        // Unmap 4 leaves while GPU seq 101 is still in flight -> 4 parked leaves, none retired yet.
        sim2.seqEmitted = 101;
        (void)unmap(e2, c2, fillVa, 4ull * (2ull << 20));
        CHECK(c2.parked == 4);
        CHECK(census(e2, c2, sim2.seqRetired).ready == 0);

        // Mapping into a brand-new 512 GiB VA range (needs PDB1 + PDB0 + leaf = 3 tables) must fail with EvCap
        // while seq 101 is not yet retired.
        const uint64_t newRangeVa = 0x8000000000ull;   // 512 GiB boundary -> fresh root entry (shift 39 + 30 + 21)
        const uint32_t capBefore = sim2.ev[EvCap];
        CHECK(map(e2, c2, newRangeVa, 4096, [](uint64_t) { return 0x50000000ull | 0x77ull; }, &np) == 0);
        CHECK(!np);
        CHECK(sim2.ev[EvCap] == capBefore + 1);

        // Once GPU retires seq 101, all 4 parked tables become ready and satisfy PDB1 + PDB0 + leaf with 0 EvCap!
        sim2.seqRetired = 101;
        const uint32_t capAtReady = sim2.ev[EvCap];
        const uint32_t reuseBefore = sim2.ev[EvReuse];
        CHECK(map(e2, c2, newRangeVa, 4096, [](uint64_t) { return 0x50000000ull | 0x77ull; }, &np) == 4096);
        CHECK(sim2.ev[EvCap] == capAtReady);
        CHECK(sim2.ev[EvReuse] == reuseBefore + 3);
        CHECK(c2.used == c2.pages);
        CHECK(c2.parked == 1);
        uint32_t leafG = kNil;
        uint64_t *pt = pte(e2, c2, newRangeVa, false, &leafG);
        CHECK(pt && *pt == (0x50000000ull | 0x77ull));
        CHECK(leafG != kNil && sim2.sh.kind[leafG] == kLeaf);
        Census z2 = census(e2, c2, sim2.seqRetired);
        // Root (1) + old PDB1/PDB0 (2) + reused PDB1/PDB0 (2) = 5 dirs; 9 old + 1 new = 10 leaves; 1 parked.
        CHECK(z2.dirs == 5);
        CHECK(z2.leaves == 10);
        CHECK(z2.parked == 1);
        CHECK(z2.tables == 16);
        // Verify reused directories have region cleared to 0.
        uint32_t nonZeroDirRegion = 0;
        for (uint32_t i = 0; i < c2.used; i++) {
            const uint32_t g = gidOf(e2, c2, i);
            if (g != kNil && sim2.sh.kind[g] == kDir && sim2.sh.region[g] != 0)
                nonZeroDirRegion++;
        }
        CHECK(nonZeroDirRegion == 0);
    }

    std::printf("vm_tables_batch_test: %d/%d checks passed (flushCalls=%llu)\n", checks - fails, checks,
                static_cast<unsigned long long>(sim.flushCalls));
    return fails ? 1 : 0;
}

// SPDX-License-Identifier: MIT
// phx_vram.cpp: VRAM-backed client BOs (b156, thread 02 part B, M1): the pool, the GPU clear, the self-test, sysctls.
// Part of the PhxBringup.cpp translation unit (included there, in order); not compiled on its own.
//
// Design: .agents/findings/2026-11-23-vram-bo-design.md. A BOCREATE in the VRAM domain with NO_CPU_ACCESS (and not
// CPU_ACCESS_REQUIRED), from a process named in debug.phxbo_vram_proc while debug.phxbo_vram=1, gets a range of real
// VRAM from the pool (PhxVramPool.h) instead of system pages. Before the handle is returned the GPU fills the range
// with zeros: CP DMA fill packets (PhxCpDma.h, the packet RADV uses for vkCmdFillBuffer) in an IB of the kext's own at
// PHX_VRAM_CLEARIB_OFF, run at VMID 0 on the compute queue, then the RELEASE_MEM fence every submission ends with.
// No register write, SMU, PSP or DAL message: PM4 on the adopted queue, as gpuSubmit does.
// debug.phxbo_vram=1 is refused until debug.phxbo_vram_selftest passed in this boot.

static int gBoVram = 0;                 // 0 off, 1 allow-list (gBoVramProc), 2 all non-WindowServer except gBoVramDeny
static char gBoVramProc[128] = "";      // mode 1: comma-separated process allow-list (proc_selfname)
static char gBoVramDeny[128] = "Discord,Discord Helper,Discord Helper (GPU)"; // mode 2: comma-separated process deny-list (proc_selfname)
static int gBoVramMinKb = 128;          // mode 2: minimum BO size in KiB for VRAM placement (0 = no floor)
static int gBoBarProcMb = 256;          // mode 2: per-client BAR0 CPU-visible VRAM cap in MiB (0 = pool total)
static int gBoVramBarCpuZero = 0;       // 0 = GPU CP DMA clear (fast ~0.4 ms), 1 = optional WC CPU bzero for BAR0 BOs
static int gBoVramSelftest = 0;         // last self-test: 0 never, 1 passed, < 0 the failing step
static volatile SInt64 gVramClears, gVramClearBytes, gVramClearNs, gVramClearMaxNs, gVramClearFails, gVramFallbacks,
                       gVramNoSpace, gVramCpuMapRefused, gVramScanRefused, gVramLeaked;
static volatile SInt64 gVramBarCpuClears, gVramBarCpuBytes, gVramBarCpuNs, gVramBarCpuMaxNs;
static bool gVramClearBroken = false;   // a clear that did not finish: no VRAM BO until the next boot
static bool vramClearStopped() { return __atomic_load_n(&gVramClearBroken, __ATOMIC_ACQUIRE); }
static volatile SInt64 gVramVisBos = 0;   // b159: CPU-visible VRAM BOs handed out

// The pool's end, the lower of:
// - the top of VRAM minus 112 MiB: below the firmware there (Linux on the XTX: the PSP TMR, 19 MiB at 24512 MiB);
// - the end of the GFXHUB system aperture, because the clear runs at VMID 0, where VRAM is reached by MC address
//   only inside that window. Up to 2026-11-23 mesboot programmed the XT's 0x00200000 - 0x00213fbf (256 KiB units,
//   20464 MiB) on every card; since thread 02 part C it derives the window from FB_LOCATION as Linux does, 0x00217fbf
//   on the XTX (24560 MiB), so the pool is [512 MiB, 24464 MiB) there (the top-of-VRAM limit wins). A range above
//   the window would not be cleared, so the pool never goes past it.
// Register reads only. GC 11.0.0 GCMC_VM_SYSTEM_APERTURE_LOW_ADDR / _HIGH_ADDR = dwords 0x28DD / 0x28DE (mesboot's
// SEG0(0x167d) / SEG0(0x167e)).
static constexpr uint64_t kVramTopReserve = 112ull << 20;
// b159: the CPU-visible pool starts past the large scan slots (PhxScanLayout.h) and ends at BAR0's end; the BO pool
// starts at the larger of PHX_VRAM_POOL_BASE and BAR0's end, so the two never overlap.
static constexpr uint64_t kVisPoolBase = phxscanlay::kLargeEnd;   // 352 MiB
static constexpr uint64_t kVisPoolMin = 64ull << 20;               // a smaller window is not worth a pool
static constexpr uint64_t kVramMinFb = 1ull << 30;
// The GFXHUB system aperture lives in the same block the GC 11.0.3 die moves by +0x10 dwords: measured on this card
// the registers at 0x28DD/0x28DE read 0, while 0x28ED/0x28EE hold low 0x00200000 and high 0x0020ffff (16 GiB).
// Reading the unshifted pair made the pool end 0, which is why the pool was "[0, 0) MiB" and every VRAM BO failed.
static inline uint32_t gcSysApertureLow()  { return 0x28DDu + gGcVmShift; }
static inline uint32_t gcSysApertureHigh() { return 0x28DEu + gGcVmShift; }

bool PhxBringup::vramPoolUpLocked() {
    if (vpool && vpool->end)
        return true;
    if (!mmio || !fbSize || fbSize < kVramMinFb || !fbAper || fbAperLen < PHX_VRAM_SELFTEST_OFF + PHX_VRAM_SELFTEST_SIZE)
        return false;
    const uint64_t apLo = static_cast<uint64_t>(rreg(gcSysApertureLow()) & 0x3FFFFFFF) << 18;
    const uint64_t apEnd = (static_cast<uint64_t>(rreg(gcSysApertureHigh()) & 0x3FFFFFFF) + 1) << 18;
    if (apLo > fbMcBase || apEnd <= fbMcBase + PHX_VRAM_POOL_BASE)
        return false;
    uint64_t end = fbSize - kVramTopReserve;
    // navi32: a pool BO is written by CP DMA from a kernel submission, and those only translate inside the
    // kernel VMID 0 window (mesboot GART_N x 4 KiB = 512 MiB); a fill above it never retires. Clamp the
    // pool to that window so no allocation can be handed out where the GPU cannot reach it.
    if (apEnd - fbMcBase < end)
        end = apEnd - fbMcBase;
    const uint64_t win = fbBarLen < fbAperLen ? fbBarLen : fbAperLen;   // the part of BAR0 this kext reaches
    if (!vispool && win >= kVisPoolBase + kVisPoolMin && win <= end) {   // b159
        vispool = static_cast<phxvram::Pool *>(IOMallocZero(sizeof(phxvram::Pool)));
        if (vispool && phxvram::init(*vispool, kVisPoolBase, win)) {
            visZCap = static_cast<uint32_t>((vispool->end - vispool->base) / phxvram::kGranule);
            visZ = static_cast<VisZombie *>(IOMallocZero(visZCap * sizeof(VisZombie)));
        }
        if (vispool && !visZ) { IOFree(vispool, sizeof(phxvram::Pool)); vispool = nullptr; visZCap = 0; }   // no pool without its parking
    }
    const uint64_t base = vispool && vispool->end > PHX_VRAM_POOL_BASE ? vispool->end : PHX_VRAM_POOL_BASE;
    if (!vpool)
        vpool = static_cast<phxvram::Pool *>(IOMallocZero(sizeof(phxvram::Pool)));
    return vpool && phxvram::init(*vpool, base, end);
}

// b159: a freed CPU-visible BO whose BAR pages a CPU map still holds (its md is retained by the map) keeps its range
// until the map goes: the range would otherwise go to another BO while the old process can still write it.
// Called on every CPU-visible allocation and stat read: a process's maps go when it exits, after its client's BOs.
void PhxBringup::visReapLocked() {
    for (uint32_t i = 0; i < visZn;) {
        VisZombie &z = visZ[i];
        if (z.md->getRetainCount() > 1) { i++; continue; }
        z.md->release();
        if (vispool) phxvram::release(*vispool, z.off, z.size);
        z = visZ[--visZn];   // the last one moves into this slot (checked next)
        visZ[visZn] = VisZombie{};
    }
}

uint64_t PhxBringup::vramVisAlloc(uint64_t bytes) {
    if (!vramLock || vramClearStopped())
        return 0;
    IOLockLock(vramLock);
    uint64_t off = 0;
    if (vramPoolUpLocked() && vispool) {
        visReapLocked();
        off = phxvram::alloc(*vispool, bytes);
    }
    IOLockUnlock(vramLock);
    if (!off)
        OSIncrementAtomic64(&gVramNoSpace);
    return off;
}

void PhxBringup::vramVisRelease(IOMemoryDescriptor *md, uint64_t off, uint64_t bytes) {
    if (!vramLock || !vispool)
        return;
    IOLockLock(vramLock);
    if (md && md->getRetainCount() > 1) {   // the BO's own reference plus a CPU map's: park it
        if (visZn < visZCap) { md->retain(); visZ[visZn++] = VisZombie{md, off, phxvram::sizeFor(bytes)}; }
        else OSIncrementAtomic64(&gVramLeaked);   // cannot happen (one slot per possible BO); never handed out again
    } else {
        phxvram::release(*vispool, off, bytes);
    }
    IOLockUnlock(vramLock);
}

uint64_t PhxBringup::vramVisTotal() {
    if (!vramLock)
        return 0;
    IOLockLock(vramLock);
    const uint64_t t = vramPoolUpLocked() && vispool ? vispool->end - vispool->base : 0;
    IOLockUnlock(vramLock);
    return t;
}

uint64_t PhxBringup::vramPoolAlloc(uint64_t bytes) {
    if (!vramLock || vramClearStopped())
        return 0;
    IOLockLock(vramLock);
    const uint64_t off = vramPoolUpLocked() ? phxvram::alloc(*vpool, bytes) : 0;
    IOLockUnlock(vramLock);
    if (!off)
        OSIncrementAtomic64(&gVramNoSpace);
    return off;
}

bool PhxBringup::vramPoolFree(uint64_t off, uint64_t bytes) {
    if (!vramLock || !vpool)
        return false;
    IOLockLock(vramLock);
    const bool returned = phxvram::release(*vpool, off, bytes);
    IOLockUnlock(vramLock);
    return returned;
}

// The GPU fills [off, off + bytes) of VRAM with `value` and the call waits for it (at most 2 s per IB of up to
// kClearChunk). The IB area is the kext's own, so clears are serialized (clearLock).
// navi32: the clear IB area is 2 MiB, used as 8 rotating slots. Rewriting the slot the CP is still reading is what
// made every second fill in a boot stall (measured 2026-11-24: the first fill retires, the second never does -
// at 150, 240, 352 and 512 MiB alike). One slot per call keeps the previous IB intact.
static constexpr uint64_t kClearIbSlots = 8, kClearIbSlotBytes = PHX_VRAM_CLEARIB_SIZE / kClearIbSlots;
static constexpr uint32_t kClearIbSlotDw = kClearIbSlotBytes / sizeof(uint32_t);
static constexpr uint64_t kClearChunk = phxcpdma::maxFillBytes(kClearIbSlotDw) & ~(phxvram::kGranule - 1);
static_assert(kClearChunk && phxcpdma::dwordsFor(kClearChunk) <= kClearIbSlotDw, "VRAM clear must fit one slot");
static uint32_t gClearIbSlot;
IOReturn PhxBringup::vramFill(uint64_t off, uint64_t bytes, uint32_t value, uint64_t *nsOut) {
    if (!clearLock || !fbAper || !gpuReady() || vramClearStopped() || (off & 3) || (bytes & 3) || !bytes ||
        off > fbSize || bytes > fbSize - off || fbAperLen < PHX_VRAM_CLEARIB_OFF + PHX_VRAM_CLEARIB_SIZE)
        return kIOReturnNotReady;
    const uint64_t t0 = phxNowNs();
    IOReturn r = kIOReturnSuccess;
    IOLockLock(clearLock);
    // Another caller can time out while this one is waiting for the slot lock.
    if (vramClearStopped()) {
        IOLockUnlock(clearLock);
        return kIOReturnNotReady;
    }
    for (uint64_t done = 0; done < bytes && r == kIOReturnSuccess;) {
        const uint64_t n = bytes - done > kClearChunk ? kClearChunk : bytes - done;
        // navi32: the gfx queue first. The MEC compute queue stopped fetching this path after two or three
        // submissions (wptr shadow correct, ring rptr stuck), while the MES-adopted gfx queue runs client
        // submissions indefinitely. CP DMA needs the ME for the sync form anyway (Mesa emits CP_SYNC only for
        // the gfx IP).
        GpuQueue &q = gq[1].ready ? gq[1] : gq[0];
        const uint64_t ibOff = PHX_VRAM_CLEARIB_OFF + (gClearIbSlot++ % kClearIbSlots) * kClearIbSlotBytes;
        uint32_t *ib = reinterpret_cast<uint32_t *>(fbAper->getVirtualAddress() + ibOff);
        const uint32_t dw = phxcpdma::fill(ib, kClearIbSlotDw, fbMcBase + off + done, n,
                                           value, q.gfx);
        if (!dw) { r = kIOReturnInternalError; break; }
        __asm__ __volatile__("sfence" ::: "memory");   // BAR0 is write-combined (as gpuSubmit's ring writes)
        (void)ib[dw - 1];
        hdpFlush();
        uint64_t seq = 0;
        r = gpuSubmitKernelIb(q, fbMcBase + ibOff, dw, &seq);
        if (r != kIOReturnSuccess)
            break;
        const uint64_t ts = phxNowNs();
        while (!q.ready || queueFence(q) < seq) {
            if (!q.ready) { r = kIOReturnNotReady; break; }
            const uint64_t waited = phxNowNs() - ts;
            if (waited > 2000000000ull) { r = kIOReturnTimeout; break; }
            if (waited < 200000ull) {
                IODelay(10);
            } else if (gWaitIrq && gIrqOn && gEopIrq && !gIrqStorm) {
                event_t ev = reinterpret_cast<event_t>(const_cast<SInt32 *>(&gFenceEvt));
                uint64_t d;
                clock_interval_to_deadline(gWaitIrqDlUs > 0 ? static_cast<uint32_t>(gWaitIrqDlUs) : 16000u, kMicrosecondScale, &d);
                assert_wait_deadline(ev, THREAD_UNINT, d);
                if (!q.ready || queueFence(q) >= seq)
                    thread_wakeup(ev);
                thread_block(THREAD_CONTINUE_NULL);
            } else if (gWaitSleepLock) {
                uint64_t d;
                clock_interval_to_deadline(gWaitStepUs > 0 ? gWaitStepUs : 50, kMicrosecondScale, &d);
                IOLockLock(gWaitSleepLock);
                IOLockSleepDeadline(gWaitSleepLock, &gWaitSleepLock, d, THREAD_UNINT);
                IOLockUnlock(gWaitSleepLock);
            } else {
                IOSleep(1);
            }
        }
        if (r != kIOReturnSuccess) {
            // Sampled destination words cannot prove completion of every packet
            // or that the CP has stopped reading this slot. Quarantine the range
            // and block subsequent clears until the next boot.
            __atomic_store_n(&gVramClearBroken, true, __ATOMIC_RELEASE);
            IOLog("PhxBringup: VRAM clear stopped: queue %s ready %d seq %llu fence %llu status 0x%x, chunk %llu bytes at %llu MiB\n",
                  q.gfx ? "gfx" : "compute", q.ready, seq, q.ready ? queueFence(q) : 0ull,
                  r, n, (off + done) >> 20);
            break;
        }
        done += n;
    }
    IOLockUnlock(clearLock);
    const uint64_t ns = phxNowNs() - t0;
    if (nsOut) *nsOut = ns;
    return r;
}

IOReturn PhxBringup::vramClear(uint64_t off, uint64_t bytes) {
    uint64_t ns = 0;
    const IOReturn r = vramFill(off, phxvram::sizeFor(bytes), 0, &ns);
    if (r != kIOReturnSuccess) {
        OSIncrementAtomic64(&gVramClearFails);
        return r;
    }
    OSIncrementAtomic64(&gVramClears);
    OSAddAtomic64(static_cast<SInt64>(phxvram::sizeFor(bytes)), &gVramClearBytes);
    OSAddAtomic64(static_cast<SInt64>(ns), &gVramClearNs);
    if (static_cast<SInt64>(ns) > gVramClearMaxNs) gVramClearMaxNs = static_cast<SInt64>(ns);
    return kIOReturnSuccess;
}

// Fast write-combined CPU zero for BAR0 CPU-visible BOs: avoids clearLock and GFX queue contention.
IOReturn PhxBringup::vramBarClear(IOMemoryDescriptor *bar, uint64_t bytes) {
    if (!bar || !bytes || !mmio || !fbAper)
        return kIOReturnBadArgument;
    const uint64_t t0 = phxNowNs();
    IOMemoryMap *km = bar->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!km)
        return kIOReturnNoMemory;
    uint8_t *p = reinterpret_cast<uint8_t *>(km->getVirtualAddress());
    if (!p || km->getLength() < bytes) {
        km->release();
        return kIOReturnVMError;
    }
    bzero(p, bytes);
    __asm__ __volatile__("sfence" ::: "memory");
    hdpFlush();
    km->release();
    const uint64_t ns = phxNowNs() - t0;
    OSIncrementAtomic64(&gVramBarCpuClears);
    OSAddAtomic64(static_cast<SInt64>(bytes), &gVramBarCpuBytes);
    OSAddAtomic64(static_cast<SInt64>(ns), &gVramBarCpuNs);
    if (static_cast<SInt64>(ns) > gVramBarCpuMaxNs) gVramBarCpuMaxNs = static_cast<SInt64>(ns);
    return kIOReturnSuccess;
}

// INDIRECT_BUFFER at VMID 0 + the RELEASE_MEM fence, exactly as gpuSubmit writes them (gfx_v11_0_ring_emit_ib_*,
// gfx_v11_0_ring_emit_fence); VMID 0 is how amdgpu runs its own IBs (the ring IB test). ibMc: an MC address in VRAM.
IOReturn PhxBringup::gpuSubmitKernelIb(GpuQueue &q, uint64_t ibMc, uint32_t ibDw, uint64_t *seqOut) {
    if (!q.ready || !ibDw || ibDw > phxcpdma::kMaxIbDwords || (ibMc & 3))
        return kIOReturnBadArgument;
    const uint32_t need = 4 + 8;
    IOLockLock(gpuLock);
    for (int spin = 0;; spin++) {
        retireLocked(q);
        if (q.tail - q.head < 63 && q.wptr + need - q.doneEnd <= q.ringDw - 16)
            break;
        if (spin > 40000) {
            IOLockUnlock(gpuLock);
            return kIOReturnBusy;
        }
        IODelay(50);
    }
    uint32_t k = 0;
    ringPut(q, k++, 0xC0023F00);                                   // INDIRECT_BUFFER
    ringPut(q, k++, static_cast<uint32_t>(ibMc) & ~3u);
    ringPut(q, k++, static_cast<uint32_t>(ibMc >> 32));
    ringPut(q, k++, ibDw | (q.gfx ? 0u : (1u << 23)));             // size, VALID on compute, VMID 0
    const uint64_t seq = ++gSeq;
    const uint64_t fenceMc = fbMcBase + q.fenceOff;
    ringPut(q, k++, 0xC0064900);                                   // RELEASE_MEM, as gpuSubmit
    ringPut(q, k++, 0x06603514);
    ringPut(q, k++, gEopIrq ? 0x42000000u : 0x40000000u);
    ringPut(q, k++, static_cast<uint32_t>(fenceMc));
    ringPut(q, k++, static_cast<uint32_t>(fenceMc >> 32));
    ringPut(q, k++, static_cast<uint32_t>(seq));
    ringPut(q, k++, static_cast<uint32_t>(seq >> 32));
    ringPut(q, k++, gEopIrq ? static_cast<uint32_t>(seq) : 0u);
    q.wptr += k;
    q.fseq[q.tail & 63] = seq;
    q.fend[q.tail & 63] = q.wptr;
    q.fvmid[q.tail & 63] = 0;  // this kernel IB runs in VMID 0
    q.fctx[q.tail & 63] = phxgputime::kNoCtx;   // b157: no stamps on the kext's own IB
    __asm__ __volatile__("" ::: "memory");
    q.tail = q.tail + 1;
    __asm__ __volatile__("sfence" ::: "memory");
    (void)*reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + q.ringOff);
    hdpFlush();
    volatile uint32_t *wb = reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + q.wbOff + 16);
    wb[0] = static_cast<uint32_t>(q.wptr);
    wb[1] = static_cast<uint32_t>(q.wptr >> 32);
    __asm__ __volatile__("sfence" ::: "memory");
    (void)wb[0];
    hdpFlush();
    __asm__ __volatile__("mfence" ::: "memory");
    *reinterpret_cast<volatile uint64_t *>(doorbellMap->getVirtualAddress() + q.dbByte) = q.wptr;
    IOLockUnlock(gpuLock);
    *seqOut = seq;
    return kIOReturnSuccess;
}

// debug.phxbo_vram_selftest=1. Step 1: inside BAR0 (PHX_VRAM_SELFTEST_OFF, 1 MiB), the CPU writes a pattern, the
// GPU zeroes it, the CPU checks every dword (also that the dwords around it are untouched). Step 2: above BAR0, at
// the pool's first and last MiB (only while the pool hands out nothing), the GPU fills a pattern, then zeros; 64
// dwords of each read back through MM_INDEX / MM_DATA after each fill. Returns 1 or the failing step (negative).
int PhxBringup::vramSelftest() {
    if (!fbAper || !gpuReady() || !vramLock || gBoVram)
        return -1;   // also while VRAM BOs are on: step 2 needs the pool's first MiB unused
    volatile uint32_t *t = reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + PHX_VRAM_SELFTEST_OFF);
    const uint32_t n = static_cast<uint32_t>(PHX_VRAM_SELFTEST_SIZE / 4);
    const uint64_t inner = 4096, len = PHX_VRAM_SELFTEST_SIZE - 2 * inner;   // the clear covers the middle only
    for (uint32_t i = 0; i < n; i++) t[i] = 0xA5000000u | i;
    __asm__ __volatile__("sfence" ::: "memory");
    hdpFlush();
    if (vramFill(PHX_VRAM_SELFTEST_OFF + inner, len, 0, nullptr) != kIOReturnSuccess)
        return -2;
    hdpFlush();
    for (uint32_t i = 0; i < n; i++) {
        const bool mid = i >= inner / 4 && i < (inner + len) / 4;
        if (t[i] != (mid ? 0u : (0xA5000000u | i)))
            return mid ? -3 : -4;
    }
    // navi32 diagnostic: the same 1 MiB fill (33 packets) at the region step 1 proved, so the failure below can be
    // attributed to the address or to the packet count. -20 = a 1 MiB fill at 150 MiB fails too.
    if (vramFill(PHX_VRAM_SELFTEST_OFF, 1ull << 20, 0x11112222u, nullptr) != kIOReturnSuccess)
        return -20;
    IOLockLock(vramLock);
    const bool up = vramPoolUpLocked() && vpool->used == 0;
    const uint64_t at[2] = {up ? vpool->base : 0, up ? vpool->end - (1ull << 20) : 0};
    IOLockUnlock(vramLock);
    if (!up)
        return -5;
    for (int k = 0; k < 2; k++) {
        if (vramFill(at[k], 1ull << 20, 0x5A5AA5A5u, nullptr) != kIOReturnSuccess)
            return -6 - 10 * k;
        for (uint32_t i = 0; i < 64; i++)
            if (mmIdxRead(at[k] + i * 16384ull) != 0x5A5AA5A5u)
                return -7 - 10 * k;
        if (vramFill(at[k], 1ull << 20, 0, nullptr) != kIOReturnSuccess)
            return -8 - 10 * k;
        for (uint32_t i = 0; i < 64; i++)
            if (mmIdxRead(at[k] + i * 16384ull) != 0)
                return -9 - 10 * k;
    }
    // b159, step 3: the CPU-visible pool's first and last MiB, when there is one: the GPU fills a pattern at the MC
    // address, the CPU reads it back through the kernel's BAR0 map (proves BAR offset == VRAM offset above 256 MiB),
    // then the GPU zeroes it and the CPU checks again
    IOLockLock(vramLock);
    const bool visUp = vispool && vispool->used == 0;
    const uint64_t visAt[2] = {visUp ? vispool->base : 0, visUp ? vispool->end - (1ull << 20) : 0};
    IOLockUnlock(vramLock);
    for (int k = 0; visUp && k < 2; k++) {
        const volatile uint32_t *p = reinterpret_cast<const volatile uint32_t *>(barKva(visAt[k]));
        if (!p || !barKva(visAt[k] + (1ull << 20) - 4))
            return -31;
        if (vramFill(visAt[k], 1ull << 20, 0xC3C33C3Cu, nullptr) != kIOReturnSuccess)
            return -26 - 10 * k;
        hdpFlush();
        for (uint32_t i = 0; i < 64; i++)
            if (p[i * 4096] != 0xC3C33C3Cu)
                return -27 - 10 * k;
        if (vramFill(visAt[k], 1ull << 20, 0, nullptr) != kIOReturnSuccess)
            return -28 - 10 * k;
        hdpFlush();
        for (uint32_t i = 0; i < 64; i++)
            if (p[i * 4096] != 0)
                return -29 - 10 * k;
    }
    return 1;
}

int PhxBringup::vramStat(char *b, size_t cap) {
    uint64_t base = 0, end = 0, used = 0, peak = 0, fr = 0, big = 0, allocs = 0, frees = 0, fails = 0, lost = 0;
    uint64_t visBase = 0, visEnd = 0, visUsed = 0, visPeak = 0, visAllocs = 0, visFrees = 0, visFails = 0, visHeld = 0;
    uint32_t ext = 0;
    if (vramLock) {
        IOLockLock(vramLock);
        if (vpool && vpool->end) {
            base = vpool->base; end = vpool->end; used = vpool->used; peak = vpool->peak; fr = phxvram::freeBytes(*vpool);
            big = phxvram::largest(*vpool); allocs = vpool->allocs; frees = vpool->frees; fails = vpool->fails;
            lost = vpool->lost; ext = vpool->n;
        }
        if (vispool && vispool->end) {   // b159
            visReapLocked();   // b160: the stat shows what is still held, not what went at the last exit
            visBase = vispool->base; visEnd = vispool->end; visUsed = vispool->used; visPeak = vispool->peak;
            visAllocs = vispool->allocs; visFrees = vispool->frees; visFails = vispool->fails; visHeld = visZn;
        }
        IOLockUnlock(vramLock);
    }
    const uint64_t c = static_cast<uint64_t>(gVramClears);
    const uint64_t bc = static_cast<uint64_t>(gVramBarCpuClears);
    return snprintf(b, cap,
        "mode=%d procs=%s deny=%s min_kb=%d bar_cap_mb=%d bar_cpuzero=%d selftest=%d broken=%d\n"
        "pool [%llu, %llu) MiB: used %llu MiB (peak %llu), free %llu MiB, largest %llu MiB, %u extents; allocs %llu frees %llu "
        "fails %llu lost %llu KiB\n"
        "clears %llu, %llu MiB, avg %llu us, max %llu us, failed %lld; fallbacks to system memory %lld (no space %lld); "
        "refused: CPU map %lld, scanout %lld; leaked ranges %lld\n"
        "CPU-visible pool (BAR0 %llu MiB) [%llu, %llu) MiB: used %llu MiB (peak %llu), allocs %llu frees %llu fails %llu, "
        "held by CPU maps %llu; BOs handed out %lld; bar_cpuclears %llu (%llu MiB, avg %llu us, max %llu us)",
        gBoVram, gBoVramProc[0] ? gBoVramProc : "-", gBoVramDeny[0] ? gBoVramDeny : "-",
        gBoVramMinKb, gBoBarProcMb, gBoVramBarCpuZero, gBoVramSelftest, vramClearStopped() ? 1 : 0,
        base >> 20, end >> 20, used >> 20, peak >> 20, fr >> 20, big >> 20, ext, allocs, frees, fails, lost >> 10,
        c, static_cast<uint64_t>(gVramClearBytes) >> 20, c ? static_cast<uint64_t>(gVramClearNs) / c / 1000 : 0,
        static_cast<uint64_t>(gVramClearMaxNs) / 1000, (long long)gVramClearFails, (long long)gVramFallbacks,
        (long long)gVramNoSpace, (long long)gVramCpuMapRefused, (long long)gVramScanRefused, (long long)gVramLeaked,
        fbBarLen >> 20, visBase >> 20, visEnd >> 20, visUsed >> 20, visPeak >> 20, visAllocs, visFrees, visFails, visHeld,
        (long long)gVramVisBos, bc, static_cast<uint64_t>(gVramBarCpuBytes) >> 20,
        bc ? static_cast<uint64_t>(gVramBarCpuNs) / bc / 1000 : 0,
        static_cast<uint64_t>(gVramBarCpuMaxNs) / 1000);
}

// Is the calling process admitted for VRAM BO placement (mode 1 allow-list or mode 2 all-except-deny)?
static bool phxBoVramProcOn() {
    if ((gBoVram != 1 && gBoVram != 2) || gBoVramSelftest != 1 || vramClearStopped())
        return false;
    char me[32] = {0};
    proc_selfname(me, sizeof me);
    return phxvram::allowProc(gBoVram, gBoVramProc, gBoVramDeny, me);
}

// b174. A privileged controller pins this boot's WindowServer PID. The PID
// alone grants nothing. Prove the task and active scan owner again at commit.
static phxvram::WsBudget gWsPrivate{};
static bool wsPoolReady() {
    return (gBoVram == 1 || gBoVram == 2) && gBoVramSelftest == 1 && !vramClearStopped();
}
static int phxWsPidSysctl SYSCTL_HANDLER_ARGS {
    int pid = static_cast<int>(gWsPrivate.pid());
    const int err = sysctl_handle_int(oidp, &pid, 0, req);
    if (err || !req->newptr) return err;
    if (kauth_getuid() != 0) return EPERM;
    if (pid < 0 || pid == 1) return EINVAL;
    if (pid && !wsPoolReady()) return EPERM;
    gWsPrivate.configure(static_cast<uint32_t>(pid));
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxbo_ws_pid, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
            phxWsPidSysctl, "I", "b174: pin WindowServer for explicitly scoped private textures only, 0 disables");
static int phxWsStatSysctl SYSCTL_HANDLER_ARGS {
    char b[448];
    const auto &w = gWsPrivate;
    const auto pid = w.pid();
    const int n = snprintf(b, sizeof b, "enabled=%u pid=%u used_bytes=%llu peak_bytes=%llu requests=%llu "
                           "placed=%llu fallback=%llu released=%llu limit_bytes=%llu withheld_bytes=%llu ready=%u",
                           pid && wsPoolReady() ? 1u : 0u, pid, w.used(), w.peak(), w.requests(), w.placed(),
                           w.fallback(), w.released(), w.limit, w.withheld(), wsPoolReady() ? 1u : 0u);
    if (n < 0 || static_cast<size_t>(n) >= sizeof b) return EOVERFLOW;
    return SYSCTL_OUT(req, b, static_cast<size_t>(n) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, phxbo_ws_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0,
            phxWsStatSysctl, "A", "b174: private compositor placement accounting");

static int phxBoVramSysctl SYSCTL_HANDLER_ARGS {
    int v = gBoVram;
    const int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr)
        return err;
    if (v != 0 && v != 1 && v != 2)
        return EINVAL;
    if (v != 0 && (gBoVramSelftest != 1 || vramClearStopped()))
        return EPERM;   // debug.phxbo_vram_selftest first, in this boot
    if (!v) gWsPrivate.configure(0);
    gBoVram = v;
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxbo_vram, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, phxBoVramSysctl, "I",
            "b156+: 0 = off, 1 = allow-list (phxbo_vram_proc), 2 = all non-WindowServer except phxbo_vram_deny");
SYSCTL_STRING(_debug, OID_AUTO, phxbo_vram_proc, CTLFLAG_RW | CTLFLAG_LOCKED, gBoVramProc, sizeof gBoVramProc,
              "b156: comma-separated process names that get VRAM-backed BOs while debug.phxbo_vram=1");
SYSCTL_STRING(_debug, OID_AUTO, phxbo_vram_deny, CTLFLAG_RW | CTLFLAG_LOCKED, gBoVramDeny, sizeof gBoVramDeny,
              "mode 2: comma-separated process names excluded from all-process VRAM placement");
SYSCTL_INT(_debug, OID_AUTO, phxbo_vram_min_kb, CTLFLAG_RW | CTLFLAG_LOCKED, &gBoVramMinKb, 0,
           "mode 2: minimum BO size in KiB for VRAM placement (0 = no floor)");
SYSCTL_INT(_debug, OID_AUTO, phxbo_bar_proc_mb, CTLFLAG_RW | CTLFLAG_LOCKED, &gBoBarProcMb, 0,
           "mode 2: per-client BAR0 CPU-visible VRAM cap in MiB (0 = pool total)");
SYSCTL_INT(_debug, OID_AUTO, phxbo_bar_cpuzero, CTLFLAG_RW | CTLFLAG_LOCKED, &gBoVramBarCpuZero, 0,
           "1 = zero BAR0 CPU-visible BOs via write-combined CPU bzero (no GFX queue lock), 0 = GPU CP DMA clear");
static int phxBoVramSelftestSysctl SYSCTL_HANDLER_ARGS {
    int v = gBoVramSelftest;
    const int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr)
        return err;
    if (v != 1)
        return EINVAL;
    if (!gPhx)
        return ENXIO;
    gBoVramSelftest = gPhx->vramSelftest();
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxbo_vram_selftest, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
            phxBoVramSelftestSysctl, "I", "b156: write 1 to run the VRAM clear self-test; reads 1 passed, <0 the failing step, 0 never run");
static int phxBoVramStatSysctl SYSCTL_HANDLER_ARGS {
    char b[1024];
    const int len = gPhx ? gPhx->vramStat(b, sizeof b) : snprintf(b, sizeof b, "no PhxBringup");
    const size_t out = len < 0 ? 0 : (static_cast<size_t>(len) >= sizeof b ? sizeof b - 1 : static_cast<size_t>(len));
    return SYSCTL_OUT(req, b, out + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, phxbo_vram_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, phxBoVramStatSysctl,
            "A", "b156: VRAM BO pool, clears and fallbacks");

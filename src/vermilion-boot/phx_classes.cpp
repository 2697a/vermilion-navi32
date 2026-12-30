// SPDX-License-Identifier: MIT
// phx_classes.cpp: class declarations: PhxBringup (the service), PhxFBSquatter (holds the IOFramebuffer match, with
// its probe/start), IOAccelPhxNativeClient (the user client).
// Part of the PhxBringup.cpp translation unit (included there, in order); not compiled on its own.

class PhxBringup : public IOService {
    OSDeclareDefaultStructors(PhxBringup)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
    // b79 (M6 step 2): "phxEdidRead" = one live EDID read for PhxAMDFB (PhxAccel), see edidFetch
    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                  void *param3, void *param4) override;
    using IOService::callPlatformFunction;

    bool claimSession();
    void releaseSession();
    IOReturn readRegs(uint32_t first, uint32_t count, uint32_t *out);
    IOReturn vramRead(uint32_t byteOff, uint32_t count, uint32_t *out);
    IOReturn writeReg(uint32_t reg, uint32_t value, uint32_t *readback);
    IOReturn vramWrite(uint32_t byteOff, uint32_t value);
    IOReturn doorbellWrite(uint64_t byteOff, uint64_t value);
    void doorbellProbe();   // phx-dbprobe: does a doorbell write reach the GPU
    IOReturn sysMem(uint64_t op, uint64_t a, uint64_t b, uint64_t *out0, uint64_t *out1);
    IOReturn smuMessage(uint32_t msg, uint32_t arg, uint32_t *resp, uint32_t *argAfter);
    IOReturn dalMessage(uint32_t msg, uint32_t arg, uint32_t *resp, uint32_t *argAfter);   // b75
    IOReturn pspRing(uint32_t op, uint64_t carveOffset, uint64_t out[4]);
    IOReturn pspSubmit(uint32_t cmdId, uint64_t out[4]);
    IOReturn fwStage(uint32_t dstOffset, const void *bytes, uint32_t len);
    IOReturn loadIpFw(uint32_t fwType, uint32_t fwBufOffset, uint32_t size, uint64_t out[4]);
    IOReturn pspCtl(uint32_t op, uint32_t arg, uint64_t out[4]);
    IOReturn pspRaw(uint32_t cmdId, const uint32_t words[6], uint64_t out[4]);
    bool debugEnabled() const { return debug; }
    uint64_t vramMcBase() const { return fbMcBase; }
    // E8: GPU execution. The userspace bring-up maps MES queues (compute = 0, gfx = 1) and hands them over (adoptQueue);
    // user BOs are then mapped into the VMID 8 page table and SUBMIT writes INDIRECT_BUFFERs into the queue's ring.
    IOReturn adoptQueue(const uint64_t in[6]);
    IOReturn claimAccel();
    bool gpuReady() const { return gq[0].ready || gq[1].ready; }
    // one GPUVM context (VMID 8..15) per client process: RADV instances allocate VAs independently
    uint32_t vmidAlloc();
    void vmidFree(uint32_t vmid, uint64_t lastSeq, uint64_t lastVcnSeq = 0);
    IOReturn vmMap(uint32_t vmid, uint64_t va, IOMemoryDescriptor *md, uint64_t off, uint64_t size);
    IOReturn vmUnmap(uint32_t vmid, uint64_t va, uint64_t size);
    IOReturn gpuSubmit(uint32_t vmid, bool gfx, const uint64_t *ibVa, const uint32_t *ibDw, uint32_t n, uint64_t *seq);
    uint64_t gpuRetired() const { return gpuRetiredMask(~0u); }
    uint64_t gpuEmitted() const { return gSeq; }
    uint64_t gpuRetiredMask(uint32_t qmask) const;   // b72: only the queues in qmask (bit i = gq[i])
    uint64_t vcnRetired() const { return gq[2].ready ? queueFence(gq[2]) : gSeq; }
    uint32_t submitQueueBit(bool gfx, bool vcn) const;
    // scanout (selectors 9..14): one client at a time flips VRAM slots it fills on the GPU onto HUBP0
    IOReturn vmMapVram(uint32_t vmid, uint64_t va, uint64_t vramOff, uint64_t size);
    // b156 (phx_vram.cpp): VRAM-backed client BOs
    uint64_t vramPoolAlloc(uint64_t bytes);                     // a VRAM offset, 0 = none
    bool vramPoolFree(uint64_t off, uint64_t bytes);
    IOReturn vramFill(uint64_t off, uint64_t bytes, uint32_t value, uint64_t *ns);
    IOReturn vramClear(uint64_t off, uint64_t bytes);           // zeros, counted in debug.phxbo_vram_stat
    IOReturn vramBarClear(IOMemoryDescriptor *bar, uint64_t bytes); // write-combined CPU zero for BAR0 BOs
    int vramSelftest();
    int vramStat(char *b, size_t cap);
    // GPU busy sampler, SMU 13.0.10 cached telemetry, and per-PID GPU time (phx_stats.cpp)
    void busyKick();
    void busyTick();
    void busyStop();
    bool busyNow() const;
    void smuMetricsRefresh(uint64_t nowNs);
    void gpuStats(phx_gpu_stats *s);
    void gpuPidTime(phx_gpu_pid_time *pt);
    // b159: CPU-visible VRAM BOs inside the BAR0 window (phx_vram.cpp): [kVisPoolBase, BAR0 end) when BAR0 is bigger
    // than the fixed layout (EFI stage vermilion-trust-bar1g: 1 GiB)
    uint64_t vramVisAlloc(uint64_t bytes);                      // a VRAM offset inside BAR0, 0 = none
    void vramVisRelease(IOMemoryDescriptor *md, uint64_t off, uint64_t bytes);
    uint64_t vramVisTotal();                                    // bytes in the window pool, 0 = no window
    uint64_t barPhys() const { return fbAperPhys; }
    uint8_t *barKva(uint64_t off) const {
        return (fbAper && off < fbAperLen) ? reinterpret_cast<uint8_t *>(fbAper->getVirtualAddress() + off) : nullptr; }
    void scanQuery(phxn_scan_query *q);
    IOReturn scanAcquire(const void *who, uint64_t out[2]);
    IOReturn scanAllocSlot(const void *who, const phxn_scan_reg *r, uint32_t *slot, uint64_t *mc, uint64_t *vramOff);
    IOReturn scanPresent(const void *who, uint32_t slot, uint64_t out[3]);
    IOReturn scanStatus(const void *who, phxn_scan_status *st);
    IOReturn scanRelease(const void *who, uint64_t out[2]);   // also when `who` closes; idempotent
    int scanLayoutFor(uint64_t bytes, phxscanlay::Layout *l) const;   // b126: PhxScanLayout.h's choice for the live registers
    int scanLayoutStat(char *buf, size_t cap);                        // b126: debug.phxscan_layout (reads registers only)
    bool activeScanOwner(const void *who) const {
        if (!scanLock) return false;
        IOLockLock(scanLock);
        const bool active = gScanOn && scan.acquired && scan.owner == who;
        IOLockUnlock(scanLock);
        return active;
    }
    bool scanHeldBy(const void *who) const { return scan.owner == who; }
    // b82 (M7 S2, phx_pipe2.cpp): register access for the pipe-1 engine, and one VRAM dword through MM_INDEX/MM_DATA
    uint32_t p2Rd(uint32_t reg) const;
    void p2Wr(uint32_t reg, uint32_t v) const;
    uint32_t mmIdxRead(uint64_t vramOff);
    void mmIdxWrite(uint64_t vramOff, uint32_t v);
    bool p2Ready() const { return mmio != nullptr; }
    uint64_t p2VramBytes() const { return fbSize; }

private:
    uint32_t rreg(uint32_t reg) const;
    void wreg(uint32_t reg, uint32_t value) const;
    // scanout state; scanLock guards it (the watchdog thread call takes it too)
    struct Scan {
        const void *owner;            // the client that acquired (kept after a watchdog restore until it releases/closes)
        bool acquired;                // HUBP0 may show a slot
        uint64_t consoleMc, fbBase, slotMc[PHXN_SCAN_MAX_SLOTS];
        phxscanlay::Layout lay;       // b126: the slots' VRAM layout for this acquisition (PhxScanLayout.h)
        bool slotUsed[PHXN_SCAN_MAX_SLOTS];
        uint32_t front, pending, pitchPx, planeH;
        uint64_t presents, latched, replaced, refused, restores, watchdogRestores, lastCallAbs, frameExt;
        uint32_t frameLast, slotPresents[PHXN_SCAN_MAX_SLOTS], slotLatches[PHXN_SCAN_MAX_SLOTS];
        uint64_t slotLatchedFrame[PHXN_SCAN_MAX_SLOTS], firstLatchNs, lastLatchNs;
    } scan{};
    IOLock *scanLock{nullptr};
    thread_call_t scanWatch{nullptr};
    uint64_t scanEarliest() const { return (static_cast<uint64_t>(rreg(kHubpreq0EarliestInuseHigh) & 0xffff) << 32) | rreg(kHubpreq0EarliestInuse); }
    uint64_t scanPlane() const { return (static_cast<uint64_t>(rreg(kHubpreq0PrimaryAddrHigh) & 0xffff) << 32) | rreg(kHubpreq0PrimaryAddr); }
    uint64_t scanFrameLocked();
    void scanPollLocked();
    void scanFlipLocked(uint64_t mc, bool immediate);
    bool scanRestoreLocked();
    static void scanWatchFire(thread_call_param_t p0, thread_call_param_t);
    uint32_t smuPoll() const;
    bool pspWaitTos(uint32_t timeoutMs) const;
    IOReturn pspRunCmd(uint32_t cmdId, const uint32_t *unionWords, uint32_t nWords, uint64_t out[4]);
    void hdpFlush() const;
    void readFbLayout();
    void clearRing();

    IOPCIDevice *pci{nullptr};
    IOMemoryMap *mmio{nullptr};
    IOLock *smuLock{nullptr};
    IOLock *ddcCiLock{nullptr};   // b182: serializes DDC/CI send+delay+reply transactions across concurrent callers
    // UMA carve-out ("VRAM"): GPU MC address range and the system physical address behind it.
    uint64_t fbMcBase{0}, fbSize{0}, fbPhys{0};
    // BAR0 framebuffer aperture: the CPU window into the first fbAperLen bytes of VRAM. It is an MMIO
    // region above system RAM (phys 0x8_2040_0000 here, 256 MiB), so CPU writes through it reach the
    // GPU's local memory and never the macOS heap. This is how the PSP ring is initialised.
    IOMemoryMap *fbAper{nullptr};
    IOMemoryMap *doorbellMap{nullptr}; // BAR2: doorbell aperture (2 MiB)
    IOBufferMemoryDescriptor *sysBuf{nullptr}; // debug: physically contiguous system memory for GPU VM experiments
    uint64_t fbAperPhys{0}, fbAperLen{0};
    // MMIO dword to write 0 to for an HDP flush (0 if the NBIO remap register was implausible).
    uint32_t hdpFlushDword{0};
    // PSP KM ring (debug selector 101): MC address once created, else 0. The GPCOM command + fence buffers
    // (selector 103) live just above the ring in VRAM; offsets are VRAM byte offsets, Mc the matching MC address.
    uint64_t ringMc{0}, ringOff{0};
    uint64_t cmdOff{0}, cmdMc{0}, fenceOff{0}, fenceMc{0};
    uint32_t fenceCounter{0};
    // Firmware bring-up regions (set when the ring is created): TMR the PSP copies firmware into, and fw_buf
    // where the CPU stages ucode for LOAD_IP_FW. Offsets are VRAM byte offsets, Mc the matching MC addresses.
    uint64_t tmrOff{0}, tmrMc{0}, tmrSize{0};
    uint64_t fwBufOff{0}, fwBufMc{0}, fwBufSize{0};
    bool tmrSetUp{false};
    // E8 state: the adopted queues (ring/wb/fence are VRAM byte offsets reached through BAR0) and the VMID 8
    // page-table pool (physically contiguous system memory; page 0 is the root). Sequence numbers are global across
    // the queues; each queue's fence holds the last sequence it finished, and fseq/fend keep its outstanding
    // submissions in order (sequence, ring position after it).
    struct GpuQueue {
        bool ready, gfx, vcn;   // vcn: the VCN0 unified ring (b67), 32-bit fence, WPTR by MMIO
        uint32_t ringOff, ringDw, wbOff, fenceOff;
        uint64_t dbByte, wptr, doneEnd;
        uint64_t fseq[64], fend[64];
        volatile uint32_t head, tail;
        uint16_t fctx[64];      // b157: the context of each history entry for GPU time (phxgputime::kNoCtx: unstamped)
        uint64_t tsLastEnd;     // b157: bottom-of-pipe stamp of the last accounted submission on this queue
        uint64_t fsub[64];      // b158: GOLDEN_TSC when the CPU queued the entry (trace only)
        uint32_t fdw[64];       // b158: the entry's IB dwords, summed (trace only)
        uint8_t fnib[64];       // b158: its IB count (trace only)
        uint8_t fvmid[64];      // b127: the hardware VMID each entry ran in (debug.phxrecover ownership check)
    };
    GpuQueue gq[3]{};
    uint64_t gSeq{0};
    uint64_t queueFence(const GpuQueue &q) const;
    IOLock *gpuLock{nullptr};
    // b156: VRAM-backed BOs (phx_vram.cpp): the pool (vramLock) and the kext's own clear IB (clearLock)
    phxvram::Pool *vpool{nullptr};
    phxvram::Pool *vispool{nullptr};   // b159: CPU-visible VRAM BOs inside BAR0
    uint64_t fbBarLen{0};              // b159: BAR0's length as macOS assigned it (fbAperLen: the part mapped)
    struct VisZombie { IOMemoryDescriptor *md; uint64_t off, size; };   // b159: freed while a CPU map still holds it
    // b160: one slot per BO the pool can hold (its size / the 64 KiB granule), allocated with the pool: parking never
    // runs out (b159 had 256 slots and leaked past them; Horizon parks ~80 BOs at every exit)
    VisZombie *visZ{nullptr};
    uint32_t visZCap{0}, visZn{0};
    void visReapLocked();
    IOLock *vramLock{nullptr}, *clearLock{nullptr};
    bool vramPoolUpLocked();
    IOReturn gpuSubmitKernelIb(GpuQueue &q, uint64_t ibMc, uint32_t ibDw, uint64_t *seqOut);
    // b157: retire the finished history entries of a queue (gpuLock held), accounting their GPU time (phx_gputime.cpp)
    void retireLocked(GpuQueue &q);
    void gpuTimeAccount(GpuQueue &q, uint32_t idx);
public:
    int gpuTimeStat(char *b, size_t cap);
    void gpuTimeReset();
    int gpuTraceSet(int on);                 // b158: per-submission trace (phx_gputime.cpp)
    char *gpuTraceDump(size_t *len);         // IOMalloc'd text, *len bytes allocated
    uint64_t goldenTsc() const;
private:
    // One GPUVM context (page tables) per client, and the eight hardware VMIDs lent to contexts at submission time,
    // as amdgpu does: a fixed VMID per client capped Metal at eight processes, and with every app allowed Metal the
    // ninth got no device (2026-10-20). A context's handle is its index + 1.
    // A context's page tables, in physically contiguous 64 KiB chunks allocated as it maps (most contexts need one or
    // two): a single 4 MiB contiguous pool per context failed once memory was fragmented. Table i is page i % 16 of
    // chunk i / 16; table 0 is the root.
    // b46: 4096 tables (was 1024: WindowServer full after ~30-55 min). b77: the context, the walk, map/unmap and the
    // empty-leaf reclaim (debug.phxpt_reclaim) live in PhxVmTables.h, shared with its host test
    static constexpr uint32_t kPtChunkBytes = phxvm::kChunkBytes, kPtChunkPages = phxvm::kChunkPages, kPtChunks = phxvm::kChunks;
    using VmCtx = phxvm::Ctx;             // navi31: chunk[] are CPU pointers into BAR0 (VRAM page-table pool)
    static constexpr uint32_t kMaxCtx = 96;
    VmCtx vm[kMaxCtx]{};
    bool vmTlbDirty[kMaxCtx]{};   // b179: pending map/unmap PTE writes awaiting TLB flush on next vmBind (under gpuLock)
    // who owns each context, for the fault/stall diagnostics (set by the client in its own process context)
    int ctxPid[kMaxCtx]{};
    char ctxName[kMaxCtx][20]{};
    // b127: a context whose VMID the recovery killed: its later submissions fail (kIOReturnAborted, the shim error)
    uint8_t lost[kMaxCtx]{};
    // b157: GPU time per queue and context since the last reset (index kMaxCtx: the context was closed and reused)
    uint64_t ctxGpuTicks[3][kMaxCtx + 1]{}, ctxGpuSubs[3][kMaxCtx + 1]{};
    uint64_t ctxLastSubAbs[kMaxCtx]{};
    uint64_t gpuTimeResetAbs{0}, gpuTimeLost{0};
    // GPU busy sampler & cached SMU 13.0.10 telemetry (phx_stats.cpp)
    thread_call_t busyCall{nullptr};
    volatile UInt32 busyArmed{0}, busyStopping{0};
    uint64_t busyNextAbs{0};
    phxbusy::Sampler busySampler{};
    phx_gpu_stats smuCache{};
    uint64_t smuCacheNs{0};
    volatile UInt32 smuRefreshing{0};
    struct TraceRec { uint64_t sub, start, end; uint32_t dw; uint16_t ctx; uint8_t q, nib; };   // b158
    static constexpr uint32_t kTraceN = 4096;
    static constexpr size_t kTraceBytes = sizeof(TraceRec) * kTraceN;
    TraceRec *trace{nullptr};
    uint32_t traceN{0};   // records written (the ring holds the last kTraceN)
public:
    IOLock *scanLockForEngines() const { return scanLock; }   // b131: debug.phxp0odm holds it so no flip runs mid-plan
    bool scanYieldForModeLocked(uint32_t targetH);
    bool scanAcquiredLocked() const { return scan.acquired; }   // b144 (scanLock held)             // b139: give the plane back before a size change (scanLock held)
    void vmTag(uint32_t handle, int pid, const char *name) {
        if (handle && handle <= kMaxCtx) {
            if (gpuLock && ctxPid[handle - 1] != pid) {   // b157: a reused context: its GPU time goes to the "closed" row
                IOLockLock(gpuLock);
                for (uint32_t qi = 0; qi < 3; qi++) {
                    ctxGpuTicks[qi][kMaxCtx] += ctxGpuTicks[qi][handle - 1]; ctxGpuTicks[qi][handle - 1] = 0;
                    ctxGpuSubs[qi][kMaxCtx] += ctxGpuSubs[qi][handle - 1]; ctxGpuSubs[qi][handle - 1] = 0;
                }
                ctxLastSubAbs[handle - 1] = 0;
                IOLockUnlock(gpuLock);
            }
            ctxPid[handle - 1] = pid; strlcpy(ctxName[handle - 1], name, sizeof ctxName[0]); } }
    // the process whose context a hardware VMID points at, for a fault report
    const char *hwVmidOwner(uint32_t hwVmid, int *pid) const {
        *pid = 0;
        if (hwVmid < kFirstUserVmidPub || hwVmid >= kFirstUserVmidPub + 8) return "?";
        const uint32_t h = hwv[hwVmid - kFirstUserVmidPub].ctx;
        if (!h || h > kMaxCtx) return "none";
        *pid = ctxPid[h - 1]; return ctxName[h - 1]; }
    static constexpr uint32_t kFirstUserVmidPub = 8;
    // debug.phxshot: the surface HUBP0 is scanning out right now (SURFACE_EARLIEST_INUSE, so the A/B flip's front
    // buffer), read out of VRAM through BAR0: what the panel shows, for checking frames without a camera.
    // A 16-byte header ('PSHT', width, height, VRAM offset) then the rows, B8G8R8A8.
    int shot(struct sysctl_req *req) const {
        if (!mmio || !fbAper) return ENXIO;
        const uint64_t mc = (static_cast<uint64_t>(rreg(kHubpreq0EarliestInuseHigh) & 0xffff) << 32) | rreg(kHubpreq0EarliestInuse);
        const uint64_t fbBase = static_cast<uint64_t>(rreg(kDcnVmFbLocationBase) & 0xffffff) << 24;
        const uint32_t pitchPx = (rreg(kHubpreq0SurfacePitch) & 0x3fff) + 1, vb = rreg(kOtg0VBlankStartEnd);
        const uint32_t vbs = vb & 0x7fff, vbe = (vb >> 16) & 0x7fff;
        const uint32_t height = vbs > vbe ? vbs - vbe : 0;
        const uint64_t off = mc - fbBase, rowBytes = static_cast<uint64_t>(pitchPx) * 4;
        if (mc < fbBase || !height || height > 4320 || pitchPx > 8192 || off + rowBytes * height > fbAper->getLength())
            return EINVAL;
        uint32_t hdr[4] = { 0x54485350u, pitchPx, height, static_cast<uint32_t>(off) };
        if (!req->oldptr) return SYSCTL_OUT(req, nullptr, sizeof hdr + rowBytes * height);
        int err = SYSCTL_OUT(req, hdr, sizeof hdr);
        uint64_t *row = static_cast<uint64_t *>(IOMalloc(rowBytes));
        if (!row) return ENOMEM;
        const volatile uint64_t *src = reinterpret_cast<const volatile uint64_t *>(fbAper->getVirtualAddress() + off);
        for (uint32_t y = 0; !err && y < height; y++) {
            for (uint64_t x = 0; x < rowBytes / 8; x++) row[x] = src[y * (rowBytes / 8) + x];
            err = SYSCTL_OUT(req, row, rowBytes);
        }
        IOFree(row, rowBytes);
        return err;
    }
    // debug.phxedid (M6 step 1): the monitor's EDID read live over the side channel debug.phxedid_src names (PhxDdc.h:
    // 0x10 + n = DC_I2C DDC line n, 0x10 = DDC1; 0x20 + n = DP AUX engine n). A 32-byte header ('PEDI', source, rc,
    // length, SW_STATUS, ARB, DC_GPIO_HPD_Y, HPD0-4 sense bits | AUX defers << 8) then 256 bytes. Every read is one fresh
    // transfer; nothing is cached or published yet (step 2). Writes only the engine's own registers.
    // b127 debug.phxedid_full (full = true): the same header with 'PEDF', word 3 = length | (1 + the extension count) << 16,
    // then 512 bytes (up to 4 blocks; AUX sources read blocks 2-3 through the E-DDC segment pointer, PhxDdc.h readEdidFull).
    volatile UInt32 edidBusy{0};
    int edidRead(struct sysctl_req *req, unsigned src, bool full = false) {
        enum { kHdr = 32, kOut = kHdr + 256, kOutFull = kHdr + phxddc::kEdidMaxBlocks * 128 };
        if (full) {
            if (!req->oldptr) return SYSCTL_OUT(req, nullptr, kOutFull);    // size query: no hardware access
            if (!mmio) return ENXIO;
            if (!OSCompareAndSwap(0, 1, &edidBusy)) return EBUSY;
            phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                          [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                          [](void *, uint32_t us) { IODelay(us); }};
            uint8_t *buf = static_cast<uint8_t *>(IOMalloc(kOutFull));
            if (!buf) { OSCompareAndSwap(1, 0, &edidBusy); return ENOMEM; }
            bzero(buf, kOutFull);
            phxddc::Diag d{};
            unsigned len = 0, ann = 0;
            const int rc = phxddc::readEdidFull(io, src, buf + kHdr, &len, &ann, &d);
            uint32_t hpd = 0;
            for (unsigned n = 0; n < 5; n++) if (phxddc::hpdSensed(io, n)) hpd |= 1u << n;
            const uint32_t hdr[8] = {0x46444550u, src, static_cast<uint32_t>(rc), len | ann << 16, d.status, d.arb,
                                     rreg(phxddc::kGpioHpdY), hpd | (d.retries << 8)};
            memcpy(buf, hdr, sizeof hdr);
            OSCompareAndSwap(1, 0, &edidBusy);
            const int err = SYSCTL_OUT(req, buf, kOutFull);
            IOFree(buf, kOutFull);
            return err;
        }
        if (!req->oldptr) return SYSCTL_OUT(req, nullptr, kOut);            // size query: no hardware access
        if (!mmio) return ENXIO;
        if (!OSCompareAndSwap(0, 1, &edidBusy)) return EBUSY;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        uint8_t buf[kOut] = {};
        phxddc::Diag d{};
        unsigned len = 0;
        const int rc = phxddc::readEdid(io, src, buf + kHdr, &len, &d);
        uint32_t hpd = 0;
        for (unsigned n = 0; n < 5; n++) if (phxddc::hpdSensed(io, n)) hpd |= 1u << n;
        const uint32_t hdr[8] = {0x49444550u, src, static_cast<uint32_t>(rc), len, d.status, d.arb, rreg(phxddc::kGpioHpdY),
                                 hpd | (d.retries << 8)};
        memcpy(buf, hdr, sizeof hdr);
        OSCompareAndSwap(1, 0, &edidBusy);
        return SYSCTL_OUT(req, buf, kOut);
    }
    // b79 (M6 step 2): the same read for PhxAMDFB, through callPlatformFunction("phxEdidRead", false, out[256], &len,
    // &rc, &src). Source = debug.phxedid_src (default DDC1). Shares edidBusy with debug.phxedid: waits for it at most
    // ~100 ms, then gives up (kIOReturnBusy). The read itself is bounded by PhxDdc.h (~50 ms per block, 2 blocks).
    // Nothing is cached here: PhxAMDFB validates, caches and publishes what it serves.
    IOReturn edidFetch(uint8_t out[256], uint32_t *len, int32_t *rc, uint32_t src) {
        if (!out || !len || !rc) return kIOReturnBadArgument;
        *len = 0; *rc = phxddc::kErrArg;
        if (!mmio) return kIOReturnNotReady;
        bool got = false;
        for (unsigned i = 0; i < 20 && !(got = OSCompareAndSwap(0, 1, &edidBusy)); i++) IOSleep(5);
        if (!got) return kIOReturnBusy;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        phxddc::Diag d{};
        unsigned n = 0;
        *rc = phxddc::readEdid(io, src, out, &n, &d);
        *len = n;
        OSCompareAndSwap(1, 0, &edidBusy);
        return kIOReturnSuccess;
    }
    // b134: "phxEdidReadFull" = the whole EDID (up to 4 blocks, AUX blocks 2-3 through the E-DDC segment pointer, b127's
    // readEdidFull, read on the box 2026-11-20) for PhxAMDFB's head-0 mode offer (the LG's 240 Hz timing is a DisplayID
    // timing in block 2). out holds phxddc::kEdidMaxBlocks * 128 bytes. Same lock and bounds as edidFetch.
    IOReturn edidFetchFull(uint8_t *out, uint32_t *len, int32_t *rc, uint32_t src) {
        if (!out || !len || !rc) return kIOReturnBadArgument;
        *len = 0; *rc = phxddc::kErrArg;
        if (!mmio) return kIOReturnNotReady;
        bool got = false;
        for (unsigned i = 0; i < 20 && !(got = OSCompareAndSwap(0, 1, &edidBusy)); i++) IOSleep(5);
        if (!got) return kIOReturnBusy;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        phxddc::Diag d{};
        unsigned n = 0, ann = 0;
        *rc = phxddc::readEdidFull(io, src, out, &n, &ann, &d);
        *len = n;
        OSCompareAndSwap(1, 0, &edidBusy);
        return kIOReturnSuccess;
    }
    // b182: generic DDC/CI / I2C transfer for PhxAMDFB::doI2CRequest ("phxDdcXfer", property phx-ddc-fn).
    // Allow-listed 7-bit addresses only (0x37 DDC/CI, 0x50 EDID, 0x54 SCDC). Serialized by ddcCiLock so a
    // send + minReplyDelay + reply pair stays atomic across concurrent clients, while edidBusy is only held
    // during actual MMIO register transfers (released during IOSleep for minReplyDelay).
    struct DdcStat {
        uint32_t calls, ok, err, refused, busy;
        uint32_t lastSrc, lastSend, lastReply, lastStatus, lastRetries;
        uint8_t  lastAddr7;
        int32_t  lastRc;
    } ddcStat{};
    IOReturn ddcXfer(phx_ddc_xfer *x, bool autoOn, uint32_t defSrc) {
        if (!x || x->version != PHX_DDC_XFER_ABI_VERSION) return kIOReturnBadArgument;
        x->replyGot = 0; x->rc = phxddc::kErrArg; x->diagStatus = 0; x->diagRetries = 0;
        if (!mmio || !ddcCiLock) return kIOReturnNotReady;
        if (x->sendLen > 128u || x->replyCap > 128u || (!x->sendLen && !x->replyCap)) return kIOReturnBadArgument;
        if (!phxddc::i2cAddrAllowed(x->addr7)) {
            OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&ddcStat.refused));
            x->rc = phxddc::kErrRefused;
            return kIOReturnSuccess;
        }
        IOLockLock(ddcCiLock);
        ddcStat.calls++;
        phxddc::Io rdIo{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                        [](void *, uint32_t, uint32_t) {}, [](void *, uint32_t) {}};
        int auto_src = -1;
        uint32_t hpd = 0;
        if (autoOn || x->src == phxddc::kSrcOther) {
            auto_src = phxddc::scanoutSource(rdIo);
            if (x->src == phxddc::kSrcOther)
                for (unsigned n = 0; n < 5; n++) if (phxddc::hpdSensed(rdIo, n)) hpd |= 1u << n;
        }
        bool sensed = false;
        const uint32_t src = phxddc::resolveSource(x->src, auto_src, autoOn, defSrc, hpd, &sensed);
        x->src = src;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        auto acquireBus = [&]() -> bool {
            for (unsigned i = 0; i < 40; i++) {
                if (OSCompareAndSwap(0, 1, &edidBusy)) return true;
                IOSleep(5);
            }
            return false;
        };
        const bool ddcci = (x->flags & phxddc::kDdcFlagDdcciReply) != 0;
        const bool combined = (x->flags & phxddc::kDdcFlagCombined) != 0 && x->sendLen && x->replyCap && x->delayUs == 0;
        phxddc::Diag d{};
        unsigned got = 0;
        int rc = phxddc::kOk;
        if (combined) {
            if (!acquireBus()) { ddcStat.busy++; x->rc = phxddc::kErrBusy; IOLockUnlock(ddcCiLock); return kIOReturnBusy; }
            rc = phxddc::ddcXfer(io, src, x->addr7, x->sendBuf, x->sendLen, x->replyBuf, x->replyCap, ddcci, &got, &d);
            OSCompareAndSwap(1, 0, &edidBusy);
        } else {
            if (x->sendLen) {
                if (!acquireBus()) { ddcStat.busy++; x->rc = phxddc::kErrBusy; IOLockUnlock(ddcCiLock); return kIOReturnBusy; }
                rc = phxddc::ddcXfer(io, src, x->addr7, x->sendBuf, x->sendLen, nullptr, 0, false, nullptr, &d);
                OSCompareAndSwap(1, 0, &edidBusy);
            }
            if (rc == phxddc::kOk && x->replyCap) {
                if (x->sendLen && x->delayUs) {
                    const uint32_t us = x->delayUs > 250000u ? 250000u : x->delayUs;
                    if (us >= 1000u) IOSleep(us / 1000u);
                    if (us % 1000u) IODelay(us % 1000u);
                }
                if (!acquireBus()) { ddcStat.busy++; x->rc = phxddc::kErrBusy; IOLockUnlock(ddcCiLock); return kIOReturnBusy; }
                rc = phxddc::ddcXfer(io, src, x->addr7, nullptr, 0, x->replyBuf, x->replyCap, ddcci, &got, &d);
                OSCompareAndSwap(1, 0, &edidBusy);
            }
        }
        x->replyGot = got;
        x->rc = rc;
        x->diagStatus = d.status;
        x->diagRetries = d.retries;
        if (rc == phxddc::kOk) ddcStat.ok++; else ddcStat.err++;
        ddcStat.lastSrc = src; ddcStat.lastAddr7 = x->addr7;
        ddcStat.lastSend = x->sendLen; ddcStat.lastReply = got;
        ddcStat.lastRc = rc; ddcStat.lastStatus = d.status; ddcStat.lastRetries = d.retries;
        IOLockUnlock(ddcCiLock);
        return kIOReturnSuccess;
    }
    int ddcStatRead(struct sysctl_req *req) {
        char b[256];
        int len = snprintf(b, sizeof b,
                           "calls=%u ok=%u err=%u refused=%u busy=%u last_src=0x%x addr7=0x%02x send=%u reply=%u rc=%d st=0x%x retries=%u",
                           ddcStat.calls, ddcStat.ok, ddcStat.err, ddcStat.refused, ddcStat.busy,
                           ddcStat.lastSrc, ddcStat.lastAddr7, ddcStat.lastSend, ddcStat.lastReply,
                           ddcStat.lastRc, ddcStat.lastStatus, ddcStat.lastRetries);
        if (len < 0) len = 0;
        if (len >= static_cast<int>(sizeof b)) len = static_cast<int>(sizeof b) - 1;
        return SYSCTL_OUT(req, b, static_cast<size_t>(len) + 1);
    }
    // b164: read-only helpers for PhxDynPlan (live BAR0 aperture length, active scanout source, DPCD link rate/lanes)
    uint64_t fbAperLength() const { return fbAperLen; }
    int p0ScanoutSource() {
        if (!mmio) return -1;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        return phxddc::scanoutSource(io);
    }
    bool p0ReadDpLink(uint8_t *lanesOut, uint8_t *rateCodeOut) {
        if (lanesOut) *lanesOut = 0;
        if (rateCodeOut) *rateCodeOut = 0;
        if (!mmio) return false;
        bool got = false;
        for (unsigned i = 0; i < 20 && !(got = OSCompareAndSwap(0, 1, &edidBusy)); i++) IOSleep(5);
        if (!got) return false;
        phxddc::Io io{this, [](void *c, uint32_t r) { return static_cast<PhxBringup *>(c)->rreg(r); },
                      [](void *c, uint32_t r, uint32_t v) { static_cast<PhxBringup *>(c)->wreg(r, v); },
                      [](void *, uint32_t us) { IODelay(us); }};
        const int src = phxddc::scanoutSource(io);
        bool ok = false;
        if (src >= 0x20 && src <= 0x24) {
            uint8_t buf[2] = {};
            phxddc::Diag d{};
            if (phxddc::dpcdRead(io, static_cast<unsigned>(src - 0x20), 0x0100u, buf, 2, &d) == phxddc::kOk) {
                const uint8_t rate = buf[0], lanes = buf[1] & 0x1Fu;
                if ((rate == 0x06 || rate == 0x0A || rate == 0x14 || rate == 0x1E) && (lanes == 1 || lanes == 2 || lanes == 4)) {
                    if (rateCodeOut) *rateCodeOut = rate;
                    if (lanesOut) *lanesOut = lanes;
                    ok = true;
                }
            }
        }
        OSCompareAndSwap(1, 0, &edidBusy);
        return ok;
    }
    // WP1 step 2a: the interrupt handler (IH) ring in system memory, polled from debug.phxih_stat (no MSI yet)
    IOReturn ihEnable();
    void ihDisable();
    int ihStat(char *b, size_t n);
    uint32_t ihDrain();   // caller holds gIhSpin; returns the IVs consumed
    // WP1 step 2b: the IH ring raises the MSI (debug.phxirq)
    IOReturn irqEnable();
    void irqDisable();
    int irqStat(char *b, size_t n);
    // WP6 B1: the VCN0 unified ring, brought up from userspace (vcn_up.sh) and adopted here
    int vcnCtl(int v);
    int vcnStat(char *b, size_t n);
    // WP6 B2: MMHUB VM translation for VCN (debug.phxmmvm) and VCN submissions
    int mmvmCtl(int v);
    int mmvmStat(char *b, size_t n);
    void mmhubFlush(uint32_t vmid) const;
    IOReturn gpuSubmitVcn(uint32_t handle, const uint64_t *ibVa, const uint32_t *ibDw, uint32_t n, uint64_t *seqOut);
    bool vcnSubmitReady() const;
    // b126 H-FAULTDEF: the GFX hub protection-fault default page (debug.phxfaultdef, PhxFaultDef.h, phx_vm.cpp)
    int faultDefCtl(int v);
    int faultDefStat(char *b, size_t n);
    void faultDefQuiesce();   // restart / power-off: the bits off, the page kept
    // b127: automatic recovery of a queue stalled by a shader fault (debug.phxrecover, PhxRecover.h, phx_recover.cpp).
    // recoverPoll is called by every fence wait loop that runs without gpuLock (it takes gpuLock itself)
    uint32_t recoverOwned() const;   // VMIDs at the head of a stalled GC queue that point at a live context
    void recoverPoll();
    int recoverCtl(int v);
    int recoverStat(char *b, size_t n);
    bool ctxLost(uint32_t handle) const { return handle && handle <= kMaxCtx && lost[handle - 1]; }
    void irqFilter();
    // text dump of the GPU VM state for debug.phxvm
    int vmDump(char *b, size_t n) const {
        int o = snprintf(b, n, "pool chunks %u/%u; seq emitted %llu retired %llu; map fails %d (pool full %d, ctx cap %d); unmap/free timeouts %d; ctx closes %d retired-busy %d\n",
                         ptPoolNext, static_cast<uint32_t>(PHX_VRAM_PT_SIZE / kPtChunkBytes), gSeq, gpuRetired(), gVmMapFails, gVmPoolFull, gVmCtxCap,
                         gVmUnmapTimeouts, gVmCtxCloses, gVmCtxRetired);
        for (uint32_t i = 0; i < 8 && o > 0 && static_cast<size_t>(o) < n; i++) {
            const uint32_t h = hwv[i].ctx;
            if (!h || h > kMaxCtx) { o += snprintf(b + o, n - o, "VMID %u: free (last seq %llu)\n", 8 + i, hwv[i].lastSeq); continue; }
            const VmCtx &c = vm[h - 1];
            o += snprintf(b + o, n - o, "VMID %u: ctx %u pid %d %s tables %u/%u busy %d last seq %llu\n", 8 + i, h, ctxPid[h - 1], ctxName[h - 1], c.used, c.pages, c.busy, hwv[i].lastSeq);
        }
        uint32_t busy = 0, tables = 0;
        for (uint32_t i = 0; i < kMaxCtx; i++) if (vm[i].busy) { busy++; tables += vm[i].used; }
        if (o > 0 && static_cast<size_t>(o) < n)
            o += snprintf(b + o, n - o, "contexts busy %u, tables in use %u\nlast map failure: %s\n", busy, tables, gVmLastFail[0] ? gVmLastFail : "none");
        if (o > 0 && static_cast<size_t>(o) < n)
            o += snprintf(b + o, n - o, "BO MB: vis %lld hi %lld gtt %lld host %lld; TLB invalidation timeouts %d, longest wait %u us\n",
                          gBoBytes[0] >> 20, gBoBytes[1] >> 20, gBoBytes[2] >> 20, gBoBytes[3] >> 20, gVmInvTimeouts, gVmInvMaxUs);
        if (o > 0 && static_cast<size_t>(o) < n)
            o += snprintf(b + o, n - o, "BO create refused: vis %d hi %d gtt %d handles %d pages %d; VRAM placed as GTT (vis full) %d; last: %s\n",
                          gBoFails[0], gBoFails[1], gBoFails[2], gBoFails[3], gBoFails[4], gBoVisToGtt, gBoLastFail[0] ? gBoLastFail : "none");
        return o; }
private:
    uint32_t ptPoolNext{0};               // navi31: next free 64 KiB chunk of PHX_VRAM_PT_*
    struct HwVmid {
        uint32_t ctx;                     // handle of the context it points at, 0 = free
        uint64_t lastSeq, lastUse;        // its newest submission; when it was last bound or used
    };
    HwVmid hwv[8]{};
    uint64_t hwTick{0};
    uint32_t vmBind(uint32_t handle);
    VmCtx *vmCtx(uint32_t handle) { return handle && handle <= kMaxCtx && vm[handle - 1].busy ? &vm[handle - 1] : nullptr; }
    uint64_t ptTablePhys(VmCtx &c, uint32_t i);
    bool vmFlushTlb(uint32_t vmid) const;   // b77: false when the invalidation was not acknowledged
    // b77: CPU shadow of the page-table pool (valid-PTE bitmap and count per table, parked-leaf FIFO links),
    // allocated once at the first context, before any table exists; nullptr = no accounting and no reclaim
    phxvm::Shadow ptShadow{};
    void *ptShadowMem{nullptr};
    bool ptShadowTried{false};
    friend struct PhxVmEnv;
    struct PhxVmEnv vmEnv();
public:
    int ptStat(char *b, size_t n);
    // b163: opt-in HUBP0 / DPP0 hardware cursor plane (phx_cursor.cpp)
    IOReturn cursorImage(const phx_cursor_image *req);
    IOReturn cursorState(const phx_cursor_state *req);
    void cursorReprogram();
    void cursorStop();
    int cursorStat(char *b, size_t n) const;
private:
    void cursorProgramLocked(bool attributes);
    void ringPut(GpuQueue &q, uint32_t idx, uint32_t value);
    bool debug{false};
    bool smuUsed{false};
    volatile SInt32 sessionOpen{0};
};

OSDefineMetaClassAndStructors(PhxBringup, IOService)

// PhxFBSquatter: holds the IOFramebuffer match category on the GPU's IOPCIDevice so IONDRVFramebuffer (score 20000)
// never starts there, leaving PhxAMDFB (on the PhxDisplay nub) as the only framebuffer CoreDisplay can drive.
// Only BootKC kexts probe before IONDRV, hence it lives here and not in PhxAccel. One boot per arming:
// `nvram phxfb-squat=1`; probe removes the variable and commits NVRAM at once, so a hung boot comes back on IONDRV.
class PhxFBSquatter : public IOService {
    OSDeclareDefaultStructors(PhxFBSquatter)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(PhxFBSquatter, IOService)

static bool takeSquatArming()
{
    IORegistryEntry *opts = IORegistryEntry::fromPath("/options", gIODTPlane);
    if (!opts) return false;
    OSObject *o = opts->copyProperty("phxfb-squat");
    const bool armed = o != nullptr;
    bool stuck = false;
    OSSafeReleaseNULL(o);
    if (armed) {
        opts->removeProperty("phxfb-squat");
        if (OSString *why = OSString::withCString("phxsquat")) { opts->setProperty("IONVRAM-FORCESYNCNOW-PROPERTY", why); why->release(); }
        o = opts->copyProperty("phxfb-squat");
        stuck = o != nullptr;
        OSSafeReleaseNULL(o);
    }
    opts->release();
    IOLog("PhxFBSquatter: phxfb-squat %s\n", !armed ? "absent, IONDRV keeps the display" :
          stuck ? "STILL SET: removal refused, not squatting" : "taken and committed, squatting IOFramebuffer");
    return armed && !stuck;
}

static bool isUsbGateBootArg()
{
    char gate[16] = {};
    return PE_parse_boot_argn("phxgate", gate, sizeof(gate)) && strncmp(gate, "usb", 3) == 0;
}

static bool consumeNoSquatOptOut()
{
    IORegistryEntry *opts = IORegistryEntry::fromPath("/options", gIODTPlane);
    if (!opts) return false;
    OSObject *o = opts->copyProperty("phxfb-nosquat");
    const bool optOut = o != nullptr;
    OSSafeReleaseNULL(o);
    if (optOut) {
        opts->removeProperty("phxfb-nosquat");
        if (OSString *why = OSString::withCString("phxnosquat")) {
            opts->setProperty("IONVRAM-FORCESYNCNOW-PROPERTY", why);
            why->release();
        }
    }
    opts->release();
    return optOut;
}

IOService *PhxFBSquatter::probe(IOService *provider, SInt32 *score)
{
    // Hard safety opt-outs: never squat in Safe Mode (-x), Single-User (-s), explicit disable, or USB gate.
    if (PE_parse_boot_argn("-phxbringupoff", nullptr, 0) ||
        PE_parse_boot_argn("-phxnosquat", nullptr, 0) ||
        PE_parse_boot_argn("-x", nullptr, 0) ||
        PE_parse_boot_argn("-s", nullptr, 0) ||
        isUsbGateBootArg() ||
        consumeNoSquatOptOut())
        return nullptr;

    // b177 warm-reboot guard: on Navi 32 a warm reboot leaves PSP sOS live (C2PMSG_81 != 0),
    // so bring-up cannot re-init the card. Yield to IONDRVFramebuffer so warm reboots always
    // land on a visible desktop instead of a black screen.
    if (gPhxBringupUp && !gPhxColdReset) {
        IOLog("PhxFBSquatter: warm reboot (PSP sOS live), IONDRV keeps the display\n");
        return nullptr;
    }

    // b177 cold-boot auto-squat on 1 GiB BAR0 disk boot: immune to motherboard UEFI NVRAM
    // dropping phxfb-squat=1 across power cycles, while still consuming phxfb-squat if present.
    const bool nvramSquat = takeSquatArming();
    if (!nvramSquat && !(gPhxBringupUp && gPhxColdReset && gPhxBar1g))
        return nullptr;
    if (!nvramSquat)
        IOLog("PhxFBSquatter: cold reset + 1 GiB BAR0 auto-squat (NVRAM phxfb-squat was absent)\n");
    if (score) *score = 30000;
    return this;
}

bool PhxFBSquatter::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    IOLog("PhxFBSquatter: holding IOFramebuffer on %s\n", provider->getName());
    return true;
}

class IOAccelPhxNativeClient : public IOUserClient {
    OSDeclareDefaultStructors(IOAccelPhxNativeClient)
public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
    bool start(IOService *provider) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;

private:
    struct Bo {
        IOMemoryDescriptor *md;   // an IOBufferMemoryDescriptor, or the caller's own pages (host, prepared)
        uint64_t size;
        uint32_t domain;
        uint32_t bits;
        uint8_t *kva;             // the kernel's view of the BO; NULL for host imports, which the kernel never reads
        bool host;
        uint32_t scanSlot{0};     // scanout: slot k + 1 this BO is rebound onto (its GPU maps point at that VRAM), 0 = none
        uint64_t scanVram{0};
        uint64_t freeSeq{0};      // freed by the client, released once the GPU retires this seqno (b52); 0 = live
        uint64_t vram{0};         // b156: a VRAM-backed BO's pool offset (md is a 4 KiB anchor, kva NULL); 0 = system pages
        bool wsPrivate{false};    // b174: charge held until successful pool return
        bool visVram{false};      // b159: vram is inside BAR0: md covers its BAR pages (CPU maps), kva the kernel's BAR view
        uint32_t mapping{0};      // b178: active unlocked doGemVa(MAP) calls referencing this BO
    };
    struct Map {
        bool used;
        uint32_t handle;
        uint64_t va, size, off;
        uint32_t flags;
        uint64_t unmapSeq;        // unmapped by the client, PTEs cleared once the GPU retires this seqno (b52); 0 = live
        bool mapping;             // b178: map currently populating PTEs outside client lock
    };

    struct ReleaseBag {
        static constexpr uint32_t kCap = 32;
        IOMemoryDescriptor *md[kCap];
        bool host[kCap];
        uint32_t n{0};
        void push(IOMemoryDescriptor *m, bool isHost) {
            if (!m) return;
            if (n < kCap) {
                md[n] = m;
                host[n] = isHost;
                n++;
            } else {
                if (isHost) m->complete();
                m->release();
            }
        }
        void drain() {
            for (uint32_t i = 0; i < n; i++) {
                if (host[i])
                    md[i]->complete();
                md[i]->release();
            }
            n = 0;
        }
    };

    IOReturn doHello(IOExternalMethodArguments *a);
    IOReturn doQueryInfo(IOExternalMethodArguments *a);
    IOReturn doReadRegs(IOExternalMethodArguments *a);
    IOReturn doBoCreate(IOExternalMethodArguments *a, ReleaseBag *bag);
    IOReturn boRefused(int cause, uint64_t size, uint64_t domains, uint64_t flags, IOReturn r);
    IOReturn doBoFree(IOExternalMethodArguments *a, ReleaseBag *bag);
    IOReturn doBoImportHost(IOExternalMethodArguments *a, ReleaseBag *bag);
    void boRelease(Bo &b, ReleaseBag *bag = nullptr, uint64_t retiredSeq = ~0ull);
    IOReturn doGemVa(IOExternalMethodArguments *a, ReleaseBag *bag);
    IOReturn doCtx(IOExternalMethodArguments *a);
    IOReturn doSubmit(IOExternalMethodArguments *a);
    IOReturn doWaitSeq(IOExternalMethodArguments *a);
    IOReturn doDbgSmu(IOExternalMethodArguments *a);
    IOReturn doDbgPspRing(IOExternalMethodArguments *a);
    IOReturn doDbgVramRead(IOExternalMethodArguments *a);
    IOReturn doDbgPspSubmit(IOExternalMethodArguments *a);
    IOReturn doDbgFwStage(IOExternalMethodArguments *a);
    IOReturn doDbgLoadIpFw(IOExternalMethodArguments *a);
    IOReturn doDbgPspCtl(IOExternalMethodArguments *a);
    IOReturn doDbgPspRaw(IOExternalMethodArguments *a);
    IOReturn doDbgWriteReg(IOExternalMethodArguments *a);
    IOReturn doDbgVramWrite(IOExternalMethodArguments *a);
    IOReturn doDbgDoorbell(IOExternalMethodArguments *a);
    IOReturn doDbgSysMem(IOExternalMethodArguments *a);
    IOReturn doDbgAdoptQueue(IOExternalMethodArguments *a);
    IOReturn doDbgClaim(IOExternalMethodArguments *a);
    IOReturn doScan(uint32_t selector, IOExternalMethodArguments *a);
    IOReturn doSurfGpuMark(IOExternalMethodArguments *a);   // b95
    bool scanAllowed() const { return privileged || kauth_getuid() == 88; }   // root, or WindowServer (_windowserver)
    void scanUnbind();   // every rebound BO's maps back on its own pages
    void flushBos();
    Bo *findBo(uint32_t h);
    // b52 deferred release: a BO free or an unmap the GPU may still be using is recorded with the client's last seqno
    // and finished by reap() once that seqno retired, instead of sleeping on the GPU with the client lock held
    static constexpr uint32_t kReapBudget = 4;   // max deferred releases per hot-path call (avoid long lock holds)
    void unmapSlotLocked(int i, uint32_t h);
    void finishFree(uint32_t h, ReleaseBag *bag = nullptr, uint64_t retiredSeq = ~0ull);
    void reap(uint32_t budget = ~0u, ReleaseBag *bag = nullptr);
    bool waitRetired(uint64_t s, const char *why);
    bool settleOverlaps(uint64_t va, uint64_t size, ReleaseBag *bag = nullptr);
    uint32_t deferred{0};
    uint32_t mapInFlight{0};      // b178: active unlocked doGemVa(MAP) calls on this client
    uint64_t reapedAt{0};
    bool ibCovered(uint64_t vaCanon, uint64_t bytes);
    void freeAll();

    PhxBringup *owner{nullptr};
    IOLock *lock{nullptr};
    bool wsEntitled{false};
    int wsOpener{0};
    bool wsCaller() const;
    bool privileged{false};
    bool hello{false};
    bool sessionClaimed{false};
    uint32_t vmid{0};        // this client's GPUVM context, taken on its first GPU mapping or submission
    uint64_t lastSeq{0};     // its newest submission: the context is released only once the GPU is past it
    uint64_t lastVcnSeq{0};  // its newest VCN submission: checked against hardware VCN fence independent of gVcnStuck
    bool clientWorkRetired(uint64_t target) const {
        if (owner->gpuRetired() < target) return false;
        if (lastVcnSeq && owner->vcnRetired() < (target < lastVcnSeq ? target : lastVcnSeq)) return false;
        return true; }
    bool ensureVmid() {
        if (vmid) return true;
        if (!(vmid = owner->vmidAlloc())) return false;
        char n[20] = {0}; proc_selfname(n, sizeof n); owner->vmTag(vmid, proc_selfpid(), n);
        return true; }
    // refused or failed GPU mappings leave VAs the GPU will fault on: say so, with the process (first 40 per client)
    int mapComplaints{0};
    bool closing{false};     // clientClose entered: abort any BO create that dropped lock around vramClear
    bool leaked{false};      // closed while the GPU was not past its work: BOs kept (see clientClose)
    void mapComplain(const char *why, uint64_t va, uint64_t size, uint32_t op, uint32_t flags, IOReturn r) {
        if (mapComplaints++ >= 40) return;
        char n[20] = {0}; proc_selfname(n, sizeof n);
        IOLog("PhxBringup: GPU map %s: pid %d %s op %u flags 0x%x va 0x%llx size 0x%llx -> 0x%x\n", why, proc_selfpid(), n, op, flags, va, size, r); }
    // amdgpu clears a VA's page-table entries only after the fences of earlier work on that VM, and RADV frees and
    // unmaps BOs right after submitting work that uses them, relying on it. Unmapping at once let the GPU read a page
    // just cleared: a TCP read fault (GCVM_L2_PROTECTION_FAULT_STATUS 0x00b01136, VMID 11) wedged the gfx queue as
    // soon as the login session's apps started drawing (2026-10-24). Bounded like vmidFree (~2 s).
    bool waitGpuPastLast(const char *why) const {
        const uint64_t s = lastSeq;
        for (int i = 0; i < 2000 && owner->gpuRetired() < s; i++) { owner->recoverPoll(); IOSleep(1); }
        const uint64_t d = owner->gpuRetired();
        if (d < s) {
            OSIncrementAtomic(&gVmUnmapTimeouts);
            char n[20] = {0}; proc_selfname(n, sizeof n);
            IOLog("PhxBringup: %s: pid %d %s: GPU at %llu, client's last submission %llu after 2 s - left mapped\n", why, proc_selfpid(), n, d, s);
            return false;
        }
        // A killed video process can leave in-flight jobs on VCN4 even after the 200 ms watchdog
        // lets gpuRetired() bypass gq[2] for WindowServer. VCN4 cannot survive unmapping or freeing
        // pages under a running job, so wait up to 1 s for the VCN hardware fence before releasing.
        const uint64_t vs = lastVcnSeq;
        if (vs) {
            for (int i = 0; i < 1000 && owner->vcnRetired() < vs; i++) IOSleep(1);
            const uint64_t vd = owner->vcnRetired();
            if (vd < vs) {
                OSIncrementAtomic(&gVmUnmapTimeouts);
                char n[20] = {0}; proc_selfname(n, sizeof n);
                IOLog("PhxBringup: %s: pid %d %s: VCN at %llu, client's last VCN submission %llu after 1 s - left mapped\n", why, proc_selfpid(), n, vd, vs);
                return false;
            }
        }
        return true; }
    Bo *bos{nullptr};      // PHXN_MAX_BOS entries, index = handle
    Map *maps{nullptr};    // kMaxMaps entries
    bool ctx[PHXN_MAX_CTX + 1]{};
    uint64_t visUsed{0}, hiUsed{0}, gttUsed{0}, hostUsed{0};
    task_t task{nullptr};
    uint64_t emitted{0};
    uint32_t qmask{0};   // b72: queues this client has submitted to (gpuRetiredMask bits)
    uint32_t pendFenceHandle{0}, pendFenceOffset{0};
    uint64_t pendFenceSeq{0};
};

OSDefineMetaClassAndStructors(IOAccelPhxNativeClient, IOUserClient)

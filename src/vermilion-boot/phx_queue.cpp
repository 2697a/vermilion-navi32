// SPDX-License-Identifier: MIT
// phx_queue.cpp: GPU queues: ring writes, the global fence sequence, gpuRetired, gpuSubmit, doorbell and VRAM writes.
// Part of the PhxBringup.cpp translation unit (included there, in order); not compiled on its own.

void PhxBringup::ringPut(GpuQueue &q, uint32_t idx, uint32_t value) {
    const uint64_t slot = (q.wptr + idx) & (q.ringDw - 1);
    *reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + q.ringOff + slot * 4) = value;
}

uint64_t PhxBringup::queueFence(const GpuQueue &q) const {
    const volatile uint32_t *f = reinterpret_cast<const volatile uint32_t *>(fbAper->getVirtualAddress() + q.fenceOff);
    if (q.vcn) {   // VCN_ENC_CMD_FENCE writes the low 32 bits of the sequence only
        const uint64_t cur = gSeq;
        uint64_t v = (cur & ~0xFFFFFFFFull) | f[0];
        if (v > cur)
            v -= 1ull << 32;
        return v;
    }
    // GFX/MEC RELEASE_MEM writes a 64-bit sequence to an 8-byte aligned
    // address. Read it in one x86_64 load across low-word rollovers.
    return *reinterpret_cast<const volatile uint64_t *>(f);
}

// Everything up to the returned sequence has finished: the oldest submission still running on any queue, minus one.
// Lock-free reader: an entry is written before `tail` moves past it.
uint64_t PhxBringup::gpuRetiredMask(uint32_t qmask) const {
    uint64_t r = gSeq;
    for (uint32_t qi = 0; qi < 3; qi++) {
        const GpuQueue &q = gq[qi];
        if (!q.ready || !(qmask & (1u << qi)))
            continue;
        const uint64_t done = queueFence(q);
        const uint32_t tail = q.tail;
        for (uint32_t i = q.head; i != tail; i++) {
            if (q.fseq[i & 63] > done && q.vcn) {
                // b68: a hung VCN must not stall the GFX waits: past 200 ms the entry stops counting
                if (gVcnStuck)
                    break;
                uint64_t ns;
                absolutetime_to_nanoseconds(mach_absolute_time() - gVcnSubAbs[i & 63], &ns);
                if (ns > 200000000ull) {
                    if (OSCompareAndSwap(0, 1, reinterpret_cast<volatile UInt32 *>(&gVcnStuck))) {
                        gVcnStuckAbs = mach_absolute_time();
                        OSIncrementAtomic(&gVcnStuckCount);
                    }
                    break;
                }
            }
            if (q.fseq[i & 63] > done) {
                if (q.fseq[i & 63] - 1 < r)
                    r = q.fseq[i & 63] - 1;
                break;
            }
        }
    }
    return r;
}

// b72: the queue gpuSubmit / gpuSubmitVcn will use for this submission, as a gpuRetiredMask bit
uint32_t PhxBringup::submitQueueBit(bool gfx, bool vcn) const {
    if (vcn) {
        for (uint32_t i = 0; i < 3; i++)
            if (gq[i].vcn)
                return 1u << i;
        return 0;
    }
    return gfx ? (gq[1].ready ? 2u : 1u) : (gq[0].ready ? 1u : 2u);
}

IOReturn PhxBringup::gpuSubmit(uint32_t handle, bool gfx, const uint64_t *ibVa, const uint32_t *ibDw, uint32_t n, uint64_t *seqOut) {
    // graphics IBs go to the gfx queue and compute IBs to the compute queue; with one of them missing, the other runs both
    GpuQueue *qp = gfx ? (gq[1].ready ? &gq[1] : &gq[0]) : (gq[0].ready ? &gq[0] : &gq[1]);
    if (!qp->ready || !vmCtx(handle))
        return kIOReturnNotReady;
    GpuQueue &q = *qp;
    const bool stamp = gGpuTimeOn == 1 && handle && handle <= kMaxCtx;   // b157: GPU time per context
    const uint32_t need = n * 4 + 8 + (stamp ? phxgputime::kStartDw + phxgputime::kEndDw : 0);
    if (need + 16 > q.ringDw)
        return kIOReturnBadArgument;
    IOLockLock(gpuLock);
    // Ring space and the 64-entry history: retire finished entries, wait for the oldest one if needed (bounded, ~2 s).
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
    const uint32_t vmid = vmBind(handle);
    if (!vmid) {
        IOLockUnlock(gpuLock);
        return kIOReturnBusy;
    }
    uint32_t k = 0;
    const uint32_t qi = static_cast<uint32_t>(&q - gq);
    const uint64_t tsOff = PHX_GPUTIME_OFF + phxgputime::slotOff(qi, q.tail);
    uint32_t pk[phxgputime::kEndDw];
    if (stamp) {   // b157: clear the slot (0 = never stamped), then a top-of-pipe stamp before the IBs
        volatile uint32_t *ts = reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + tsOff);
        ts[0] = ts[1] = ts[2] = ts[3] = 0;
        for (uint32_t j = 0, c = phxgputime::emitStart(pk, fbMcBase + tsOff); j < c; j++)
            ringPut(q, k++, pk[j]);
    }
    for (uint32_t i = 0; i < n; i++) {
        ringPut(q, k++, 0xC0023F00);                               // INDIRECT_BUFFER
        // the CP wants the canonical (sign-extended) address: an upper-half IB (bit 47, where RADV puts them) with a
        // bare 16-bit high word silently wedges the queue
        const uint64_t cva = (ibVa[i] & (1ull << 47)) ? (ibVa[i] | 0xFFFF000000000000ull) : ibVa[i];
        ringPut(q, k++, static_cast<uint32_t>(cva) & ~3u);
        ringPut(q, k++, static_cast<uint32_t>(cva >> 32));
        // size | VMID, plus VALID on compute (gfx_v11_0_ring_emit_ib_compute; the gfx variant has no VALID bit)
        ringPut(q, k++, ibDw[i] | (q.gfx ? 0u : (1u << 23)) | (vmid << 24));
    }
    if (stamp)   // b157: the bottom-of-pipe stamp, ahead of the fence (both end-of-pipe events, in order)
        for (uint32_t j = 0, c = phxgputime::emitEnd(pk, fbMcBase + tsOff + 8); j < c; j++)
            ringPut(q, k++, pk[j]);
    const uint64_t seq = ++gSeq;
    hwv[vmid - kFirstUserVmid].lastSeq = seq;
    const uint64_t fenceMc = fbMcBase + q.fenceOff;
    ringPut(q, k++, 0xC0064900);                                   // RELEASE_MEM, as gfx_v11_0_ring_emit_fence
    ringPut(q, k++, 0x06603514);                                   // GCR SEQ|GL2_WB|GLM_INV|GLM_WB, CP 3, CACHE_FLUSH_AND_INV_TS, idx 5
    ringPut(q, k++, gEopIrq ? 0x42000000u : 0x40000000u);         // DATA_SEL 2 (64-bit), INT_SEL 2 with debug.phxeopirq (b60)
    ringPut(q, k++, static_cast<uint32_t>(fenceMc));
    ringPut(q, k++, static_cast<uint32_t>(fenceMc >> 32));
    ringPut(q, k++, static_cast<uint32_t>(seq));
    ringPut(q, k++, static_cast<uint32_t>(seq >> 32));
    ringPut(q, k++, gEopIrq ? static_cast<uint32_t>(seq) : 0u);     // reaches the IV's src_data[0] (b60)
    q.wptr += k;
    q.fseq[q.tail & 63] = seq;
    q.fend[q.tail & 63] = q.wptr;
    q.fctx[q.tail & 63] = stamp ? static_cast<uint16_t>(handle - 1) : phxgputime::kNoCtx;
    if (handle && handle <= kMaxCtx)
        ctxLastSubAbs[handle - 1] = mach_absolute_time();
    if (stamp && trace) {   // b158: per-submission trace
        uint32_t dw = 0;
        for (uint32_t i = 0; i < n; i++)
            dw += ibDw[i];
        q.fdw[q.tail & 63] = dw;
        q.fnib[q.tail & 63] = static_cast<uint8_t>(n > 255 ? 255 : n);
        q.fsub[q.tail & 63] = goldenTsc();
    }
    __asm__ __volatile__("" ::: "memory");
    q.fvmid[q.tail & 63] = static_cast<uint8_t>(vmid);   // b127: the VMID this entry ran in
    q.tail = q.tail + 1;
    busyKick();   // GPU busy sampler runs while GFX/compute queues have work
    // BAR0 is write-combined: drain the WC buffers so the packets are in VRAM before the CP is told about them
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

IOReturn PhxBringup::doorbellWrite(uint64_t byteOff, uint64_t value) {
    if (!doorbellMap)
        return kIOReturnNotReady;
    if ((byteOff & 7) || byteOff + 8 > doorbellMap->getLength())
        return kIOReturnBadArgument;
    // The doorbell aperture takes a 32-bit store of the write pointer (amdgpu's WDOORBELL32 is a writel at
    // index << 2). A 64-bit store works on the XTX but is worth A/B-ing here; phxdb32=1 selects the 32-bit form.
    volatile uint8_t *base = reinterpret_cast<volatile uint8_t *>(doorbellMap->getVirtualAddress());
    uint32_t db32 = 0;
    if (PE_parse_boot_argn("phxdb32", &db32, sizeof(db32)) && db32 == 1) {
        *reinterpret_cast<volatile uint32_t *>(base + byteOff) = static_cast<uint32_t>(value);
    } else {
        *reinterpret_cast<volatile uint64_t *>(base + byteOff) = value;
    }
    return kIOReturnSuccess;
}

// phx-dbprobe: write a pattern through a doorbell slot and read it back, and report the BAR2 mapping, so a
// doorbell path that never reaches the GPU can be told apart from a queue that never runs.
void PhxBringup::doorbellProbe() {
    if (!doorbellMap) {
        IOLog("PhxBringup: doorbell BAR2 not mapped\n");
        return;
    }
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(doorbellMap->getVirtualAddress());
    const uint64_t len = doorbellMap->getLength();
    IOLog("PhxBringup: doorbell BAR2 mapped, length 0x%llx\n", (unsigned long long)len);
    for (uint64_t off = 0; off + 8 <= len && off < 0x2000; off += 0x120) {
        const uint32_t pattern = 0xA5A50000u | static_cast<uint32_t>(off & 0xFFFF);
        base[off / 4] = pattern;
        const uint32_t back = base[off / 4];
        if (back)
            IOLog("PhxBringup: doorbell +0x%llx wrote 0x%08x read back 0x%08x\n", (unsigned long long)off, pattern, back);
    }
}

IOReturn PhxBringup::vramWrite(uint32_t byteOff, uint32_t value) {
    if (!fbAper)
        return kIOReturnNotReady;
    if ((byteOff & 3) || static_cast<uint64_t>(byteOff) + 4 > fbAperLen)
        return kIOReturnBadArgument;
    *reinterpret_cast<volatile uint32_t *>(fbAper->getVirtualAddress() + byteOff) = value;
    __asm__ __volatile__("sfence" ::: "memory");
    return kIOReturnSuccess;
}


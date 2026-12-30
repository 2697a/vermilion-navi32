// SPDX-License-Identifier: MIT
// phx_stats.cpp: GPU busy sampler, SMU 13.0.10 cached telemetry, and per-PID GPU time for Activity Monitor.
// Part of the PhxBringup.cpp translation unit (included after phx_vram.cpp, before phx_core.cpp).

static constexpr int kBusyMinUs = 500, kBusyMaxUs = 100000;
static constexpr int kBusyStopTries = 4;
static constexpr uint64_t kSmuMetricsVramOff = 0x09000000ull;   // programmed by bringup-b169.sh (SetDriverDramAddr)
static constexpr uint64_t kSmuCacheNs = 1000000000ull;          // poll SMU at most once per second
static constexpr uint32_t kSmuMsgTransferSmu2Dram = 0x12u;
static constexpr uint32_t kSmuTableMetrics = 5u;

static int gGpuBusyUs = 5000;   // b176: 200 Hz default (reduced from 500 Hz to lower kernel timer jitter)
static int gSmuPoll = 1;

static int phxGpuBusySysctl SYSCTL_HANDLER_ARGS {
    (void)arg1; (void)arg2;
    int v = gGpuBusyUs;
    const int e = sysctl_handle_int(oidp, &v, 0, req);
    if (e || !req->newptr) return e;
    if (v != 0 && (v < kBusyMinUs || v > kBusyMaxUs)) return EINVAL;
    gGpuBusyUs = v;
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxgpu_busy_us, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, phxGpuBusySysctl, "I",
            "GPU busy sampling period in us while GPU has work (500..100000, default 2000), 0 = off");

SYSCTL_INT(_debug, OID_AUTO, phxsmu_poll, CTLFLAG_RW | CTLFLAG_LOCKED, &gSmuPoll, 0,
           "1 = allow 1 Hz cached SMU 13.0.10 metrics reads (temp/power/fan/clocks), 0 = off");

static uint64_t phxAbsNs(uint64_t abs) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(abs, &ns);
    return ns;
}

bool PhxBringup::busyNow() const {
    if (!fbAper) return false;
    for (uint32_t qi = 0; qi < 2; qi++) {
        const GpuQueue &q = gq[qi];
        if (!q.ready || q.vcn) continue;
        const uint32_t tail = q.tail;
        if (tail != q.head && q.fseq[(tail - 1) & 63] > queueFence(q)) return true;
    }
    return false;
}

static void phxBusyTick(thread_call_param_t p0, thread_call_param_t) {
    static_cast<PhxBringup *>(p0)->busyTick();
}

void PhxBringup::busyKick() {
    const uint64_t now = mach_absolute_time();
    busySampler.lastSubmitNs = phxAbsNs(now);
    thread_call_t c = busyCall;
    if (!c || busyStopping || gGpuBusyUs <= 0) return;
    if (!OSCompareAndSwap(0, 1, &busyArmed)) return;
    busySampler.start(busySampler.lastSubmitNs);
    uint64_t period = 0;
    nanoseconds_to_absolutetime(static_cast<uint64_t>(gGpuBusyUs) * 1000, &period);
    busyNextAbs = now + period;
    thread_call_enter_delayed(c, busyNextAbs);
}

void PhxBringup::busyTick() {
    const int us = gGpuBusyUs;
    const uint64_t now = mach_absolute_time();
    if (busyStopping || us <= 0) { busyArmed = 0; return; }
    const bool more = busySampler.tick(busyNow(), phxAbsNs(now), static_cast<uint64_t>(us) * 1000);
    uint64_t period = 0;
    nanoseconds_to_absolutetime(static_cast<uint64_t>(us) * 1000, &period);
    if (more) {
        busyNextAbs += period;
        if (busyNextAbs <= now) busyNextAbs = now + period;
        thread_call_enter_delayed(busyCall, busyNextAbs);
        return;
    }
    busyArmed = 0;
    __asm__ __volatile__("mfence" ::: "memory");
    if (phxAbsNs(now) < busySampler.lastSubmitNs + phxbusy::kIdleStopNs && OSCompareAndSwap(0, 1, &busyArmed)) {
        busyNextAbs = now + period;
        thread_call_enter_delayed(busyCall, busyNextAbs);
    }
}

void PhxBringup::busyStop() {
    if (gpuLock) IOLockLock(gpuLock);
    busyStopping = 1;
    if (gpuLock) IOLockUnlock(gpuLock);
    thread_call_t c = busyCall;
    if (!c) return;
    for (int i = 0; i < kBusyStopTries; i++) {
        thread_call_cancel_wait(c);
        if (thread_call_free(c)) { busyCall = nullptr; return; }
    }
    IOLog("PhxBringup: busy sampler thread call stayed pending; not freed\n");
}

void PhxBringup::smuMetricsRefresh(uint64_t nowNs) {
    if (!gSmuPoll || !mmio || !fbAper || !gpuReady() || gDalDead) return;
    if (fbAperLen < kSmuMetricsVramOff + phxbusy::kSmuMetricsDwords * 4ull) return;
    if (smuCacheNs && nowNs >= smuCacheNs && nowNs - smuCacheNs < kSmuCacheNs) return;
    if (!OSCompareAndSwap(0, 1, &smuRefreshing)) return;
    uint32_t resp = 0, after = 0;
    if (smuMessage(kSmuMsgTransferSmu2Dram, kSmuTableMetrics, &resp, &after) == kIOReturnSuccess && resp == 1u) {
        hdpFlush();
        const volatile uint32_t *src = reinterpret_cast<const volatile uint32_t *>(
            fbAper->getVirtualAddress() + kSmuMetricsVramOff);
        uint32_t w[phxbusy::kSmuMetricsDwords];
        for (uint32_t i = 0; i < phxbusy::kSmuMetricsDwords; i++)
            w[i] = src[i];
        phx_gpu_stats parsed{};
        if (phxbusy::parseSmuMetrics(w, parsed)) {
            smuCache = parsed;
            smuCacheNs = nowNs;
        }
    }
    OSCompareAndSwap(1, 0, &smuRefreshing);
}

void PhxBringup::gpuStats(phx_gpu_stats *s) {
    const uint64_t nowNs = phxAbsNs(mach_absolute_time());
    smuMetricsRefresh(nowNs);
    *s = smuCache;   // copies SMU fields (smu_valid=0 if never read)
    s->version = PHX_GPU_STATS_VERSION;
    s->size = sizeof(*s);
    s->now_ns = nowNs;
    s->busy_ns = busySampler.busyNs;
    s->samples = busySampler.samples;
    s->busy_samples = busySampler.busySamples;
    uint64_t total = fbSize > PHX_VRAM_POOL_BASE + kVramTopReserve ? fbSize - PHX_VRAM_POOL_BASE - kVramTopReserve : fbSize;
    uint64_t used = 0;
    if (vramLock) {
        IOLockLock(vramLock);
        if (vpool && vpool->end) {
            total = (vpool->end - vpool->base) + (vispool && vispool->end ? (vispool->end - vispool->base) : 0);
            used = vpool->used + (vispool ? vispool->used : 0);
        }
        IOLockUnlock(vramLock);
    }
    if (!used) {
        const SInt64 fallback = gBoBytes[0] + gBoBytes[1];
        if (fallback > 0) used = static_cast<uint64_t>(fallback);
    }
    s->vram_total = total;
    s->vram_used = used;
}

void PhxBringup::gpuPidTime(phx_gpu_pid_time *pt) {
    pt->version = PHX_GPU_PID_TIME_VERSION;
    pt->size = sizeof(*pt);
    pt->gpu_time_ns = 0;
    pt->last_submit_abs = 0;
    if (!gpuLock || pt->pid <= 0) return;
    uint64_t ticks = 0, lastAbs = 0;
    IOLockLock(gpuLock);
    for (uint32_t qi = 0; qi < 2; qi++)
        if (gq[qi].ready && !gq[qi].vcn)
            retireLocked(gq[qi]);
    for (uint32_t c = 0; c < kMaxCtx; c++) {
        if (ctxPid[c] != pt->pid) continue;
        ticks += ctxGpuTicks[0][c] + ctxGpuTicks[1][c];
        if (ctxLastSubAbs[c] > lastAbs) lastAbs = ctxLastSubAbs[c];
    }
    IOLockUnlock(gpuLock);
    // 100 MHz GOLDEN_TSC -> 10 ns per tick
    pt->gpu_time_ns = ticks * 10ull;
    pt->last_submit_abs = lastAbs;
}

static int phxSmuMetricsSysctl SYSCTL_HANDLER_ARGS {
    (void)arg1; (void)arg2;
    if (req->newptr) return EPERM;
    char b[384];
    int len = 0;
    if (!gPhx) {
        len = snprintf(b, sizeof b, "no PhxBringup");
    } else {
        phx_gpu_stats st{};
        gPhx->gpuStats(&st);
        if (!st.smu_valid) {
            len = snprintf(b, sizeof b, "smu=unavailable poll=%d dal_dead=%d", gSmuPoll, gDalDead);
        } else {
            len = snprintf(b, sizeof b,
                "gfx=%u MHz soc=%u MHz uclk=%u MHz fclk=%u MHz vclk0=%u MHz | "
                "act gfx=%u%% uclk=%u%% vcn0=%u%% | "
                "power socket=%u W board=%u W | "
                "temp edge=%u C hot=%u C mem=%u C | "
                "fan=%u%% (%u RPM) | pcie=Gen%u x%u | vram=%llu/%llu MiB",
                st.gfx_clk_mhz, st.soc_clk_mhz, st.uclk_mhz, st.fclk_mhz, st.vclk0_mhz,
                st.gfx_act_pct, st.uclk_act_pct, st.vcn0_act_pct,
                st.power_socket_w, st.power_board_w,
                st.temp_edge_c, st.temp_hot_c, st.temp_mem_c,
                st.fan_pwm_pct, st.fan_rpm, st.pcie_rate, st.pcie_width,
                st.vram_used >> 20, st.vram_total >> 20);
        }
    }
    const size_t out = len < 0 ? 0 : (static_cast<size_t>(len) >= sizeof b ? sizeof b - 1 : static_cast<size_t>(len));
    return SYSCTL_OUT(req, b, out + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, phxsmu_metrics, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, phxSmuMetricsSysctl,
            "A", "Cached 1 Hz SMU 13.0.10 metrics (clocks, activity, power, temperatures, fan, VRAM)");

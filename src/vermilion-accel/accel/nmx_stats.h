// SPDX-License-Identifier: MIT
// nmx_stats.h: NMXAccelStatistics (subclasses Apple's IOAccelStatistics2).
// Publishes Apple AMD PerformanceStatistics keys (Activity Monitor GPU History / % GPU, iStat Menus, Stats.app):
//   "Device Utilization %", "vramFreeBytes", "vramUsedBytes",
//   "Core Clock(MHz)", "Memory Clock(MHz)", "Temperature(C)", "Hotspot Temperature(C)", "Memory Temperature(C)",
//   "Fan Speed(%)", "Fan Speed(RPM)", "Total Power(W)", "Socket Power(W)", "VCN Utilization %"
// Also syncs "accumulatedGPUTime" and "lastSubmittedTime" on live NMX2DContext children for Activity Monitor GPU Time.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>

#include "iofam/IOAccelStatistics2.h"
#include "../../vermilion-boot/PhxGpuStats.h"

class NMXAccelStatistics : public IOAccelStatistics2 {
    OSDeclareDefaultStructors(NMXAccelStatistics)
public:
    static constexpr uint64_t kMinIntervalNs = 50000000ull;    // 50 ms min interval for utilization smoothing
    static constexpr uint64_t kPidSyncIntervalNs = 250000000ull; // 250 ms min interval for 2D context GPU-time sync

    static NMXAccelStatistics *make(IOService *accel, IOService *bringup) {
        NMXAccelStatistics *s = OSTypeAlloc(NMXAccelStatistics);
        if (!s) return nullptr;
        s->fLock = IOLockAlloc();
        s->fFn = OSSymbol::withCString(PHX_GPU_STATS_FN);
        s->fPidFn = OSSymbol::withCString(PHX_GPU_PID_TIME_FN);
        s->fAccel = accel;
        if (bringup && bringup->getProperty("phx-gpu-stats-fn") == kOSBooleanTrue) {
            s->fBringup = bringup;
            bringup->retain();
        }
        return s;
    }

    void writeInternalStats(OSDictionary *d, bool reset) APPLE_KEXT_OVERRIDE {
        IOAccelStatistics2::writeInternalStats(d, reset);
        if (!d || !fBringup || !fFn || !fLock) return;
        phx_gpu_stats st{};
        st.version = PHX_GPU_STATS_VERSION;
        st.size = sizeof(st);
        if (fBringup->callPlatformFunction(fFn, false, &st, nullptr, nullptr, nullptr) != kIOReturnSuccess) return;

        bool doPidSync = false;
        IOLockLock(fLock);
        if (!fPrevNow) {
            fPrevBusy = st.busy_ns;
            fPrevNow = st.now_ns;
        } else {
            const int u = phxbusy::utilization(fPrevBusy, fPrevNow, st.busy_ns, st.now_ns, kMinIntervalNs);
            if (u >= 0) {
                fUtil = static_cast<uint64_t>(u);
                if (reset) { fPrevBusy = st.busy_ns; fPrevNow = st.now_ns; }
            }
        }
        if (st.now_ns >= fLastPidSyncNs + kPidSyncIntervalNs) {
            fLastPidSyncNs = st.now_ns;
            doPidSync = true;
        }
        const uint64_t util = fUtil;
        IOLockUnlock(fLock);

        put(d, "Device Utilization %", util);
        put(d, "vramFreeBytes", phxbusy::vramFree(st));
        put(d, "vramUsedBytes", st.vram_used);
        if (st.smu_valid) {
            put(d, "Core Clock(MHz)", st.gfx_clk_mhz);
            put(d, "Memory Clock(MHz)", st.uclk_mhz);
            put(d, "Temperature(C)", st.temp_edge_c);
            put(d, "Hotspot Temperature(C)", st.temp_hot_c);
            put(d, "Memory Temperature(C)", st.temp_mem_c);
            put(d, "Fan Speed(%)", st.fan_pwm_pct);
            put(d, "Fan Speed(RPM)", st.fan_rpm);
            put(d, "Total Power(W)", st.power_board_w);
            put(d, "Socket Power(W)", st.power_socket_w);
            put(d, "VCN Utilization %", st.vcn0_act_pct);
        }
        if (doPidSync) syncSubmitterGpuTime();
    }

    void free() APPLE_KEXT_OVERRIDE {
        if (fBringup) { fBringup->release(); fBringup = nullptr; }
        if (fFn) { fFn->release(); fFn = nullptr; }
        if (fPidFn) { fPidFn->release(); fPidFn = nullptr; }
        if (fLock) { IOLockFree(fLock); fLock = nullptr; }
        fAccel = nullptr;
        IOAccelStatistics2::free();
    }

private:
    static void put(OSDictionary *d, const char *key, uint64_t v) {
        if (OSNumber *n = OSNumber::withNumber(v, 64)) { d->setObject(key, n); n->release(); }
    }
    static int32_t parseCreatorPid(IORegistryEntry *e) {
        OSObject *obj = e->copyProperty("IOUserClientCreator");
        OSString *str = OSDynamicCast(OSString, obj);
        int32_t pid = 0;
        if (str) {
            const char *s = str->getCStringNoCopy();
            if (s && s[0] == 'p' && s[1] == 'i' && s[2] == 'd' && s[3] == ' ') {
                int32_t v = 0;
                for (const char *p = s + 4; *p >= '0' && *p <= '9'; p++) {
                    v = v * 10 + (*p - '0');
                    if (v > 999999) break;
                }
                pid = v;
            }
        }
        if (obj) obj->release();
        return pid;
    }
    void syncSubmitterGpuTime() {
        if (!fAccel || !fBringup || !fPidFn) return;
        OSIterator *it = fAccel->getChildIterator(gIOServicePlane);
        if (!it) return;
        while (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
            if (!child->metaCast("IOAccelSubmitter2")) continue;
            const int32_t pid = parseCreatorPid(child);
            if (pid <= 0) continue;
            phx_gpu_pid_time pt{};
            pt.version = PHX_GPU_PID_TIME_VERSION;
            pt.size = sizeof(pt);
            pt.pid = pid;
            if (fBringup->callPlatformFunction(fPidFn, false, &pt, nullptr, nullptr, nullptr) == kIOReturnSuccess &&
                pt.gpu_time_ns > 0) {
                child->setProperty("accumulatedGPUTime", pt.gpu_time_ns, 64);
                if (pt.last_submit_abs) child->setProperty("lastSubmittedTime", pt.last_submit_abs, 64);
            }
        }
        it->release();
    }

    IOService *fAccel = nullptr;
    IOService *fBringup = nullptr;
    const OSSymbol *fFn = nullptr;
    const OSSymbol *fPidFn = nullptr;
    IOLock *fLock = nullptr;
    uint64_t fPrevBusy = 0, fPrevNow = 0, fUtil = 0, fLastPidSyncNs = 0;
};
OSDefineMetaClassAndStructors(NMXAccelStatistics, IOAccelStatistics2)

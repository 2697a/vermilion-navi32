// SPDX-License-Identifier: MIT
// PhxGpuStats.h: GPU busy sampler, VRAM accounting, SMU 13.0.10 cached telemetry, and per-PID GPU time
// shared between VermilionBoot.kext, VermilionAccel.kext (NMXAccelStatistics), and host unit tests.
#pragma once
#include <stdint.h>

#define PHX_GPU_STATS_FN "phxGpuStats"
#define PHX_GPU_STATS_VERSION 2u

struct phx_gpu_stats {
    uint32_t version, size;   // in: PHX_GPU_STATS_VERSION and sizeof(phx_gpu_stats); out: the kext's
    uint64_t now_ns;          // monotonic clock (mach_absolute_time in ns)
    uint64_t busy_ns;         // GFX + compute busy time since boot (sampled)
    uint64_t samples, busy_samples;
    uint64_t vram_total;      // usable device-local VRAM bytes
    uint64_t vram_used;       // live VRAM bytes held across pools
    // v2: SMU 13.0.10 live hardware telemetry (valid=1 when populated)
    uint32_t smu_valid;
    uint32_t gfx_clk_mhz;
    uint32_t soc_clk_mhz;
    uint32_t uclk_mhz;
    uint32_t fclk_mhz;
    uint32_t vclk0_mhz;
    uint16_t gfx_act_pct;
    uint16_t uclk_act_pct;
    uint16_t vcn0_act_pct;
    uint16_t power_socket_w;
    uint16_t power_board_w;
    uint16_t temp_edge_c;
    uint16_t temp_hot_c;
    uint16_t temp_mem_c;
    uint16_t fan_rpm;
    uint8_t  fan_pwm_pct;
    uint8_t  pcie_rate;
    uint8_t  pcie_width;
    uint8_t  _pad;
};
static_assert(sizeof(phx_gpu_stats) == 104, "phx_gpu_stats is 104 B");

#define PHX_GPU_PID_TIME_FN "phxGpuPidTime"
#define PHX_GPU_PID_TIME_VERSION 1u

struct phx_gpu_pid_time {
    uint32_t version, size;   // in: PHX_GPU_PID_TIME_VERSION and sizeof(phx_gpu_pid_time)
    int32_t  pid;             // in: target PID
    uint32_t _pad;
    uint64_t gpu_time_ns;     // out: accumulated GFX + compute GPU time in ns
    uint64_t last_submit_abs; // out: last mach_absolute_time() submission by this PID
};
static_assert(sizeof(phx_gpu_pid_time) == 32, "phx_gpu_pid_time is 32 B");

namespace phxbusy {

constexpr uint64_t kDefPeriodUs = 2000;          // debug.phxgpu_busy_us default: one sample every 2 ms while in use
constexpr uint64_t kIdleStopNs = 250000000ull;   // sampling stops 250 ms after the last submission (with the GPU idle)
constexpr uint64_t kMaxCreditPeriods = 4;        // a late sample credits at most 4 periods
constexpr uint32_t kSmuMetricsDwords = 39;       // 156 bytes: head of SmuMetrics_t (smu13_driver_if_v13_0_0.h)

// Sample-and-hold busy time accumulator. Returns whether to keep sampling.
struct Sampler {
    uint64_t busyNs, samples, busySamples;
    uint64_t lastSampleNs;
    uint64_t lastSubmitNs;
    void start(uint64_t now) { lastSampleNs = now; }
    bool tick(bool busy, uint64_t now, uint64_t periodNs) {
        const uint64_t dt = now > lastSampleNs ? now - lastSampleNs : 0;
        const uint64_t cap = periodNs * kMaxCreditPeriods;
        lastSampleNs = now;
        samples++;
        if (busy) {
            busySamples++;
            busyNs += dt < cap ? dt : cap;
            return true;
        }
        return now < lastSubmitNs + kIdleStopNs;
    }
};

// Utilization in percent (0..100) over [prev, cur]; -1 when interval < minNs.
inline int utilization(uint64_t prevBusyNs, uint64_t prevNowNs, uint64_t busyNs, uint64_t nowNs, uint64_t minNs) {
    if (nowNs <= prevNowNs || nowNs - prevNowNs < minNs) return -1;
    const uint64_t dt = nowNs - prevNowNs;
    const uint64_t db = busyNs > prevBusyNs ? busyNs - prevBusyNs : 0;
    const uint64_t pct = (db * 100 + dt / 2) / dt;
    return pct > 100 ? 100 : static_cast<int>(pct);
}

inline uint64_t vramFree(const phx_gpu_stats &s) {
    return s.vram_total > s.vram_used ? s.vram_total - s.vram_used : 0;
}

// Parse 39 little-endian dwords (156 bytes) of SMU 13.0.0/13.0.10 SmuMetrics_t into phx_gpu_stats.
// Returns true if metricsCounter != 0 and temperatures look sane.
inline bool parseSmuMetrics(const uint32_t w[kSmuMetricsDwords], phx_gpu_stats &out) {
    auto rd16 = [w](uint32_t byteOff) -> uint16_t {
        const uint32_t dw = w[byteOff >> 2];
        return static_cast<uint16_t>((dw >> ((byteOff & 2u) * 8u)) & 0xFFFFu);
    };
    auto rd8 = [w](uint32_t byteOff) -> uint8_t {
        const uint32_t dw = w[byteOff >> 2];
        return static_cast<uint8_t>((dw >> ((byteOff & 3u) * 8u)) & 0xFFu);
    };
    const uint32_t counter = w[80 / 4];
    const uint16_t tEdge = rd16(120);
    const uint16_t tHot = rd16(122);
    const uint16_t tMem = rd16(128);
    if (!counter || tEdge == 0xFFFFu || tEdge > 150u)
        return false;
    out.smu_valid = 1;
    const uint16_t avgGfx = rd16(56);
    out.gfx_clk_mhz = (avgGfx > 0 && avgGfx < 4500u) ? avgGfx : w[0];
    out.soc_clk_mhz = w[1];
    out.uclk_mhz = w[2];
    out.fclk_mhz = w[3];
    out.vclk0_mhz = w[5];
    out.gfx_act_pct = rd16(104);
    out.uclk_act_pct = rd16(106);
    out.vcn0_act_pct = rd16(108);
    out.power_socket_w = rd16(116);
    out.power_board_w = rd16(118);
    out.temp_edge_c = tEdge;
    out.temp_hot_c = tHot;
    out.temp_mem_c = tMem;
    out.pcie_rate = rd8(148);
    out.pcie_width = rd8(149);
    out.fan_pwm_pct = rd8(150);
    out.fan_rpm = rd16(152);
    return true;
}

}  // namespace phxbusy

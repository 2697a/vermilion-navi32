// SPDX-License-Identifier: MIT
// gpu_stats_test.cpp: host test of PhxGpuStats.h (busy sampler, utilization, VRAM free, SMU 13.0.10 metrics parser).
// c++ -std=c++17 -Wall -Wextra -Werror -I src/vermilion-boot -o /tmp/gpu_stats_test tests/kext/gpu_stats_test.cpp
#include <cstdio>
#include <cstring>

#include "PhxGpuStats.h"

using namespace phxbusy;

static int gN, gF;
#define CHECK(c) do { gN++; if (!(c)) { gF++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static constexpr uint64_t kMs = 1000000;

static int simulate(double busyMs, double frameMs, uint64_t periodUs, double seconds) {
    Sampler s{};
    const uint64_t period = periodUs * 1000;
    uint64_t t = 1000 * kMs + 333333;
    s.lastSubmitNs = t;
    s.start(t);
    const uint64_t end = t + static_cast<uint64_t>(seconds * 1e9);
    const uint64_t frame = static_cast<uint64_t>(frameMs * kMs), work = static_cast<uint64_t>(busyMs * kMs);
    while (t < end) {
        t += period;
        const uint64_t inFrame = (t - 1000 * kMs) % frame;
        s.lastSubmitNs = t - inFrame;
        if (!s.tick(inFrame < work, t, period)) break;
    }
    return utilization(0, 0, s.busyNs, end - (1000 * kMs + 333333), 1);
}

static void put16(uint32_t w[kSmuMetricsDwords], uint32_t off, uint16_t v) {
    uint8_t *b = reinterpret_cast<uint8_t *>(w);
    b[off] = static_cast<uint8_t>(v & 0xFFu);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
}

static void testSmuParse() {
    uint32_t w[kSmuMetricsDwords]{};
    phx_gpu_stats st{};
    CHECK(!parseSmuMetrics(w, st));   // counter == 0 refused

    // Exact live RX 7700 XT values captured on hardware
    w[0] = 1200; w[1] = 1500; w[2] = 772; w[3] = 1000; w[5] = 2933;
    w[80 / 4] = 444;
    put16(w, 104, 71); put16(w, 106, 3); put16(w, 108, 74);
    put16(w, 116, 62); put16(w, 118, 84);
    put16(w, 120, 45); put16(w, 122, 56); put16(w, 128, 60);
    uint8_t *b = reinterpret_cast<uint8_t *>(w);
    b[148] = 4; b[149] = 16; b[150] = 30;
    put16(w, 152, 1278);

    CHECK(parseSmuMetrics(w, st));
    CHECK(st.smu_valid == 1);
    CHECK(st.gfx_clk_mhz == 1200 && st.soc_clk_mhz == 1500 && st.uclk_mhz == 772 && st.fclk_mhz == 1000 && st.vclk0_mhz == 2933);
    CHECK(st.gfx_act_pct == 71 && st.uclk_act_pct == 3 && st.vcn0_act_pct == 74);
    CHECK(st.power_socket_w == 62 && st.power_board_w == 84);
    CHECK(st.temp_edge_c == 45 && st.temp_hot_c == 56 && st.temp_mem_c == 60);
    CHECK(st.pcie_rate == 4 && st.pcie_width == 16 && st.fan_pwm_pct == 30 && st.fan_rpm == 1278);

    // Navi 32 AverageGfxclk (offset 56) overrides nominal w[0] when present
    put16(w, 56, 2415);
    phx_gpu_stats stAvg{};
    CHECK(parseSmuMetrics(w, stAvg));
    CHECK(stAvg.gfx_clk_mhz == 2415);

    // Bogus temperature rejected
    put16(w, 120, 200);
    phx_gpu_stats bad{};
    CHECK(!parseSmuMetrics(w, bad));
}

int main() {
    static_assert(sizeof(phx_gpu_stats) == 104, "stats");
    static_assert(sizeof(phx_gpu_pid_time) == 32, "pid_time");
    Sampler s{};
    s.start(100 * kMs);
    s.lastSubmitNs = 100 * kMs;
    CHECK(s.tick(true, 102 * kMs, 2 * kMs) && s.busyNs == 2 * kMs && s.samples == 1 && s.busySamples == 1);
    CHECK(s.tick(true, 120 * kMs, 2 * kMs) && s.busyNs == 10 * kMs);
    CHECK(s.tick(false, 122 * kMs, 2 * kMs) && s.busyNs == 10 * kMs && s.samples == 3 && s.busySamples == 2);
    CHECK(s.tick(false, 100 * kMs + kIdleStopNs - 1, 2 * kMs));
    CHECK(!s.tick(false, 100 * kMs + kIdleStopNs, 2 * kMs));
    CHECK(s.tick(true, 100 * kMs + kIdleStopNs + 10 * kMs, 2 * kMs));

    Sampler b{};
    b.start(50 * kMs);
    CHECK(b.tick(true, 40 * kMs, 2 * kMs) && b.busyNs == 0);

    CHECK(utilization(0, 0, 500 * kMs, 1000 * kMs, 50 * kMs) == 50);
    CHECK(utilization(100 * kMs, 1000 * kMs, 100 * kMs, 2000 * kMs, 50 * kMs) == 0);
    CHECK(utilization(0, 0, 2000 * kMs, 1000 * kMs, 50 * kMs) == 100);
    CHECK(utilization(0, 0, 5 * kMs, 1000 * kMs, 50 * kMs) == 1);
    CHECK(utilization(0, 1000 * kMs, 10 * kMs, 1040 * kMs, 50 * kMs) == -1);
    CHECK(utilization(0, 1000 * kMs, 10 * kMs, 1000 * kMs, 0) == -1);
    CHECK(utilization(50 * kMs, 0, 10 * kMs, 1000 * kMs, 50 * kMs) == 0);

    const int u60 = simulate(4.0, 16.667, kDefPeriodUs, 10);
    const int u240 = simulate(3.0, 4.1667, kDefPeriodUs, 10);
    const int ufull = simulate(10.0, 10.0, kDefPeriodUs, 5);
    const int ulow = simulate(0.5, 16.667, kDefPeriodUs, 20);
    CHECK(u60 >= 21 && u60 <= 27);
    CHECK(u240 >= 68 && u240 <= 76);
    CHECK(ufull == 100);
    CHECK(ulow >= 1 && ulow <= 5);

    phx_gpu_stats st{};
    st.vram_total = 100; st.vram_used = 30;
    CHECK(vramFree(st) == 70);
    st.vram_used = 130;
    CHECK(vramFree(st) == 0);

    testSmuParse();

    std::printf("gpu_stats_test: %d/%d checks passed\n", gN - gF, gN);
    return gF ? 1 : 0;
}

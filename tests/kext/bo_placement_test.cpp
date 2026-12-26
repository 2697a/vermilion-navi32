// SPDX-License-Identifier: MIT
// Exercise the N48N BoCreate routing and result encoding without a GPU or kernel.
#include "PhxBoPlacement.h"
#include <cstdio>

using phxvram::BoRoute;
using phxvram::routeBo;
using phxvram::placementBits;

static int checks, fails;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    // Wire values from the client side. The high-pool accounting bit alone is ambiguous.
    constexpr uint64_t vram = 4, gtt = 2, cpu = 1, noCpu = 2;
    constexpr uint64_t system = 0x20000000u, prefer = 0x40000000u;
    constexpr uint64_t size = 34ull << 20, off = 512ull << 20;
    constexpr uint32_t hi = 6, visible = 3, gttBits = 2;

    // Legacy requests keep both routes and the exact original reply, even for real VRAM.
    CHECK(routeBo(vram, noCpu, true, size, size) == BoRoute::Private);
    CHECK(routeBo(vram | gtt, 0, true, size, 0) == BoRoute::Bar);
    CHECK(routeBo(vram, cpu, true, size, size) == BoRoute::Bar);
    CHECK(routeBo(vram, cpu | noCpu, true, size, size) == BoRoute::System);
    CHECK(routeBo(gtt, noCpu, true, size, size) == BoRoute::System);
    CHECK(routeBo(vram, noCpu, false, size, size) == BoRoute::System);
    CHECK(placementBits(noCpu, hi, off, false) == 6);
    CHECK(placementBits(cpu, visible, off, true) == 3);
    CHECK(placementBits(0, visible, 0, false) == 3);

    // A private request must pass all existing gates. An exhausted pool never routes to BAR.
    CHECK(routeBo(vram, prefer | noCpu, true, size, size) == BoRoute::Private);
    CHECK(routeBo(vram, prefer | noCpu, false, size, size) == BoRoute::System);
    CHECK(routeBo(vram, prefer | noCpu, true, size, size - 1) == BoRoute::System);
    CHECK(routeBo(vram, prefer | noCpu, true, size, 0) == BoRoute::System);
    CHECK(routeBo(vram, prefer, true, size, size) == BoRoute::Invalid);
    CHECK(routeBo(vram, prefer | cpu | noCpu, true, size, size) == BoRoute::Invalid);
    CHECK(routeBo(gtt, prefer | noCpu, true, size, size) == BoRoute::Invalid);
    CHECK(routeBo(vram, prefer | system | noCpu, false, size, size) == BoRoute::Invalid);
    CHECK(routeBo(vram, system | noCpu, true, size, size) == BoRoute::System);
    CHECK(routeBo(vram, system | cpu, true, size, size) == BoRoute::System);
    CHECK(routeBo(gtt, system, true, size, size) == BoRoute::System);

    // Report the final backing after allocation and clear, including every system fallback.
    CHECK(placementBits(prefer | noCpu, hi, off, false) == 30);
    CHECK(placementBits(prefer | noCpu, hi, 0, false) == 14);
    CHECK(placementBits(prefer | noCpu, visible, 0, false) == 11);
    CHECK(placementBits(prefer | noCpu, gttBits, 0, false) == 10);
    CHECK(placementBits(system | noCpu, hi, 0, false) == 14);
    CHECK(placementBits(system | cpu, visible, 0, false) == 11);
    CHECK(placementBits(prefer | noCpu, visible, off, true) == 11);

    // Process admission modes: 0 off, 1 allow-list, 2 allow-all except deny-list; WindowServer always excluded.
    using phxvram::allowProc;
    CHECK(!allowProc(0, "WeChat", "", "WeChat"));
    CHECK(allowProc(1, "WeChat,Antigravity Helper,Xcode", "", "WeChat"));
    CHECK(allowProc(1, "WeChat,Antigravity Helper,Xcode", "", "Antigravity Helper"));
    CHECK(allowProc(1, "WeChat, Antigravity Helper , Xcode", "", "Antigravity Helper"));
    CHECK(!allowProc(1, "WeChat,Antigravity Helper", "", "CrossDesk"));
    CHECK(!allowProc(1, "WindowServer,WeChat", "", "WindowServer"));
    CHECK(!allowProc(1, "", "", "WeChat"));
    CHECK(allowProc(2, "WeChat", "", "CrossDesk"));
    CHECK(allowProc(2, "WeChat", "", "WeChat"));
    CHECK(allowProc(2, "WeChat", "", "Google Chrome Helper (GPU)"));
    CHECK(!allowProc(2, "WeChat", "", "WindowServer"));
    CHECK(!allowProc(2, "WeChat", "BadApp,Other App", "BadApp"));
    CHECK(!allowProc(2, "WeChat", "BadApp, Other App ", "Other App"));
    CHECK(allowProc(2, "WeChat", "BadApp,Other App", "GoodApp"));
    CHECK(!allowProc(2, "", "", ""));
    CHECK(!allowProc(3, "", "", "WeChat"));

    std::printf("bo_placement_test: %d/%d passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}

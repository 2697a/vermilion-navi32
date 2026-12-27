// SPDX-License-Identifier: MIT
// Shared, GPU-independent admission and accounting for b174 private compositor textures.
#pragma once
#include "PhxBoPlacement.h"
#include "PhxVramPool.h"

namespace phxvram {
inline bool wsIdentity(bool entitled, bool sameTask, bool scanOwner, uint32_t uid, int parent, int pid, int opener) {
    return entitled && sameTask && scanOwner && uid == 88 && parent == 1 && pid > 1 && pid == opener;
}

// One budget for the whole boot, including all outstanding reservations. Disable
// invalidates uncommitted reservations even if the very same PID is re-enabled.
// No lock is held over a VRAM clear. Only successful pool returns refund a charge.
struct WsBudget {
    static constexpr uint64_t limit = 1024ull << 20;
    static uint64_t read(const uint64_t &n) { return __atomic_load_n(&n, __ATOMIC_ACQUIRE); }
    static void add(uint64_t &n, uint64_t v=1) { __atomic_fetch_add(&n, v, __ATOMIC_RELAXED); }
    static bool swap(uint64_t &n, uint64_t &old, uint64_t next) {
        return __atomic_compare_exchange_n(&n, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    uint32_t pid() const { return static_cast<uint32_t>(read(key)); }
    void configure(uint32_t next) {
        uint64_t old = read(key);
        while (!swap(key, old, ((old + (1ull << 32)) & ~0xffffffffull) | next)) {}
    }
    uint64_t reserve(uint32_t caller, uint64_t bytes) {
        add(requestCount);
        const uint64_t ticket = read(key);
        if (caller > 1 && caller == static_cast<uint32_t>(ticket) && bytes && bytes <= limit) {
            const uint64_t charge = sizeFor(bytes);
            uint64_t old = read(charged);
            while (old <= limit - charge) {
                if (!swap(charged, old, old + charge)) continue;
                uint64_t prev = read(high);
                while (prev < old + charge && !swap(high, prev, old + charge)) {}
                return ticket;
            }
        }
        add(fallbackCount);
        return 0;
    }
    // Final check after allocation, zeroing and descriptor creation.
    bool commit(uint64_t ticket) {
        if (!ticket || read(key) != ticket) return false;
        add(placedCount);
        return true;
    }
    void cancel(uint64_t bytes, bool returned) {
        add(fallbackCount);
        if (returned) refund(bytes);
        else quarantine(bytes);
    }
    void quarantine(uint64_t bytes) { add(held, sizeFor(bytes)); }
    void retire(uint64_t bytes) { refund(bytes); add(releaseCount); }
    uint64_t used() const { return read(charged); }
    uint64_t peak() const { return read(high); }
    uint64_t placed() const { return read(placedCount); }
    uint64_t requests() const { return read(requestCount); }
    uint64_t fallback() const { return read(fallbackCount); }
    uint64_t released() const { return read(releaseCount); }
    uint64_t withheld() const { return read(held); }
private:
    void refund(uint64_t bytes) { __atomic_fetch_sub(&charged, sizeFor(bytes), __ATOMIC_RELEASE); }
    uint64_t key, charged, high, requestCount, placedCount, fallbackCount, releaseCount, held;
};
} // namespace phxvram

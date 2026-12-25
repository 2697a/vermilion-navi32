// SPDX-License-Identifier: MIT
// BoCreate placement decisions shared by the kext and the hardware-free tests.
#pragma once
#include "PhxNativeABI.h"

namespace phxvram {

enum class BoRoute { Invalid, System, Private, Bar };

// The two extra request bits are the normal RADV VM_ALWAYS_VALID and EXPLICIT_SYNC hints.
// No host-visible, special-purpose or mixed third domain can enter this path.
inline bool wsShape(uint64_t domains, uint64_t flags) {
    constexpr uint64_t required = PHXN_BO_WS_TEXTURE | PHXN_BO_PREFER_PRIVATE_VRAM | PHX_AMDGPU_GEM_CREATE_NO_CPU_ACCESS;
    constexpr uint64_t allowedHints = (1ull << 6) | (1ull << 7);
    constexpr uint64_t gpu = PHX_AMDGPU_GEM_DOMAIN_VRAM;
    return (domains == gpu || domains == (gpu | PHX_AMDGPU_GEM_DOMAIN_GTT)) && (flags & ~allowedHints) == required;
}

// The caller supplies the existing self-test, stop latch and process gate as admitted.
// A private preference can only narrow the legacy VRAM route. Neither flag grants access.
inline BoRoute routeBo(uint64_t domains, uint64_t flags, bool admitted, uint64_t size, uint64_t hiFree) {
    if ((flags & PHXN_BO_WS_TEXTURE) && !wsShape(domains, flags))
        return BoRoute::Invalid;
    const bool vram = domains & PHX_AMDGPU_GEM_DOMAIN_VRAM;
    const bool noCpu = flags & PHX_AMDGPU_GEM_CREATE_NO_CPU_ACCESS;
    const bool needsCpu = flags & PHX_AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
    const bool system = flags & PHXN_BO_FORCE_SYSTEM;
    if ((flags & PHXN_BO_PREFER_PRIVATE_VRAM) && (system || !vram || !noCpu || needsCpu))
        return BoRoute::Invalid;
    if (!vram || system || !admitted)
        return BoRoute::System;
    if (!noCpu)
        return BoRoute::Bar;
    return !needsCpu && size <= hiFree ? BoRoute::Private : BoRoute::System;
}

// Use the published BO's backing after all pool, clear and descriptor fallbacks.
inline uint32_t placementBits(uint64_t flags, uint32_t bits, uint64_t vram, bool visVram) {
    if (!(flags & (PHXN_BO_FORCE_SYSTEM | PHXN_BO_PREFER_PRIVATE_VRAM)))
        return bits;
    return bits | PHXN_PLACED_POLICY_ACK | (vram && !visVram ? PHXN_PLACED_PRIVATE_VRAM : 0u);
}

} // namespace phxvram

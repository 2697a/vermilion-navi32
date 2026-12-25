// SPDX-License-Identifier: MIT
// Link the real userspace marshaller to the actual kext decision helpers in a test-only dylib.
#include "ac_darwin_kext.h"
#include "PhxBoPlacement.h"
#include <cassert>
#include <cerrno>
#include <cstring>

static_assert(N48N_INFO_BO_POLICY == PHXN_INFO_BO_POLICY);
static_assert(N48N_BO_PREFER_PRIVATE_VRAM == PHXN_BO_PREFER_PRIVATE_VRAM);
static_assert(N48N_BO_FORCE_SYSTEM == PHXN_BO_FORCE_SYSTEM);
static_assert(N48N_PLACED_POLICY_ACK == PHXN_PLACED_POLICY_ACK);
static_assert(N48N_PLACED_PRIVATE_VRAM == PHXN_PLACED_PRIVATE_VRAM);
static_assert(N48N_GEM_NO_CPU_ACCESS == PHX_AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
static_assert(sizeof(n48n_info) == sizeof(phxn_info));
static_assert(offsetof(n48n_info, flags) == offsetof(phxn_info, flags));
static_assert(sizeof(n48n_gem_create_in) == sizeof(phxn_gem_create_in));
static_assert(offsetof(n48n_gem_create_in, domain_flags) == offsetof(phxn_gem_create_in, domain_flags));

extern "C" int acd_kext_open_iokit(acd_kext **) { return -ENODEV; }
extern "C" int acd_mock_open(acd_kext **) { return -ENODEV; }

enum Mode { Success = 0, NotAdmitted, NoSpace, FailedClear, Old };
static int dispatch(void *ctx, uint32_t selector, const uint64_t *, uint32_t, const void *in, size_t len,
                    uint64_t *out, uint32_t *nout, void *data, size_t *bytes)
{
    const int mode = *static_cast<int *>(ctx);
    if (selector == PHXN_SEL_QUERYINFO) {
        assert(data && *bytes == sizeof(phxn_info));
        phxn_info info = {};
        info.abi_version = PHXN_ABI_VERSION;
        if (mode != Old)
            info.flags = PHXN_INFO_BO_POLICY;
        std::memcpy(data, &info, sizeof(info));
        return 0;
    }
    assert(selector == PHXN_SEL_BOCREATE && *nout == 4 && len == sizeof(phxn_gem_create_in));
    phxn_gem_create_in req;
    std::memcpy(&req, in, sizeof(req));
    assert(req.domains == 6 && req.bo_size == (34u << 20));
    const auto flags = req.domain_flags;
    const auto expected = mode == Old ? 0u : PHXN_BO_PREFER_PRIVATE_VRAM;
    assert(flags == (expected | 0xc2u));
    const auto route = phxvram::routeBo(req.domains, flags, mode != NotAdmitted, req.bo_size,
                                       mode == NoSpace ? 0 : req.bo_size);
    const bool backed = route == phxvram::BoRoute::Private && mode != FailedClear;
    assert(backed == (mode == Success || mode == Old));
    out[0] = 17;
    out[1] = req.bo_size;
    out[2] = 4;
    const auto bits = PHXN_PLACED_HI_POOL | PHXN_PLACED_ZEROED;
    out[3] = phxvram::placementBits(flags, bits, backed ? 1 : 0, false);
    return 0;
}

// Test export only, deliberately absent from the RADV patch.
extern "C" __attribute__((visibility("default"))) int
test_allocate(int mode)
{
    assert(mode >= Success && mode <= Old);
    acd_kext_ops ops = {};
    ops.call = dispatch;
    acd_kext *k = acd_kext_create(&ops, &mode);
    assert(k);
    acd_bo_created got = {};
    const n48n_gem_create_in req = {34u << 20, 65536, 6, 0xc2};
    const int rc = acd_kext_bo_create(k, &req, &got);
    acd_kext_destroy(k);
    assert(rc == 0);
    return got.bits;
}

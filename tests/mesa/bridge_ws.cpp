// SPDX-License-Identifier: MIT
#include "ac_darwin_kext.h"
#include "PhxWsPrivate.h"
#include <cassert>
#include <cstring>

static_assert(N48N_INFO_WS_PRIVATE_POLICY == PHXN_INFO_WS_PRIVATE_POLICY);
static_assert(N48N_BO_WS_TEXTURE == PHXN_BO_WS_TEXTURE);
static_assert(phxvram::WsBudget::limit == (64ull << 20));

enum Mode { Accept, Unentitled, NoSpace, FailedClear, Old, Revoked, Disabled, Exhausted };
struct Event {
    Mode mode;
    uint64_t size, domains, flags;
    phxvram::WsBudget budget{};
};
static int request(void *p, uint32_t selector, const uint64_t *, uint32_t, const void *in, size_t length,
                   uint64_t *out, uint32_t *nout, void *data, size_t *bytes)
{
    auto &event=*static_cast<Event *>(p);
    if (selector == PHXN_SEL_QUERYINFO) {
        assert(data && *bytes == sizeof(phxn_info));
        phxn_info info{};
        info.abi_version=PHXN_ABI_VERSION;
        info.flags=PHXN_INFO_BO_POLICY | (event.mode==Old ? 0 : PHXN_INFO_WS_PRIVATE_POLICY);
        std::memcpy(data,&info,sizeof(info));
        return 0;
    }
    assert(selector==PHXN_SEL_BOCREATE && *nout==4 && length==sizeof(phxn_gem_create_in));
    phxn_gem_create_in req{};
    std::memcpy(&req,in,sizeof(req));
    assert(req.domains==event.domains && req.bo_size==event.size);
    const bool tagged=event.mode!=Old;
    assert(req.domain_flags==(event.flags | (tagged ? PHXN_BO_WS_TEXTURE|PHXN_BO_PREFER_PRIVATE_VRAM : 0)));
    assert(phxvram::wsShape(req.domains,req.domain_flags)==tagged);
    auto &b=event.budget;
    const bool admitted=tagged && phxvram::wsIdentity(event.mode!=Unentitled,true,true,88,1,42,42);
    const auto route=phxvram::routeBo(req.domains,req.domain_flags,admitted,req.bo_size,
                                      event.mode==NoSpace?0:req.bo_size);
    assert(route!=phxvram::BoRoute::Invalid);
    bool backed=false;
    if(admitted) {
        uint64_t ticket=b.reserve(route==phxvram::BoRoute::Private?42:0,req.bo_size);
        if(ticket) {
            if(event.mode==Revoked){b.configure(0);b.configure(42);}
            backed=event.mode!=FailedClear && b.commit(ticket);
            if(!backed) b.cancel(req.bo_size,event.mode!=FailedClear);
        }
    }
    assert(backed==(event.mode==Accept));
    const uint32_t bits=PHXN_PLACED_ZEROED | (backed?PHXN_PLACED_HI_POOL:PHXN_PLACED_CPU_MAPPABLE);
    out[0]=7;
    out[1]=req.bo_size;
    out[2]=4;
    out[3]=phxvram::placementBits(req.domain_flags,bits,backed?1:0,false);
    if(backed)b.retire(req.bo_size);
    return 0;
}

extern "C" __attribute__((visibility("default"))) int
test_ws(int mode,uint64_t size,uint64_t domains,uint64_t hints)
{
    assert(mode>=Accept && mode<=Exhausted);
    Event e{static_cast<Mode>(mode),size,domains,hints|PHX_AMDGPU_GEM_CREATE_NO_CPU_ACCESS};
    auto &b=e.budget;
    if(mode!=Disabled)b.configure(42);
    if(mode==Exhausted)assert(b.commit(b.reserve(42,b.limit)));
    acd_kext_ops ops{};
    ops.call=request;
    acd_kext *k=acd_kext_create(&ops,&e); assert(k);
    acd_bo_created got{};
    n48n_gem_create_in req={size,65536,domains,e.flags};
    int rc=acd_kext_bo_create(k,&req,&got);
    acd_kext_destroy(k);
    assert(rc==0 && got.domain==4 && got.size==size);
    if(mode==Exhausted)b.retire(b.limit);
    assert(b.used()==(mode==FailedClear?size:0));
    assert(b.withheld()==b.used());
    assert(b.peak()<=b.limit);
    return got.bits;
}

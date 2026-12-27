// SPDX-License-Identifier: MIT
#include "PhxWsPrivate.h"
#include <cstdio>
#include <thread>
#include <atomic>
using namespace phxvram;
static int checks, errors;
#define CHECK(x) do { ++checks; if (!(x)) { ++errors; std::printf("FAIL line %d: %s\n",__LINE__,#x); } } while (0)
int main() {
    constexpr uint64_t M=1ull<<20, policy=0x50000000ull, flags=policy|0xc2;
    CHECK(PHXN_INFO_WS_PRIVATE_POLICY==32);
    CHECK((PHXN_BO_WS_TEXTURE|PHXN_BO_PREFER_PRIVATE_VRAM)==policy);
    CHECK(wsShape(4,flags) && wsShape(6,flags) && wsShape(4,policy|2));
    for (uint64_t m=0;m<16;++m) CHECK(wsShape(m,flags)==(m==4 || m==6));
    for (int i=0;i<64;++i) CHECK(wsShape(6,flags^(1ull<<i))==(i==6 || i==7));
    CHECK(routeBo(6,flags,false,34*M,64*M)==BoRoute::System);
    CHECK(routeBo(6,flags,true,34*M,64*M)==BoRoute::Private);
    CHECK(routeBo(4,flags,true,34*M,33*M)==BoRoute::System);
    CHECK(routeBo(4,PHXN_BO_WS_TEXTURE,true,M,M)==BoRoute::Invalid);
    CHECK(placementBits(flags,3,0,false)==11 && placementBits(flags,6,1,false)==30);
    CHECK(wsIdentity(true,true,true,88,1,200,200));
    CHECK(!wsIdentity(false,true,true,88,1,200,200));
    CHECK(!wsIdentity(true,false,true,88,1,200,200));
    CHECK(!wsIdentity(true,true,false,88,1,200,200));
    CHECK(!wsIdentity(true,true,true,0,1,200,200));
    CHECK(!wsIdentity(true,true,true,88,2,200,200));
    CHECK(!wsIdentity(true,true,true,88,1,201,200));
    CHECK(!wsIdentity(true,true,true,88,1,0,0));
    WsBudget b{};
    CHECK(!b.pid() && !b.reserve(200,M));
    b.configure(200);
    CHECK(!b.reserve(201,M) && !b.reserve(200,0) && !b.reserve(200,1024*M+1));
    auto first=b.reserve(200,512*M);
    CHECK(first && b.commit(first));
    auto second=b.reserve(200,400*M);
    CHECK(second && b.commit(second));
    CHECK(b.used()==912*M && !b.reserve(200,112*M+1));
    auto third=b.reserve(200,112*M);
    CHECK(third && b.used()==1024*M && !b.reserve(200,4096));
    b.configure(0); b.configure(200);
    CHECK(!b.commit(third));
    b.cancel(112*M,true);
    CHECK(b.used()==912*M && b.peak()==1024*M);
    b.configure(0);
    CHECK(!b.reserve(200,4096));
    b.retire(512*M); b.retire(400*M);
    CHECK(!b.used() && b.placed()==2 && b.released()==2);
    b.configure(200);
    CHECK(b.reserve(200,4096) && b.used()==65536);
    b.cancel(4096,false);
    CHECK(b.used()==65536 && b.withheld()==65536 && !b.reserve(200,1024*M));
    // Simultaneous clients share the cap. Hold all successes until the final check.
    WsBudget c{}; c.configure(200);
    std::atomic<int> accepted{0};
    std::thread threads[16];
    for (auto &t: threads) t=std::thread([&] {
        for (int i=0;i<128;++i) {
            auto key=c.reserve(200,M);
            if (key && c.commit(key)) ++accepted;
        }
    });
    for (auto &t:threads) t.join();
    CHECK(accepted==1024 && c.used()==1024*M && c.peak()==1024*M && c.placed()==1024);
    for(int i=0;i<accepted;++i)c.retire(M);
    CHECK(c.used()==0 && c.released()==1024 && c.requests()==2048 && c.fallback()==1024);
    std::printf("ws_private_test: %d/%d passed\n",checks-errors,checks);
    return errors!=0;
}

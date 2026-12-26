// SPDX-License-Identifier: MIT
// faultdef_shift_test.cpp: host test verifying Navi 31 (GC 11.0.0) and Navi 32 (GC 11.0.3)
// register shift mapping in PhxFaultDef.h and PhxRecover.h against Linux gc_11_0_{0,3}_offset.h.
#include "PhxFaultDef.h"
#include "PhxRecover.h"

#include <cstdio>
#include <vector>

static int gPass = 0, gFail = 0;
static void check(const char *name, bool ok) {
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    (ok ? gPass : gFail)++;
}

struct ShiftGpu {
    uint32_t l2Shift, vmShift;
    uint32_t cntl = 0x2u, defLo = 0xA3FFu, defHi = 0u, status = 0x0094115Cu;
    uint32_t invAck = 0u;
    bool movedNow = false;
    std::vector<std::pair<bool, uint32_t>> accesses;

    uint32_t hwRd(uint32_t hwReg) {
        accesses.push_back({false, hwReg});
        if (hwReg == 0x2824u + l2Shift) return cntl;
        if (hwReg == 0x2828u + l2Shift) return status;
        if (hwReg == 0x282Bu + l2Shift) return defLo;
        if (hwReg == 0x282Cu + l2Shift) return defHi;
        if (hwReg == 0x292Eu + vmShift) return invAck;
        return 0xDEADBEEFu;
    }
    void hwWr(uint32_t hwReg, uint32_t v) {
        accesses.push_back({true, hwReg});
        if (hwReg == 0x2824u + l2Shift) {
            if (v & 1u) status = 0;
            cntl = v;
        } else if (hwReg == 0x282Bu + l2Shift) {
            defLo = v;
        } else if (hwReg == 0x282Cu + l2Shift) {
            defHi = v & 0xFu;
        } else if (hwReg == 0x291Cu + vmShift) {
            invAck = 1u;
        } else if (hwReg == 0x237Bu) {
            if (v == 0x90000093u) movedNow = true;
        }
    }
};

struct FdAdapter {
    ShiftGpu *g;
    uint32_t rd(uint32_t r) { return g->hwRd(phxfd::regAddr(r, g->l2Shift, g->vmShift)); }
    void wr(uint32_t r, uint32_t v) { g->hwWr(phxfd::regAddr(r, g->l2Shift, g->vmShift), v); }
    void delayUs(uint32_t) {}
};

struct RecAdapter {
    ShiftGpu *g;
    uint32_t rd(uint32_t r) { return g->hwRd(phxrec::regAddr(r, g->l2Shift)); }
    void wr(uint32_t r, uint32_t v) { g->hwWr(phxrec::regAddr(r, g->l2Shift), v); }
    void delayUs(uint32_t) {}
    bool moved() { return g->movedNow; }
};

int main() {
    // Navi 31 (GC 11.0.0: l2Shift = 0, vmShift = 0)
    check("N31 CNTL=0x2824", phxfd::regAddr(phxfd::kRegCntl, 0, 0) == 0x2824u);
    check("N31 STATUS=0x2828", phxfd::regAddr(phxfd::kRegStatus, 0, 0) == 0x2828u);
    check("N31 ADDR_LO/HI=0x2829/0x282A", phxfd::regAddr(phxfd::kRegAddrLo, 0, 0) == 0x2829u &&
                                          phxfd::regAddr(phxfd::kRegAddrHi, 0, 0) == 0x282Au);
    check("N31 DEF_LO/HI=0x282B/0x282C", phxfd::regAddr(phxfd::kRegDefLo, 0, 0) == 0x282Bu &&
                                         phxfd::regAddr(phxfd::kRegDefHi, 0, 0) == 0x282Cu);
    check("N31 INV_REQ/ACK=0x291C/0x292E", phxfd::regAddr(phxfd::kRegInvReq, 0, 0) == 0x291Cu &&
                                           phxfd::regAddr(phxfd::kRegInvAck, 0, 0) == 0x292Eu);
    check("N31 GRBM_STATUS=0x2004", phxfd::regAddr(phxfd::kRegGrbmStatus, 0, 0) == 0x2004u);
    check("N31 SQ_CMD=0x237B", phxrec::regAddr(phxrec::kRegSqCmd, 0) == 0x237Bu);

    // Navi 32 (GC 11.0.3: l2Shift = 0x04, vmShift = 0x10; Linux gc_11_0_3_offset.h + 0x1260)
    check("N32 CNTL=0x2828 (0x1260+0x15c8)", phxfd::regAddr(phxfd::kRegCntl, 4, 0x10) == 0x2828u);
    check("N32 STATUS=0x282C (0x1260+0x15cc)", phxfd::regAddr(phxfd::kRegStatus, 4, 0x10) == 0x282Cu);
    check("N32 ADDR_LO/HI=0x282D/0x282E", phxfd::regAddr(phxfd::kRegAddrLo, 4, 0x10) == 0x282Du &&
                                          phxfd::regAddr(phxfd::kRegAddrHi, 4, 0x10) == 0x282Eu);
    check("N32 DEF_LO/HI=0x282F/0x2830", phxfd::regAddr(phxfd::kRegDefLo, 4, 0x10) == 0x282Fu &&
                                         phxfd::regAddr(phxfd::kRegDefHi, 4, 0x10) == 0x2830u);
    check("N32 INV_REQ/ACK=0x292C/0x293E", phxfd::regAddr(phxfd::kRegInvReq, 4, 0x10) == 0x292Cu &&
                                           phxfd::regAddr(phxfd::kRegInvAck, 4, 0x10) == 0x293Eu);
    check("N32 GRBM_STATUS=0x2004 unshifted", phxfd::regAddr(phxfd::kRegGrbmStatus, 4, 0x10) == 0x2004u);
    check("N32 SQ_CMD=0x237B unshifted", phxrec::regAddr(phxrec::kRegSqCmd, 4) == 0x237Bu);
    check("N32 recover CNTL/STATUS=0x2828/0x282C", phxrec::regAddr(phxrec::kRegCntl, 4) == 0x2828u &&
                                                   phxrec::regAddr(phxrec::kRegStatus, 4) == 0x282Cu);

    // End-to-end enable -> kill -> clearStatus -> disable on simulated Navi 32 GPU
    ShiftGpu n32{};
    n32.l2Shift = 4;
    n32.vmShift = 0x10;
    FdAdapter fd{&n32};
    RecAdapter rec{&n32};
    uint32_t ackUs = 999;
    bool acked = false;
    int er = phxfd::enable(fd, 0x123456000ull, &ackUs, &acked);
    check("N32 enable ok + acked + CNTL=0x1FFE + DEF=0x123456",
          er == phxfd::kOk && acked && n32.cntl == 0x1FFEu && n32.defLo == 0x123456u && n32.defHi == 0u);
    uint32_t writes = 0;
    int kr = phxrec::kill(rec, 9, &writes);
    check("N32 kill VMID 9 via unshifted 0x237B succeeds in 1 write", kr == phxrec::kKillOk && writes == 1);
    uint32_t stAfter = phxrec::clearStatus(rec);
    check("N32 clearStatus clears shifted STATUS (0x282C) and preserves CNTL=0x1FFE",
          stAfter == 0 && n32.status == 0 && n32.cntl == 0x1FFEu);
    int dr = phxfd::disable(fd, &ackUs, &acked);
    check("N32 disable restores CNTL=0x2 and DEF=0xA3FF",
          dr == phxfd::kOk && acked && n32.cntl == 0x2u && n32.defLo == 0xA3FFu && n32.defHi == 0u);

    // Verify no unshifted Navi 31 fault/inv registers were ever touched on N32
    bool noBadRegs = true;
    for (const auto &a : n32.accesses) {
        if (a.second == 0x2824u || a.second == 0x291Cu || a.second == 0x292Eu)
            noBadRegs = false;
    }
    check("N32 never touches unshifted 0x2824 / 0x291C / 0x292E", noBadRegs);

    printf("RESULT: %d passed, %d failed\n", gPass, gFail);
    return gFail ? 1 : 0;
}

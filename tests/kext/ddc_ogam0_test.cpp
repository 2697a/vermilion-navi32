// SPDX-License-Identifier: MIT
// Host unit test for b182 DDC/CI (PhxDdc.h: auxI2cWrite / auxI2cRead / ddcXfer)
// and head-0 MPCC_OGAM0 gamma (PhxGamma.h: kRegs0).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <vector>

#include "../../src/vermilion-boot/PhxDdc.h"
#include "../../src/vermilion-boot/PhxGamma.h"

namespace {

struct AuxPacket {
    uint8_t action;
    uint32_t addr;
    std::vector<uint8_t> wdata;
    uint8_t reqLen;
    bool zeroLen;
};

struct MockAux {
    unsigned eng = 2;
    uint32_t b = phxddc::kAux0 + phxddc::kAuxStride * 2;
    std::unordered_map<uint32_t, uint32_t> regs;
    std::vector<uint8_t> txFifo;
    std::vector<uint8_t> rxFifo;
    size_t rxIdx = 0;
    std::vector<AuxPacket> log;
    std::vector<uint8_t> readStream;
    size_t readPos = 0;
    unsigned partialFirstWrite = 0;   // if non-zero, first I2C write returns partial M bytes
    unsigned deferOnce = 0;           // if non-zero, return I2C DEFER once then ACK
    uint32_t totalWrites = 0;

    MockAux() {
        regs[phxddc::padMaskReg(eng)] = phxddc::kAuxPadMode;   // already in AUX mode
        regs[b] = 1u;                                          // AUX_EN = 1
        regs[b + 2] = 0;                                       // ARB = idle
    }

    static uint32_t rd(void *c, uint32_t r) {
        auto *m = static_cast<MockAux *>(c);
        if (r == m->b + 6) {   // SW_DATA read
            uint8_t v = m->rxIdx < m->rxFifo.size() ? m->rxFifo[m->rxIdx++] : 0;
            return static_cast<uint32_t>(v) << 8;
        }
        auto it = m->regs.find(r);
        return it != m->regs.end() ? it->second : 0;
    }

    bool inTx = false;
    static void wr(void *c, uint32_t r, uint32_t v) {
        auto *m = static_cast<MockAux *>(c);
        m->totalWrites++;
        if (r == m->b + 2) {   // ARB
            if (v & (1u << 16)) m->regs[r] = (v & ~(3u << 2)) | (1u << 2);   // grant SW
            else m->regs[r] = 0;
            return;
        }
        if (r == m->b + 1 && !(v & 1u)) {   // SW_CONTROL length setup before TX
            m->inTx = true;
            m->txFifo.clear();
            m->regs[r] = v;
            return;
        }
        if (r == m->b + 6) {   // SW_DATA write
            if (!m->inTx) {
                if (v == 0x80000001u) m->rxIdx = 0;
                return;
            }
            m->txFifo.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
            return;
        }
        if (r == m->b + 1 && (v & 1u)) {   // SW_CONTROL GO
            m->inTx = false;
            m->regs[r] = v & ~1u;
            assert(m->txFifo.size() >= 3);
            AuxPacket p{};
            p.action = m->txFifo[0] & 0xF0u;
            p.addr = ((static_cast<uint32_t>(m->txFifo[0] & 0x0Fu)) << 16) |
                     (static_cast<uint32_t>(m->txFifo[1]) << 8) | m->txFifo[2];
            p.zeroLen = (m->txFifo.size() == 3);
            p.reqLen = p.zeroLen ? 0 : static_cast<uint8_t>(m->txFifo[3] + 1);
            if (!p.zeroLen && (p.action & 0x10u) == 0) {
                for (size_t i = 4; i < m->txFifo.size(); i++) p.wdata.push_back(m->txFifo[i]);
            }
            m->log.push_back(p);

            m->rxFifo.clear();
            m->rxIdx = 0;
            if (m->deferOnce) {
                m->deferOnce--;
                m->rxFifo.push_back(0x80u);   // I2C DEFER (nibble 8)
            } else if ((p.action & 0x10u) == 0) {   // write
                m->rxFifo.push_back(0x00u);   // ACK
                if (!p.zeroLen && m->partialFirstWrite && p.reqLen > m->partialFirstWrite) {
                    m->rxFifo.push_back(static_cast<uint8_t>(m->partialFirstWrite));
                    m->partialFirstWrite = 0;
                }
            } else {   // read
                m->rxFifo.push_back(0x00u);   // ACK
                if (!p.zeroLen) {
                    for (unsigned i = 0; i < p.reqLen && m->readPos < m->readStream.size(); i++)
                        m->rxFifo.push_back(m->readStream[m->readPos++]);
                }
            }
            m->regs[m->b + 4] = 1u | (static_cast<uint32_t>(m->rxFifo.size()) << 24);   // DONE | count
            return;
        }
        m->regs[r] = v;
    }

    static void delay(void *, uint32_t) {}
    phxddc::Io io() { return {this, rd, wr, delay}; }
};

void testDdcAllowList() {
    MockAux m;
    const uint8_t msg[5] = {0x51, 0x82, 0x01, 0x10, 0xAC};
    uint8_t rbuf[16] = {};
    unsigned got = 99;
    phxddc::Diag d{};
    assert(phxddc::ddcXfer(m.io(), 0x22, 0x42, msg, 5, nullptr, 0, false, &got, &d) == phxddc::kErrRefused);
    assert(phxddc::ddcXfer(m.io(), 0x22, 0x6E, msg, 5, nullptr, 0, false, &got, &d) == phxddc::kErrRefused);
    assert(phxddc::ddcXfer(m.io(), 0x22, 0x30, nullptr, 0, rbuf, 4, false, &got, &d) == phxddc::kErrRefused);
    assert(m.totalWrites == 0);   // zero register touches on refused address
    printf("PASS: testDdcAllowList\n");
}

void testDdcWriteAndPartialAndDefer() {
    MockAux m;
    m.deferOnce = 1;
    m.partialFirstWrite = 3;
    const uint8_t msg[8] = {0x51, 0x84, 0x03, 0x10, 0x00, 0x32, 0x00, 0xAA};
    phxddc::Diag d{};
    int rc = phxddc::ddcXfer(m.io(), 0x22, phxddc::kAddrDdcCi, msg, 8, nullptr, 0, false, nullptr, &d);
    assert(rc == phxddc::kOk);
    assert(d.retries == 1);
    // Packet 0: deferred 8B write; Packet 1: 8B write -> partial 3B accepted; Packet 2: remaining 5B write; Packet 3: STOP (0x00 len 0)
    assert(m.log.size() == 4);
    assert(m.log[0].action == 0x40 && m.log[0].addr == 0x37 && m.log[0].wdata.size() == 8);
    assert(m.log[1].action == 0x40 && m.log[1].wdata.size() == 8);
    assert(m.log[2].action == 0x40 && m.log[2].wdata.size() == 5 && memcmp(m.log[2].wdata.data(), msg + 3, 5) == 0);
    assert(m.log[3].action == 0x00 && m.log[3].addr == 0x37 && m.log[3].zeroLen);
    printf("PASS: testDdcWriteAndPartialAndDefer\n");
}

void testDdcciReplyParsing() {
    // 1) Standard 11-byte VCP brightness reply (value = 50 / 100) when caller passes replyCap = 12
    {
        MockAux m;
        m.readStream = {0x6E, 0x88, 0x02, 0x00, 0x10, 0x00, 0x00, 0x64, 0x00, 0x32, 0xCC, 0xFF};
        uint8_t out[12] = {};
        unsigned got = 0;
        phxddc::Diag d{};
        int rc = phxddc::ddcXfer(m.io(), 0x22, phxddc::kAddrDdcCi, nullptr, 0, out, 12, true, &got, &d);
        assert(rc == phxddc::kOk);
        assert(got == 11);
        assert(memcmp(out, m.readStream.data(), 11) == 0);
        // Packet 0: 2B header read (0x50), Packet 1: 9B body read (0x50), Packet 2: STOP (0x10 len 0)
        assert(m.log.size() == 3);
        assert(m.log[0].action == 0x50 && m.log[0].reqLen == 2);
        assert(m.log[1].action == 0x50 && m.log[1].reqLen == 9);
        assert(m.log[2].action == 0x10 && m.log[2].zeroLen);
    }
    // 2) DDC/CI Null Message (3 bytes: 0x6E 0x80 0xBE) when caller passes replyCap = 12
    {
        MockAux m;
        m.readStream = {0x6E, 0x80, 0xBE};
        uint8_t out[12] = {};
        unsigned got = 0;
        int rc = phxddc::ddcXfer(m.io(), 0x22, phxddc::kAddrDdcCi, nullptr, 0, out, 12, true, &got, nullptr);
        assert(rc == phxddc::kOk);
        assert(got == 3);
        assert(out[0] == 0x6E && out[1] == 0x80 && out[2] == 0xBE);
    }
    // 3) Multi-chunk capabilities reply (35 bytes: 0x6E, 0xA0 = 0x80 | 32, 32 payload bytes, 1 checksum)
    {
        MockAux m;
        m.readStream.push_back(0x6E);
        m.readStream.push_back(0xA0);   // 32 payload bytes -> total 35
        for (int i = 0; i < 33; i++) m.readStream.push_back(static_cast<uint8_t>(i + 1));
        uint8_t out[64] = {};
        unsigned got = 0;
        int rc = phxddc::ddcXfer(m.io(), 0x22, phxddc::kAddrDdcCi, nullptr, 0, out, 64, true, &got, nullptr);
        assert(rc == phxddc::kOk);
        assert(got == 35);
        assert(memcmp(out, m.readStream.data(), 35) == 0);
        // 2 + 16 + 16 + 1 + STOP = 5 packets
        assert(m.log.size() == 5);
        assert(m.log[4].action == 0x10 && m.log[4].zeroLen);
    }
    printf("PASS: testDdcciReplyParsing\n");
}

void testOgam0RegistersAndPingPong() {
    struct MockOgam {
        std::unordered_map<uint32_t, uint32_t> regs;
        uint32_t wrCount = 0;
        bool badReg = false;
        static uint32_t rd(void *c, uint32_t r) {
            auto *m = static_cast<MockOgam *>(c);
            if (r == phxgamma::kRegs0.memPwr) return m->regs[r] & ~0x300u;   // power state = 0 (powered on)
            return m->regs[r];
        }
        static void wr(void *c, uint32_t r, uint32_t v) {
            auto *m = static_cast<MockOgam *>(c);
            m->wrCount++;
            if (!phxgamma::writable(r, phxgamma::kRegs0)) m->badReg = true;
            if (r == phxgamma::kRegs0.control) {
                // Simulate immediate latch so MODE_CURRENT / SELECT_CURRENT reflect written value
                uint32_t mode = v & 3u, sel = (v >> 2) & 1u;
                v = mode | (sel << 2) | (mode << 7) | (sel << 9);
            }
            m->regs[r] = v;
        }
        static void delay(void *, uint32_t) {}
    } hw;

    phxgamma::Io io{&hw, MockOgam::rd, MockOgam::wr, MockOgam::delay, nullptr};
    phxgamma::Stats st{};
    phxgamma::Pwl pwl{};
    phxgamma::Image img{};
    const char *why = nullptr;

    // 1) Bypass when already bypassed -> kSame, ZERO writes
    int r = phxgamma::apply(io, phxgamma::kRegs0, st, nullptr, img, &why);
    assert(r == phxgamma::kSame);
    assert(hw.wrCount == 0);

    // 2) Warm Night Shift table -> writes Bank A on MPCC_OGAM0 ONLY
    uint16_t warm[3][phxgamma::kN];
    const uint32_t sc[3] = {256, 205, 154};
    for (unsigned c = 0; c < 3; c++)
        for (unsigned i = 0; i < phxgamma::kN; i++)
            warm[c][i] = static_cast<uint16_t>(i * 257u * sc[c] / 256u);
    assert(!phxgamma::isIdentity(warm));
    phxgamma::build(warm, pwl);
    r = phxgamma::apply(io, phxgamma::kRegs0, st, &pwl, img, &why);
    assert(r == phxgamma::kApplied);
    assert(!hw.badReg);
    assert(st.lastBank == 0);
    assert((hw.regs[phxgamma::kRegs0.control] & 0x7u) == 0x2u);
    // Ensure zero writes to MPCC_OGAM1
    assert(hw.regs.find(phxgamma::kRegs1.control) == hw.regs.end());
    assert(hw.regs.find(phxgamma::kRegs1.memPwr) == hw.regs.end());

    // 3) Second apply -> ping-pongs to Bank B
    r = phxgamma::apply(io, phxgamma::kRegs0, st, &pwl, img, &why);
    assert(r == phxgamma::kApplied);
    assert(st.lastBank == 1);
    assert((hw.regs[phxgamma::kRegs0.control] & 0x7u) == 0x6u);

    // 4) Bypass -> writes 0 to MPCC_OGAM0_CONTROL
    r = phxgamma::apply(io, phxgamma::kRegs0, st, nullptr, img, &why);
    assert(r == phxgamma::kBypass);
    assert((hw.regs[phxgamma::kRegs0.control] & 0x3u) == 0u);
    assert(!hw.badReg);
    printf("PASS: testOgam0RegistersAndPingPong (writes=%u)\n", hw.wrCount);
}

}  // namespace

int main() {
    testDdcAllowList();
    testDdcWriteAndPartialAndDefer();
    testDdcciReplyParsing();
    testOgam0RegistersAndPingPong();
    printf("ALL DDC/CI + OGAM0 TESTS PASSED\n");
    return 0;
}

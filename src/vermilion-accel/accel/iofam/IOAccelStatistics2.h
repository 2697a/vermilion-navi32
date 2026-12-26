// SPDX-License-Identifier: MIT
// IOAccelStatistics2: reconstructed from IOAcceleratorFamily2 (macOS 26.7.x, x86_64); Apple ships no header.
//
//   - size 0x68: IOGraphicsAccelerator2::newStatistics() is `operator new(0x68)` + `IOAccelStatistics2()`;
//   - IOGraphicsAccelerator2::start stores newStatistics() at +0x388 and calls its init(this) (vtable +0x118), which
//     publishes PerformanceStatistics (reset=true), PerformanceStatisticsAccum (reset=false), etc.;
//   - serialize_performance_stats builds an OSDictionary, calls writePerformanceStats (+0x120) then
//     writeInternalStats (+0x128), serializes it and releases it.
#pragma once
#include <libkern/c++/OSObject.h>
#include <IOKit/IOReportTypes.h>

class OSDictionary;
class IOGraphicsAccelerator2;

enum { kIOAccelStatistics2Size = 0x68 };
class IOAccelStatistics2 : public OSObject {
    OSDeclareDefaultStructors(IOAccelStatistics2);
public:
    virtual bool init(IOGraphicsAccelerator2 *);
    virtual void writePerformanceStats(OSDictionary *, bool);
    virtual void writeInternalStats(OSDictionary *, bool);
    virtual int setupIOReporters();
    virtual int setupChannels();
    virtual int configureReport(IOReportChannelList *, unsigned int, void *, void *);
    virtual int updateReport(IOReportChannelList *, unsigned int, void *, void *);
    virtual void _RESERVEDIOAccelStatistics0();
    virtual void _RESERVEDIOAccelStatistics1();
    virtual void _RESERVEDIOAccelStatistics2();
    virtual void _RESERVEDIOAccelStatistics3();
    virtual void _RESERVEDIOAccelStatistics4();
    virtual void _RESERVEDIOAccelStatistics5();
private:
    uint8_t _opaque[kIOAccelStatistics2Size - sizeof(OSObject)];
};
static_assert(sizeof(IOAccelStatistics2) == kIOAccelStatistics2Size, "IOAccelStatistics2 must be 0x68 bytes");

// SPDX-License-Identifier: MIT
#include "LpssI2C.hpp"
#if defined(KERNEL) && FLMH_INPUT_ALLOW_START
#include <IOKit/IOLib.h>
#endif

namespace flmh {
namespace {
enum : unsigned {
    Control=0, Target=4, Data=0x10, High=0x1c, Low=0x20, Mask=0x30,
    Raw=0x34, Clear=0x40, ClearAbort=0x54, ClearStop=0x60, Enable=0x6c,
    Status=0x70, Hold=0x7c, Source=0x80, Enabled=0x9c, LpssReset=0x204,
    Read=0x100, Stop=0x200, Restart=0x400, Aborted=1<<6, Stopped=1<<9
};
}

void LpssI2C::powerDelay() {
#if defined(KERNEL) && FLMH_INPUT_ALLOW_START
    IOSleep(60);
#else
    for (unsigned i=0;i<40;++i) settle();
#endif
}

bool LpssI2C::enable(bool on) {
    put(Enable, on);
    for (unsigned i=0; i<1000; ++i) {
        if ((get(Enabled)&1) == unsigned(on)) return true;
        io.waitMicrosecond(io.context);
    }
    return false;
}

bool LpssI2C::quiet() {
    ready=false;
    return get(LpssReset)!=~0u && enable(false);
}

bool LpssI2C::configure() {
    ready = false;
    // MeteorLake::controller already released the functional resets.
    const auto reset=get(LpssReset);
    if (reset==~0u) return false;
    if ((reset&3)!=3) {
        put(LpssReset,reset|3);
        get(LpssReset);
        for (unsigned i=0;i<10;++i) io.waitMicrosecond(io.context);
        if ((get(LpssReset)&3)!=3) return false;
    }
    if (!enable(false)) return false;
    // COMP_PARAM_1 RX_BUFFER_DEPTH is depth minus one. A hidden
    // parameter register reads zero. TFNF independently limits TX.
    const unsigned params=get(0xf4);
    const unsigned depth=1+((params>>8)&255);
    window=(depth<2 || params==~0u) ? 2 : depth>8 ? 8 : depth;
    put(Mask, 0);
    get(Clear);
    put(Control, 0x65); // master, Fast, restart, slave disabled
    put(Target, 0x5d);
    put(High, 100);
    put(Low, 200);
    put(Hold, 0x10006);
    ready = enable(true);
    return ready;
}

Result LpssI2C::recover(Result cause) {
    const auto reset=get(LpssReset);
    ready=false;
    if (reset==~0u) return cause;
    put(LpssReset,reset&~3u);
    get(LpssReset);
    io.waitMicrosecond(io.context);
    configure(); // Never replay a partially issued command.
    return cause;
}

Result LpssI2C::transfer(const uint8_t *tx, size_t n, uint8_t *rx, size_t m) {
    return result=transact(tx,n,rx,m);
}

Result LpssI2C::transact(const uint8_t *tx,size_t n,uint8_t *rx,size_t m) {
    if (!ready) return Result::offline;
    if ((!n && !m) || (n && !tx) || (m && !rx) || n>32 || m>665)
        return Result::invalid;
    size_t sent=0, received=0;
    bool stopped=false;
    // Clear only at the idle transaction boundary. Never clear a live abort
    // before capturing its source, or discard STOP while draining RX.
    for (unsigned i=0;get(Status)&1;++i) {
        if (i>=30000) return recover(Result::timeout);
        io.waitMicrosecond(io.context);
    }
    get(Clear);
    get(ClearStop);
    get(ClearAbort);
    const unsigned budget=m==665 ? 100000 : 30000;
    for (unsigned tick=0; tick<budget; ++tick) {
        const auto raw=get(Raw);
        // An inaccessible BAR reads all ones. It is neither a NACK nor
        // permission to clear interrupts or reset a powered-down controller.
        if (raw==~0u) {
            ready=false;
            return Result::offline;
        }
        if (raw & Aborted) {
            const auto why=get(Source);
            source=why; // IC_CLR_TX_ABRT destroys the evidence
            get(ClearAbort);
            return recover((why & (1<<12)) ? Result::arbitration :
                           (why & 0xf) ? Result::nack : Result::abort);
        }
        if (raw & Stopped) {
            get(ClearStop);
            stopped=true;
            if (sent!=n+m) return recover(Result::abort);
        }
        auto status=get(Status);
        while (status & 8) {
            if (received>=m || sent<=n+received) return recover(Result::abort);
            rx[received++]=uint8_t(get(Data));
            status=get(Status);
        }
        if (stopped && received==m && (status&4) && !(status&1))
            return Result::ok;
        // Reserve one RX slot per issued read, including bytes still on the bus.
        while (sent<n+m && (status&2) && sent<n+received+window) {
            unsigned cmd=sent<n ? tx[sent] : Read;
            if (sent==n && n) cmd|=Restart;
            if (++sent==n+m) cmd|=Stop;
            put(Data, cmd);
            status=get(Status);
        }
        io.waitMicrosecond(io.context);
    }
    return recover(Result::timeout);
}
}

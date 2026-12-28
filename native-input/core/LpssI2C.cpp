// SPDX-License-Identifier: MIT
#include "LpssI2C.hpp"

namespace flmh {
namespace {
enum : unsigned {
    Control=0, Target=4, Data=0x10, High=0x1c, Low=0x20, Mask=0x30,
    Raw=0x34, Clear=0x40, ClearAbort=0x54, ClearStop=0x60, Enable=0x6c,
    Status=0x70, Hold=0x7c, Source=0x80, Enabled=0x9c, LpssReset=0x204,
    Read=0x100, Stop=0x200, Restart=0x400, Aborted=1<<6, Stopped=1<<9
};
}

bool LpssI2C::enable(bool on) {
    put(Enable, on);
    for (unsigned i=0; i<1000; ++i) {
        if ((get(Enabled)&1) == unsigned(on)) return true;
        io.waitMicrosecond(io.context);
    }
    return false;
}

bool LpssI2C::configure() {
    ready = false;
    // LPSS functional and APB resets, preserve the separate DMA reset.
    const auto reset = get(LpssReset);
    put(LpssReset, reset & ~3u);
    get(LpssReset);
    io.waitMicrosecond(io.context);
    put(LpssReset, reset | 3);
    get(LpssReset);
    for (unsigned i=0;i<10;++i) io.waitMicrosecond(io.context);
    if ((get(LpssReset)&3)!=3 || !enable(false)) return false;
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
    // One outstanding read also works on shallow RX FIFOs.
    const unsigned budget=m==665 ? 100000 : 30000;
    for (unsigned tick=0; tick<budget; ++tick) {
        const auto raw=get(Raw);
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
        const auto status=get(Status);
        // Never enqueue the first command while IC_STATUS.ACTIVITY is set.
        // Repeated starts in this transfer must still be allowed.
        if (!sent && (status&1)) {
            io.waitMicrosecond(io.context);
            continue;
        }
        if (status & 8) {
            if (received>=m || sent<=n+received) return recover(Result::abort);
            rx[received++]=uint8_t(get(Data));
        }
        if (stopped && received==m && (status&4) && !(status&1))
            return Result::ok;
        if (sent<n+m && (status&2) && sent<=n+received) {
            unsigned cmd=sent<n ? tx[sent] : Read;
            if (sent==n && n) cmd|=Restart;
            if (++sent==n+m) cmd|=Stop;
            put(Data, cmd);
        }
        io.waitMicrosecond(io.context);
    }
    return recover(Result::timeout);
}
}

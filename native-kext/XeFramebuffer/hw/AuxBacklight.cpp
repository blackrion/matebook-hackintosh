// SPDX-License-Identifier: MIT
#include "AuxBacklight.hpp"

namespace xe {
// Display 14: intelxe-mtl/kernel/IntelXeFB/{IntelXeDisplayPlan.h,
// IntelXeFB.cpp (AUX_SYNC, aux transfer), IntelXeBacklight.h, IntelXeLink.cpp}.
namespace {
constexpr uint32_t ctl = 0x64010, busy = 1u << 31, done = 1u << 30, timeout = 1u << 28, receive = 1u << 25,
                   power = 1u << 19, clear = done | timeout | receive;
// Keep the AUX request asserted across a MOT chain or a multi-step operation.
// Nested transfers borrow the outer request. Never power off a stuck engine.
struct Power {
    XeMMIO io;
    uint32_t initial;
    explicit Power(XeMMIO mmio) : io(mmio), initial(io.read(ctl)) {
        if (!(initial & (busy | power))) {
            io.write(ctl, initial | power);
            io.delayUS(1200);
        }
    }
    ~Power() {
        if (!(initial & (busy | power)) && !(io.read(ctl) & busy)) io.write(ctl, initial);
    }
};
bool validLanes(unsigned n) { return n == 1 || n == 2 || n == 4; }
bool locked(const uint8_t *s, unsigned n, bool eq) {
    if (eq && !(s[2] & 1)) return false;
    unsigned mask = eq ? 7 : 1;
    for (unsigned i = 0; i < n; ++i)
        if (((s[i / 2] >> (4 * (i % 2))) & mask) != mask) return false;
    return true;
}
} // namespace

AuxBacklight::Result AuxBacklight::transfer(unsigned op, uint32_t addr, const uint8_t *src, uint8_t *dst,
                                            unsigned n) {
    bool stop = op == 1 && !n;
    if (!stop && (!n || n > 16 || addr > 0x100000 - n || ((op & 1) ? !dst : !src))) return Invalid;
    uint8_t tx[20] = {uint8_t((op << 4) | (addr >> 16)), uint8_t(addr >> 8), uint8_t(addr), uint8_t(stop ? 0 : n - 1)};
    if (src)
        for (unsigned i = 0; i < n; ++i)
            tx[4 + i] = src[i];
    unsigned len = stop ? 3 : src ? n + 4 : 4;
    Power request(io);
    if (request.initial & busy) return Busy;
    Result result = Deferred;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        if (attempt) io.delayUS(400);
        for (unsigned i = 0; i < len; i += 4) {
            uint32_t word = 0;
            for (unsigned j = 0; j < 4; ++j)
                word = (word << 8) | tx[i + j];
            io.write(ctl + 4 + i, word);
        }
        io.write(ctl, busy | clear | (3u << 26) | (len << 20) | power | (17u << 5) | 31);
        uint32_t status = 0;
        for (unsigned i = 0; i < 1000; ++i) {
            status = io.read(ctl);
            if (!(status & busy)) break;
            io.delayUS(10);
        }
        if (status & busy) return Timeout; // never re-arm or power off a busy channel
        io.write(ctl, status | clear);
        if (status & timeout) {
            result = Timeout;
            break;
        }
        unsigned count = (status >> 20) & 31;
        result = Protocol;
        if (!(status & done) || (status & receive) || !count || count > 20) break;
        uint8_t rx[20];
        for (unsigned i = 0; i < count; i += 4) {
            uint32_t v = io.read(ctl + 4 + i);
            for (unsigned j = 0; j < 4; ++j)
                rx[i + j] = uint8_t(v >> (24 - 8 * j));
        }
        unsigned reply = rx[0] >> 4;
        if (reply == 2 || (op < 8 && reply == 8)) {
            result = Deferred;
            continue;
        }
        if (reply == 1 || (op < 8 && reply == 4)) {
            result = Nack;
            break;
        }
        if (reply || count != (dst ? n + 1 : 1)) break;
        if (dst)
            for (unsigned j = 0; j < n; ++j)
                dst[j] = rx[1 + j];
        result = Ok;
        break;
    }
    return result;
}
AuxBacklight::Result AuxBacklight::read(uint32_t a, uint8_t *p, unsigned n) {
    return transfer(9, a, nullptr, p, n);
}
AuxBacklight::Result AuxBacklight::write(uint32_t a, const uint8_t *p, unsigned n) {
    return transfer(8, a, p, nullptr, n);
}
AuxBacklight::Result AuxBacklight::edid(uint8_t *p, unsigned block) {
    if (!p || block > 1) return Invalid;
    Power session(io);
    if (session.initial & busy) return Busy;
    uint8_t offset = uint8_t(block * 128);
    Result r = transfer(4, 0x50, &offset, nullptr, 1);
    for (unsigned i = 0; i < 128 && r == Ok; i += 16)
        r = transfer(5, 0x50, nullptr, p + i, 16);
    // IntelXeFB.cpp readEdidInto: always finish MOT with an address-only STOP.
    Result end = transfer(1, 0x50, nullptr, nullptr, 0);
    return r == Ok ? end : r;
}
AuxBacklight::Result AuxBacklight::brightness(int percent, unsigned ms) {
    if (ms > 1000) return Invalid;
    unsigned value=percent<0 ? 0 : percent>100 ? 100 : unsigned(percent);
    Result r=adjust(value,true,100,ms);
    if (r==Ok) saved=int(value);
    return r;
}
AuxBacklight::Result AuxBacklight::slider(unsigned &index, bool set) {
    if (set && index>1024) return Invalid;
    return adjust(index,set,1024,0);
}
AuxBacklight::Result AuxBacklight::adjust(unsigned &value, bool set, unsigned scale, unsigned ms) {
    Power session(io);
    if (session.initial & busy) return Busy;
    // EDO142 Intel HDR: nits are little endian. Read two bytes, write
    // four (zero transition time). VESA wide brightness is big endian.
    uint8_t cap[4]{}, mode=0, data[2]{};
    Result r=read(0x340,cap,4);
    // Never switch control protocols on a transient AUX failure. In
    // particular, an HDR mode/level NACK must not write VESA registers.
    if (r!=Ok) return r;
    bool intel=cap[0] && cap[0]!=255 && (cap[1]&16) && (cap[2]&1);
    if (intel && ((r=read(0x344,&mode,1))!=Ok || (r=read(0x354,data,2))!=Ok)) return r;
    unsigned size=2, maximum=400, raw=data[0]+256u*data[1];
    if (intel) {
        if ((mode&16) && raw>maximum) maximum=raw;
    } else {
        if ((r=read(0x700,cap,3))!=Ok) return r;
        if (cap[0]>5 || !(cap[1]&1) || !(cap[2]&2)) return Invalid;
        if ((r=read(0x721,&mode,1))!=Ok) return r;
        size=(cap[2]&4)?2:1;
        uint8_t bits=8;
        if (size==2 && (r=read(0x724,&bits,1))!=Ok) return r;
        bits&=31;
        if (!bits || bits>16) return Invalid;
        maximum=(1u<<bits)-1;
        if ((r=read(0x722,data,size))!=Ok) return r;
        raw=size==2 ? 256u*data[0]+data[1] : data[0];
    }
    const unsigned levelReg=intel?0x354:0x722, modeReg=intel?0x344:0x721;
    const uint8_t nextMode=intel ? mode|16 : (mode&~3)|2;
    const bool active=mode==nextMode;
    if (active && raw>maximum) return Protocol;
    // An inactive AUX register is not a measurement of the PWM output.
    // Match the board reference's full-scale initial slider in that case.
    unsigned old=active && raw ? raw : maximum;
    if (!set) {
        value=(old*scale+maximum/2)/maximum;
        return Ok;
    }
    unsigned target=(value*maximum+scale/2)/scale;
    if (scale==1024 && !target) target=1; // DPMS owns blanking.
    if (active && target==raw) return Ok;
    if (scale==100 && raw<=maximum) old=raw;
    unsigned delta=target>old ? target-old : old-target;
    unsigned steps=scale==100 ? ms : delta<5 ? delta : 5;
    if (!steps) steps=1; // also enable the mode when starting at full scale
    auto level=[&](unsigned n) {
        uint8_t lo=uint8_t(n), hi=uint8_t(n>>8);
        uint8_t bytes[]={intel || size==1 ? lo : hi,intel ? hi : lo,0,0};
        return write(levelReg,bytes,intel ? 4 : size);
    };
    for (unsigned i=1;i<=steps;++i) {
        if (ms || i>1) io.delayUS(1000);
        unsigned n=(old*(steps-i)+target*i+steps/2)/steps;
        r=level(n);
        if (r==Ok && i==1 && !active) {
            // Stage a lit level before enabling AUX. Leave panel power alone.
            uint8_t check=0;
            r=write(modeReg,&nextMode,1);
            if (r==Ok) r=read(modeReg,&check,1);
            if (r==Ok && check!=nextMode) r=Protocol;
        }
        if (r==Ok) r=read(levelReg,data,size);
        if (r==Ok) {
            unsigned check=intel ? data[0]+256u*data[1] : size==2 ? 256u*data[0]+data[1] : data[0];
            if (check!=n) r=Protocol;
        }
        if (r!=Ok) {
            // A timeout can occur after acceptance. Restore ownership before
            // restoring an inactive (possibly zero) register.
            if (!active && write(modeReg,&mode,1)!=Ok) return Protocol;
            if (level(raw)!=Ok) return Protocol;
            return r;
        }
    }
    return Ok;
}

AuxBacklight::Result AuxBacklight::resume() { return saved < 0 ? Invalid : brightness(saved, 0); }
AuxBacklight::Result AuxBacklight::check(unsigned n) {
    if (!validLanes(n)) return Invalid;
    uint8_t s[3];
    Result r = read(0x202, s, 3);
    return r != Ok ? r : locked(s, n, true) ? Ok : Training;
}
AuxBacklight::Result AuxBacklight::retrain(unsigned n, Source source, void *ctx) {
    if (!validLanes(n) || !source) return Invalid;
    Power session(io);
    if (session.initial & busy) return Busy;
    uint8_t caps[15], data[5] = {}, s[6];
    Result r = read(0, caps, 15);
    if (r != Ok) return r;
    unsigned interval = caps[14] & 127;
    if (interval > 4 || (caps[2] & 31) < n) return Invalid;
    auto train = [&](bool eq) -> Result {
        unsigned pattern = !eq ? 1 : (caps[3] & 128) ? 7 : (caps[2] & 64) ? 3 : 2;
        data[0] = uint8_t(pattern | (pattern == 7 ? 0 : 32));
        for (unsigned attempt = 0; attempt < 5; ++attempt) {
            if (!source(ctx, pattern, data + 1, n)) return Training;
            Result status = attempt ? write(0x103, data + 1, n) : write(0x102, data, n + 1);
            if (status != Ok) return status;
            io.delayUS(interval && (eq || caps[0] < 0x14) ? interval * 4000 : eq ? 400 : 100);
            if ((status = read(0x202, s, 6)) != Ok) return status;
            if (locked(s, n, eq)) return Ok;
            if (eq && !locked(s, n, false)) return Training;
            for (unsigned i = 0; i < n; ++i) {
                unsigned request = s[4 + i / 2] >> (4 * (i % 2)), pre = (request >> 2) & 3,
                         swing = request & 3;
                if (swing > 3 - pre) swing = 3 - pre;
                data[i + 1] = uint8_t(swing | (pre << 3) | (swing == 3 ? 4 : 0) | (pre == 3 ? 32 : 0));
            }
        }
        return Training;
    };
    r = train(false);
    if (r == Ok) r = train(true);
    uint8_t off = 0;
    Result stop = write(0x102, &off, 1);
    bool normal = source(ctx, 0, data + 1, n);
    if (r != Ok) return r;
    if (stop != Ok) return stop;
    return normal ? check(n) : Training;
}
} // namespace xe

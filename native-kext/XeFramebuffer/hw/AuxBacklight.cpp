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
    Power session(io);
    if (session.initial & busy) return Busy;
    uint8_t cap[3], control[2], bits = 8, level[2];
    Result r = read(0x700, cap, 3);
    if (r != Ok) return r;
    if (cap[0] > 5 || !(cap[1] & 1) || !(cap[2] & 2)) return Invalid;
    unsigned size = (cap[2] & 4) ? 2 : 1;
    if (size == 2 && (r = read(0x724, &bits, 1)) != Ok) return r;
    bits &= 31;
    if (!bits || bits > 16) return Invalid;
    if ((r = read(0x720, control, 2)) != Ok || (r = read(0x722, level, size)) != Ok) return r;
    unsigned maximum = (1u << bits) - 1, start = size == 2 ? 256u * level[0] + level[1] : level[0];
    if (start > maximum) return Invalid;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    unsigned target = (maximum * unsigned(percent) + 50) / 100;
    if ((control[1] & 3) != 2) {
        uint8_t mode = (control[1] & ~3) | 2;
        if ((r = write(0x721, &mode, 1)) != Ok) return r;
    }
    unsigned steps = ms ? ms : 1;
    for (unsigned i = 1; i <= steps; ++i) {
        if (ms) io.delayUS(1000);
        unsigned value = (start * (steps - i) + target * i + steps / 2) / steps;
        uint8_t data[] = {uint8_t(value >> 8), uint8_t(value)};
        if ((r = write(0x722, data + 2 - size, size)) != Ok) return r;
    }
    saved = percent;
    return Ok;
}
AuxBacklight::Result AuxBacklight::slider(unsigned &index, bool set) {
    if (set && index>1024) return Invalid;
    Power session(io);
    if (session.initial & busy) return Busy;
    uint8_t cap[3], mode, bits=8, data[2];
    Result r=read(0x700,cap,3);
    if (r!=Ok) return r;
    if (cap[0]>5 || !(cap[1]&1) || !(cap[2]&2)) return Invalid;
    if ((r=read(0x721,&mode,1))!=Ok) return r;
    if ((mode&3)!=2) return Invalid;
    unsigned size=(cap[2]&4)?2:1;
    if (size==2 && (r=read(0x724,&bits,1))!=Ok) return r;
    bits&=31;
    if (!bits || bits>16) return Invalid;
    unsigned max=(1u<<bits)-1;
    if ((r=read(0x722,data,size))!=Ok) return r;
    unsigned old=size==2 ? 256u*data[0]+data[1] : data[0];
    if (old>max) return Protocol;
    if (!set) {
        index=(old*1024+max/2)/max;
        return Ok;
    }
    unsigned target=(index*max+512)/1024;
    // Logical zero is the minimum lit step. DPMS owns panel blanking.
    if (!target) target=1;
    if (target==old) return Ok;
    const unsigned delta=target>old ? target-old : old-target;
    const unsigned steps=delta<5 ? delta : 5;
    for (unsigned i=1;i<=steps;++i) {
        unsigned next=(old*(steps-i)+target*i+steps/2)/steps;
        uint8_t level[]={uint8_t(next>>8),uint8_t(next)}, check[2];
        r=write(0x722,level+2-size,size);
        if (r==Ok) r=read(0x722,check,size);
        if (r!=Ok || __builtin_memcmp(check,level+2-size,size)) {
            // A timeout can occur after the sink accepted the write.
            if (old) write(0x722,data,size);
            return r==Ok ? Protocol : r;
        }
        if (i<steps) io.delayUS(1000);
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

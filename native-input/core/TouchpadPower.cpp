// SPDX-License-Identifier: MIT
#include "TouchpadPower.hpp"

namespace flmh {
bool TouchpadPower::fault() {
    gpio.quiet();
    hid.quiet();
    mt.release();
    phase=State::fault;
    return false;
}

bool TouchpadPower::setPowerState(bool on,uint64_t nowUs) {
    if (!on) {
        if (phase==State::off) return true;
        gpio.quiet();
        // There may be no further timer tick before D3. Retry only the
        // uncommitted part of the break / OutOfRange pair.
        bool released=mt.release();
        if (!released) released=mt.release();
        bool slept=phase==State::fault || hid.sleep();
        bool disabled=hid.quiet();
        phase=released && slept && disabled ? State::off : State::fault;
        return phase==State::off;
    }
    if (phase==State::streaming || phase==State::resetting) return true;
    if (!mt.release() || !gpio.prepare()) {
        phase=State::fault;
        return false;
    }
    if (!hid.wake()) return fault();
    phase=State::resetting;
    resetStart=windowStart=nowUs;
    claims=0;
    return gpio.arm() || fault();
}

bool TouchpadPower::timer(uint64_t nowUs) {
    if (phase==State::resetting && nowUs-resetStart>=5000000) {
        hid.resetTimedOut();
        return fault();
    }
    if (phase==State::streaming && !mt.expire(nowUs)) return fault();
    return phase!=State::fault;
}

bool TouchpadPower::interrupt(unsigned irq,uint64_t nowUs) {
    if ((phase!=State::resetting && phase!=State::streaming) ||
        !timer(nowUs) || !gpio.pending(irq)) return false;
    // Count our latched glitches too, never charge another pin on the shared IRQ.
    if (nowUs-windowStart>=10000) {
        windowStart=nowUs;
        claims=0;
    }
    if (++claims>16) return fault();
    if (!gpio.claim(irq)) return false;
    ++claimed;
    if (!hid.interrupt()) {
        if (hid.state()==HidOverI2C::State::fault || !mt.release()) return fault();
        if (!gpio.arm()) return fault();
        return false;
    }
    if (phase==State::resetting) phase=State::streaming;
    else if (!mt.update(hid.last(),nowUs)) return fault();
    return gpio.arm() || fault();
}
}

// SPDX-License-Identifier: MIT
#include "HidOverI2C.hpp"

namespace flmh {
namespace {
constexpr uint8_t expected[]={
#include "../abi/25G342/descriptor.inc"
};
static_assert(sizeof(expected)==665);
}

bool HidOverI2C::fail() {
    report={};
    phase=State::fault;
    return false;
}

bool HidOverI2C::wake() {
    report={};
    const uint8_t address[]={1,0}, on[]={5,0,0,8}, reset[]={5,0,0,1};
    uint8_t hid[30];
    if (!bus.configure() ||
        bus.transfer(address,2,hid,sizeof hid)!=Result::ok) return fail();
    constexpr uint16_t fields[]={30,0x100,665,2,3,32,4,0,5,6,10182,480,34310};
    for (size_t i=0; i<sizeof(fields)/sizeof(*fields); ++i)
        if (le16(hid+i*2)!=fields[i]) return fail();
    if (bus.transfer(on,4,nullptr,0)!=Result::ok ||
        bus.transfer(reset,4,nullptr,0)!=Result::ok) return fail();
    phase=State::resetting;
    return true;
}

bool HidOverI2C::feature(uint8_t id) {
    // Feature 3 has two 8-bit fields. Feature 5 enables surface and button.
    const uint8_t cmd[]={5,0,uint8_t(0x30|id),3,6,0,5,0,id,3,0};
    return bus.transfer(cmd,sizeof cmd,nullptr,0)==Result::ok;
}

bool HidOverI2C::frame(const uint8_t *p, size_t available, size_t &payload) {
    payload=0;
    if (!p || available<2 || available>32) return false;
    const size_t length=le16(p);
    if (length<3 || length>available) return false;
    payload=length-2;
    return true;
}

bool HidOverI2C::interrupt() {
    if (phase!=State::resetting && phase!=State::streaming) return false;
    uint8_t buf[32];
    if (bus.transfer(nullptr,0,buf,sizeof buf)!=Result::ok) return fail();
    if (phase==State::resetting) {
        const uint8_t reg[]={2,0};
        if (le16(buf)!=0 || bus.transfer(reg,2,bytes,sizeof bytes)!=Result::ok)
            return fail();
        for (size_t i=0; i<sizeof bytes; ++i)
            if (bytes[i]!=expected[i]) return fail();
        if (!feature(3) || !feature(5)) return fail();
        phase=State::streaming;
        return true;
    }
    size_t payload;
    if (!le16(buf)) return fail(); // unexpected device reset
    return frame(buf,sizeof buf,payload) && report.decode(buf+2,payload);
}

bool HidOverI2C::sleep() {
    const uint8_t cmd[]={5,0,1,8};
    if (phase!=State::streaming && phase!=State::resetting) return false;
    if (bus.transfer(cmd,4,nullptr,0)!=Result::ok) return fail();
    report={};
    phase=State::asleep;
    return true;
}
}

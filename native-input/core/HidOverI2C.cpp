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

bool HidOverI2C::command(uint8_t value,uint8_t opcode) {
    const auto reg=desc.words[8];
    const uint8_t cmd[]={uint8_t(reg),uint8_t(reg>>8),value,opcode};
    return bus.transfer(cmd,sizeof cmd,nullptr,0)==Result::ok;
}

bool HidOverI2C::wake() {
    report={};
    desc={};
    const uint8_t address[]={1,0};
    uint8_t hid[30];
    desc.step="configure";
    if (!bus.configure()) return fail();
    desc.step="read_descriptor";
    if (bus.transfer(address,2,hid,sizeof hid)!=Result::ok) return fail();
    auto &w=desc.words;
    for (unsigned i=0;i<15;++i) w[i]=le16(hid+2*i);
    desc.step="validate_descriptor";
    // GXTP ID 4 needs 30 bytes plus the two-byte transport length.
    if (w[0]!=30 || w[1]!=0x100 || w[2]!=sizeof bytes || !w[3] || !w[4] ||
        w[5]<32 || w[5]>64 || !w[8] || !w[9] || w[10]!=0x27c6 || w[11]!=0x01e0)
        return fail();
    desc.valid=true;
    desc.step="power_on";
    if (!command(0,8)) {
        // Retry only an address NACK. Never replay a partial RESET or report.
        if (bus.lastResult()!=Result::nack || bus.abortSource()!=1) return fail();
        bus.settle();
        if (!command(0,8)) return fail();
    }
    bus.powerDelay();
    desc.step="reset";
    if (!command(0,1)) return fail();
    phase=State::resetting;
    desc.step="waiting_reset";
    return true;
}

bool HidOverI2C::feature(uint8_t id) {
    const auto cmdReg=desc.words[8], dataReg=desc.words[9];
    const uint8_t cmd[]={uint8_t(cmdReg),uint8_t(cmdReg>>8),uint8_t(0x30|id),3,
                         uint8_t(dataReg),uint8_t(dataReg>>8),5,0,id,3,0};
    return bus.transfer(cmd,sizeof cmd,nullptr,0)==Result::ok;
}

bool HidOverI2C::frame(const uint8_t *p, size_t available, size_t &payload) {
    payload=0;
    if (!p || available<2 || available>64) return false;
    const size_t length=le16(p);
    if (length<3 || length>available) return false;
    payload=length-2;
    return true;
}

bool HidOverI2C::interrupt() {
    if (phase!=State::resetting && phase!=State::streaming) return false;
    // IRQ reads implicitly select wInputRegister. Sending its address here
    // would change the HID-over-I2C input transaction into a combined write/read.
    uint8_t buf[64];
    const auto length=desc.words[5];
    if (phase==State::resetting) desc.step="reset_sentinel";
    auto result=bus.transfer(nullptr,0,buf,length);
    if (phase==State::resetting && result==Result::nack) {
        bus.settle();
        result=bus.transfer(nullptr,0,buf,length);
    }
    if (result!=Result::ok) return fail();
    // A pre-RESET report can still hold INT low. Drop it and re-arm the
    // level without extending the deadline or publishing a device.
    if (phase==State::resetting && le16(buf)) return false;
    if (!le16(buf)) {
        // Device-initiated reset uses the same sentinel. Re-establish PTP.
        const bool unsolicited=phase==State::streaming;
        report={};
        desc.resetDone=true;
        desc.step="report_desc_read";
        const auto address=desc.words[3];
        const uint8_t reg[]={uint8_t(address),uint8_t(address>>8)};
        if (bus.transfer(reg,2,bytes,sizeof bytes)!=Result::ok) return fail();
        desc.step="report_desc_mismatch";
        for (size_t i=0; i<sizeof bytes; ++i)
            if (bytes[i]!=expected[i]) return fail();
        desc.step="feature3";
        if (!feature(3)) return fail();
        desc.step="feature5";
        if (!feature(5)) return fail();
        desc.step="streaming";
        phase=State::streaming;
        return !unsolicited; // owner releases pre-reset contacts
    }
    size_t payload;
    const bool framed=frame(buf,length,payload);
    const auto *raw=buf+2;
    if (framed && raw[0]==4 && payload==30)
        __atomic_store_n(&input.rawFlags,unsigned(raw[1])|(unsigned(raw[28])<<8)|
                         (unsigned(raw[29])<<16),__ATOMIC_RELAXED);
    if (!framed || !report.decode(raw,payload)) {
        __atomic_add_fetch(&input.decodeFailures,1,__ATOMIC_RELAXED);
        return false;
    }
    for (unsigned i=0;i<report.count;++i) {
        const auto &c=report.contacts[i];
        if (!c.tip || !c.confident) continue;
        __atomic_add_fetch(&input.rawActive,1,__ATOMIC_RELAXED);
        __atomic_store_n(&input.contactXY,unsigned(c.x)|(unsigned(c.y)<<16),__ATOMIC_RELAXED);
        break;
    }
    return true;
}

bool HidOverI2C::sleep() {
    if (phase!=State::streaming && phase!=State::resetting) return false;
    if (!command(1,8)) return fail();
    report={};
    phase=State::asleep;
    return true;
}
}

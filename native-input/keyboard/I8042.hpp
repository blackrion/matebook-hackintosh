// SPDX-License-Identifier: MIT
#pragma once
#include "Set1.hpp"

namespace flmh {
// Serialized on the provider workloop. Only the first PS/2 channel is ours.
template<class Ports> class I8042 {
    Set1 &keys;
    static constexpr unsigned data=0x60,command=0x64;
    static constexpr uint8_t output=1,input=2,aux=32,error=192;
    uint8_t original=0;
    bool saved=false;
    bool failed(const char *step) {
#ifdef KERNEL
        IOLog("FLMHKeyboard: wake failed %s status=%02x config=%02x\n",
              step,Ports::read(command),original);
#else
        (void)step;
#endif
        return false;
    }
    unsigned quota=64;
    uint64_t ledSyncs=0;

    bool write(uint16_t port,uint8_t value) {
        for (unsigned i=0;i<200;i++) {
            if (!(Ports::read(command)&input)) {
                Ports::write(port,value);
                return true;
            }
            Ports::delay();
        }
        return false;
    }
    bool read(uint8_t &value,unsigned polls,bool startup=true) {
        while (polls--) {
            auto status=Ports::read(command);
            if ((status&(aux|output))==(aux|output)) {
                if (!startup) return false;
                Ports::read(data);
                continue;
            }
            if (status&output) {
                value=Ports::read(data);
                return !(status&error);
            }
            Ports::delay();
        }
        return false;
    }
    bool flush(bool startup=false) {
        for (unsigned i=0;i<64;i++) {
            auto status=Ports::read(command);
            if (!(status&output)) return true;
            if ((status&aux) && !startup) return false;
            Ports::read(data);
        }
        return !(Ports::read(command)&output);
    }
    // A scan byte can race the command-byte read on a running keyboard.
    // Require two identical replies before changing any controller flags.
    bool configuration(uint8_t &mask) {
        return flush(true) && write(command,0x20) && read(mask,2000);
    }
    bool config(uint8_t mask) {
        return write(command,0x60) && write(data,mask);
    }
    bool send(uint8_t value,bool scanning=false) {
        for (unsigned attempt=0;attempt<3;attempt++) {
            if (!write(data,value)) return false;
            for (unsigned i=0;i<32;i++) {
                uint8_t reply;
                if (!read(reply,2000,!scanning)) return false;
                if (reply==0xfa) return true;
                if (reply==0xfe) break;
                // Discard only pre-disable debris. Never inject it into HID.
                if (value==0xf5 && reply!=0xfc && reply!=0xfd) continue;
                if (!scanning || reply==0xfc || reply==0xfd) return false;
                keys.byte(reply,Ports::now());
            }
        }
        return false;
    }
public:
    explicit I8042(Set1 &k):keys(k) {}
    uint64_t ledCount() const { return ledSyncs; }
    bool leds(uint8_t hid,bool scanning=true) {
        // HID Num/Caps/Scroll -> PS/2 Scroll/Num/Caps.
        if (!send(0xed,scanning) || !send(uint8_t(((hid&3)<<1)|((hid&4)>>2)),scanning)) return false;
        ++ledSyncs;
        return true;
    }
    bool wake(uint8_t hid) {
        quota=64;
        uint8_t check;
        if (!configuration(original)) return failed("read config");
        if (!configuration(check) || original!=check) return failed("verify config");
        saved=true;
        uint8_t setup=(original|0x40)&~0x11;
        if (!config(setup)) return failed("mask IRQ1");
        if (!send(0xf5)) return failed("disable scan");
        // EC firmware may implement only a fixed set and no LED commands.
        bool defaults=send(0xf6);
        bool set2=send(0xf0) && send(2);
        bool lights=leds(hid,false);
#ifdef KERNEL
        if (!defaults || !set2 || !lights)
            IOLog("FLMHKeyboard: optional ACK defaults=%d set2=%d LED=%d\n",defaults,set2,lights);
#else
        (void)defaults;
        (void)set2;
        (void)lights;
#endif
        if (!config(setup|1) || !configuration(check) || check!=(setup|1))
            return failed("enable translation/IRQ1");
        if (!send(0xf4)) return failed("enable scan");
#ifdef KERNEL
        IOLog("FLMHKeyboard: scanning status=%02x config=%02x->%02x\n",
              Ports::read(command),original,check);
#endif
        return true;
    }
    void sleep() {
        // Both all-up reports are idempotent. Retry a transient rejection
        // before touching the controller, while the HID child is still live.
        if (!keys.releaseAllKeys()) keys.releaseAllKeys();
        if (saved) {
            config((original|0x10)&~1);
            flush();
            config(original);
            saved=false;
        }
    }
    void tick() {
        quota=64;
        keys.tick(Ports::now());
    }
    bool interrupt(unsigned count) {
        if (count>quota) return false;
        quota-=count;
        for (unsigned n=0;n<64;n++) {
            auto status=Ports::read(command);
            if (!(status&output) || status&aux) return true;
            auto byte=Ports::read(data);
            if (status&error) return false;
            keys.byte(byte,Ports::now());
        }
        return !(Ports::read(command)&output);
    }
};
}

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
    unsigned quota=64;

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
    bool read(uint8_t &value,unsigned polls) {
        while (polls--) {
            auto status=Ports::read(command);
            if (status&aux && status&output) return false;
            if (status&output) {
                value=Ports::read(data);
                return !(status&error);
            }
            Ports::delay();
        }
        return false;
    }
    bool flush() {
        for (unsigned i=0;i<64;i++) {
            auto status=Ports::read(command);
            if (!(status&output)) return true;
            if (status&aux) return false;
            Ports::read(data);
        }
        return !(Ports::read(command)&output);
    }
    // A scan byte can race the command-byte read on a running keyboard.
    // Require two identical replies before changing any controller flags.
    bool configuration(uint8_t &mask) {
        return flush() && write(command,0x20) && read(mask,2000);
    }
    bool config(uint8_t mask) {
        return write(command,0x60) && write(data,mask);
    }
    bool send(uint8_t value,bool scanning=false) {
        for (unsigned attempt=0;attempt<3;attempt++) {
            if (!write(data,value)) return false;
            for (unsigned i=0;i<32;i++) {
                uint8_t reply;
                if (!read(reply,2000)) return false;
                if (reply==0xfa) return true;
                if (reply==0xfe) break;
                if (!scanning) return false;
                keys.byte(reply,Ports::now());
            }
        }
        return false;
    }
public:
    explicit I8042(Set1 &k):keys(k) {}
    bool leds(uint8_t hid) {
        // HID Num/Caps/Scroll -> PS/2 Scroll/Num/Caps.
        return send(0xed,true) && send(uint8_t(((hid&3)<<1)|((hid&4)>>2)),true);
    }
    bool wake(uint8_t hid) {
        quota=64;
        uint8_t check;
        if (!configuration(original) || !configuration(check) || original!=check) return false;
        saved=true;
        // Preserve channel two and firmware flags. Enable translation, mask IRQ1
        // until defaults, scan set 2 and LED state are acknowledged.
        uint8_t setup=(original|0x40)&~0x11;
        return config(setup) && send(0xf5) && send(0xf6) &&
               send(0xf0) && send(2) && leds(hid) && config(setup|1) && send(0xf4);
    }
    void sleep() {
        if (saved) {
            config((original|0x10)&~1);
            flush();
            config(original);
            saved=false;
        }
        keys.releaseAllKeys();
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

// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Typing.hpp"

namespace flmh {
enum class Fn : uint16_t {
    previous=0xb6,next=0xb5,playPause=0xcd,stop=0xb7,mute=0xe2,
    volumeDown=0xea,volumeUp=0xe9,dimmer=0x70,brighter=0x6f,
    keyboardDimmer=0x7a,keyboardBrighter=0x79
};
struct EcBinding { uint16_t unverified_ec_scancode; Fn action; };
struct KeyboardSink {
    void *context;
    bool (*report)(void *,const uint8_t *,unsigned);
    void (*press)(void *,uint64_t);
    void (*unknown)(void *,uint32_t)=nullptr;
};

// One serialized provider. IDs 1 and 2 are independent HID input reports.
// Keep physical slots distinct even if two sources map to the same usage.
class Set1 {
    KeyboardSink sink;
    const EcBinding *bindings;
    unsigned count;
    uint16_t held[272]{};
    uint64_t since[272]{};
    uint8_t prefix=0,pause=0;
    uint64_t last=0;
    bool retry=false;
    uint16_t lastExtended=0;
    static uint16_t key(unsigned code);
    bool publish(bool consumer);
    bool change(unsigned slot,uint16_t usage,bool down,uint64_t now);
public:
    explicit Set1(KeyboardSink out,const EcBinding *ec=nullptr,unsigned n=0)
        : sink(out),bindings(ec),count(ec && n<=16 ? n : 0) {}
    uint16_t lastE0() const { return lastExtended; }
    bool releaseAllKeys();
    bool byte(uint8_t b,uint64_t now);
    bool ec(uint16_t code,bool down,uint64_t now);
    bool tick(uint64_t now);
    bool receive(const uint8_t *bytes,unsigned size,uint64_t now);
};
}

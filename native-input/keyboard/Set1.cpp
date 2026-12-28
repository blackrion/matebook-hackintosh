// SPDX-License-Identifier: MIT
#include "Set1.hpp"

namespace flmh {
// Page 7, or page 0x0c tagged with bit 15. PC translated Set 1.
constexpr uint16_t consumer=0x8000;
uint16_t Set1::key(unsigned code) {
    static constexpr uint8_t plain[]={
        0,41,30,31,32,33,34,35,36,37,38,39,45,46,42,43,
        20,26,8,21,23,28,24,12,18,19,47,48,40,224,4,22,
        7,9,10,11,13,14,15,51,52,53,225,49,29,27,6,25,
        5,17,16,54,55,56,229,85,226,44,57,58,59,60,61,62,
        63,64,65,66,67,83,71,95,96,97,86,92,93,94,87,89,
        90,91,98,99,70,0,100,68,69
    };
    if (code<sizeof plain) return plain[code];
    if (code>=0x64 && code<=0x6e) return uint16_t(104+code-0x64);
    switch (code) {
    case 0x76: return 115;
    case 0x9c: return 88; case 0x9d: return 228;
    case 0xb5: return 84; case 0xb7: return 70; case 0xb8: return 230;
    case 0xc6: return 72;
    case 0xc7: return 74; case 0xc8: return 82; case 0xc9: return 75;
    case 0xcb: return 80; case 0xcd: return 79;
    case 0xcf: return 77; case 0xd0: return 81; case 0xd1: return 78;
    case 0xd2: return 73; case 0xd3: return 76;
    case 0xdb: return 227; case 0xdc: return 231; case 0xdd: return 101;
    case 0x90: return consumer|0xb6; case 0x99: return consumer|0xb5;
    case 0xa0: return consumer|0xe2; case 0xa1: return consumer|0x192;
    case 0xa2: return consumer|0xcd; case 0xa4: return consumer|0xb7;
    case 0xae: return consumer|0xea; case 0xb0: return consumer|0xe9;
    case 0xb2: return consumer|0x223;
    case 0xde: return consumer|0x30; case 0xdf: return consumer|0x32;
    case 0xe3: return consumer|0x34;
    case 0xe5: return consumer|0x221; case 0xe6: return consumer|0x22a;
    case 0xe7: return consumer|0x227; case 0xe8: return consumer|0x226;
    case 0xe9: return consumer|0x225; case 0xea: return consumer|0x224;
    case 0xeb: return consumer|0x194; case 0xec: return consumer|0x18a;
    case 0xed: return consumer|0x183;
    default: return 0;
    }
}

bool Set1::publish(bool media) {
    uint8_t data[30]={uint8_t(media ? 2 : 1)};
    for (auto u:held) {
        if (!u || bool(u&consumer)!=media) continue;
        if (media) {
            data[1]=uint8_t(u);
            data[2]=uint8_t((u&~consumer)>>8);
        } else data[1+u/8]|=1u<<(u%8);
    }
    return sink.report(sink.context,data,media ? 3 : sizeof data);
}

bool Set1::releaseAllKeys() {
    for (auto &u:held) u=0;
    last=prefix=pause=0;
    bool ok=publish(false);
    retry=!publish(true) || !ok;
    return !retry;
}

bool Set1::tick(uint64_t now) {
    // Missing break or interrupted prefix. A repeating make refreshes last.
    if (retry || (last && (now<last || now-last>=30000000 ||
        ((prefix || pause) && now-last>=50000)))) return releaseAllKeys();
    for (unsigned i=0;i<272;i++)
        if (held[i] && now-since[i]>=30000000) return releaseAllKeys();
    return true;
}

bool Set1::change(unsigned slot,uint16_t usage,bool down,uint64_t now) {
    since[slot]=now;
    if (bool(held[slot])==down) return true;
    held[slot]=down ? usage : 0;
    if (!publish(usage&consumer)) {
        releaseAllKeys();
        return false;
    }
    if (down && usage<224 && sink.press) sink.press(sink.context,now);
    return true;
}

bool Set1::ec(uint16_t code,bool down,uint64_t now) {
    if (!tick(now)) return false;
    for (unsigned i=0;i<count;i++) {
        if (bindings[i].unverified_ec_scancode!=code) continue;
        last=now;
        return change(256+i,consumer|uint16_t(bindings[i].action),down,now);
    }
    if (sink.unknown) sink.unknown(sink.context,(down ? 0x10000u : 0x20000u)|code);
    return false;
}

bool Set1::byte(uint8_t b,uint64_t now) {
    if (!tick(now)) return false;
    last=now;
    if (pause) {
        constexpr uint8_t tail[]={0x1d,0x45,0xe1,0x9d,0xc5};
        if (tail[pause-1]!=b) { releaseAllKeys(); return false; }
        if (++pause<=sizeof tail) return true;
        pause=0;
        return change(0,72,true,now) && change(0,72,false,now);
    }
    if (!prefix && b==0xe1) { pause=1; return true; }
    if (!prefix && b==0xe0) { prefix=128; return true; }
    if (prefix) lastExtended=0xe000u|b;
    unsigned slot=prefix|(b&127);
    prefix=0;
    if (slot==0xaa || slot==0xb6) return true; // E0 fake shifts
    auto usage=key(slot);
    if (!usage) {
        if (sink.unknown) sink.unknown(sink.context,(slot>=128 ? 0xe000u : 0u)|b);
        releaseAllKeys();
        return false;
    }
    return change(slot,usage,!(b&128),now);
}

bool Set1::receive(const uint8_t *bytes,unsigned size,uint64_t now) {
    if (!bytes || size>64) { releaseAllKeys(); return false; }
    for (unsigned i=0;i<size;i++) if (!byte(bytes[i],now)) return false;
    return true;
}
}

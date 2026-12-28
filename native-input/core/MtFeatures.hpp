// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace flmh {
// 25G342 V2 reports include the ID on the wire. Report-info length excludes it.
// No hardware I/O. Only the report-info selector is mutable.
class MtFeatures {
    uint8_t selected=0;
public:
    struct Reply { uint8_t size,bytes[17]; };
    static Reply data(uint8_t id) {
        switch (id) {
        case 0xd1: return {2,{id,0x81}};
        // Endianness, rows, columns, big-endian BCD, reserved, LE max packet.
        case 0xd3: return {13,{id,1,22,30,3,0x95,0,0,0,0x62,5,0,0}};
        case 0xd0: return {16,{id,2,1,0,20,1,0,30,0,2,20,2,1,14,2,0}};
        case 0xa1: return {7,{id,0,0,5,0,0xfc,1}};
        case 0xd9: return {17,{id,0xf0,0x2d,0,0,0x2f,0x1b,0,0,
                              0x44,0xe3,0x52,0xff,0xbd,0x1e,0xe4,0x26}};
        case 0x7f: return {3,{id,0,0}};
        default: return {};
        }
    }
    void reset() { __atomic_store_n(&selected,0,__ATOMIC_RELAXED); }
    bool select(uint8_t id) {
        bool supported=data(id).size!=0;
        __atomic_store_n(&selected,supported ? id : 0,__ATOMIC_RELAXED);
        return supported;
    }
    Reply get(uint8_t id) const {
        if (id!=1) return data(id);
        uint8_t target=__atomic_load_n(&selected,__ATOMIC_RELAXED);
        auto n=data(target).size;
        if (!n) return {};
        return {5,{1,target,0,uint8_t(n-1),0}};
    }
};
}

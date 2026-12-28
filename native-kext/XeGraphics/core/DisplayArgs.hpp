// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace xe {
// 25G342 Family2 kernel object, never the client's argument buffer.
// set_transaction_args copies unchanged planes too. Only dirty bits 0/1
// request a plane update. Avoid floating point in the kext.
struct DisplayArgs {
    uint64_t dirty=0;
    uint32_t options=0,id=0,planes=0,planeOptions=0;
    void *resource=nullptr,*surface=nullptr;
    bool valid=false;
    template<class T> static T field(const void *p,unsigned offset) {
        T value;
        __builtin_memcpy(&value,static_cast<const uint8_t *>(p)+offset,sizeof(value));
        return value;
    }
    static bool full(const uint8_t *rect) {
        // {0,0,2880,1920} as four IEEE-754 binary32 values.
        return !field<uint64_t>(rect,0) && field<uint32_t>(rect,8)==0x45340000 &&
               field<uint32_t>(rect,12)==0x44f00000;
    }
    explicit DisplayArgs(const void *t) {
        if (!t) return;
        dirty=field<uint64_t>(t,0x48);
        options=field<uint32_t>(t,0x50);
        id=field<uint32_t>(t,0x54);
        auto p=field<const uint8_t *>(t,0x38);
        if (!p) return;
        planeOptions=field<uint32_t>(p,0x78);
        for (unsigned i=0;i<2;++i) {
            const auto plane=p+i*0x70;
            auto r=field<void *>(plane,0x30);
            auto s=field<void *>(plane,0x20);
            if (r) ++planes;
            if ((!r && s) || field<void *>(plane,0x38) || field<void *>(plane,0x28)) return;
            if (!r) continue;
            if (i || !full(plane+0x48) || !full(plane+0x58)) return;
            if (dirty&1) { resource=r; surface=s; }
        }
        valid=true;
    }
    void *event(void *t) const { return static_cast<uint8_t *>(t)+0xa0; }
};
}

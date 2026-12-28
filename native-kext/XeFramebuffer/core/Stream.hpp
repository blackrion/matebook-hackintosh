// SPDX-License-Identifier: MIT
#pragma once
#include "Callbacks.hpp"

namespace xe {
// Serialized by the framebuffer gate. The 28-byte DP payload belongs to
// AGDC. Store it verbatim, never interpret opaque fields as hardware writes.
struct Stream {
    uint8_t config[36]{};
    bool configured=false;
    using C=Control;
    template<class Read>
    C::Result query(unsigned selector, const void *input, unsigned long bytes,
                    void *out, unsigned long *size, Read read) {
        if (!input || bytes<8) return C::Invalid;
        uint32_t header[3]{};
        __builtin_memcpy(header,input,8);
        if (header[0]!=1 || header[1]!=0) return C::Unsupported;
        if (selector==0x988) {
            if (bytes<12 || !out || !size || *size<140) return C::Invalid;
            __builtin_memcpy(header,input,12);
            if (header[2]>7) return C::Invalid;
            uint8_t block[128];
            if (!read(header[2],block)) return C::Offline;
            __builtin_memcpy(out,header,12);
            __builtin_memcpy(static_cast<uint8_t *>(out)+12,block,128);
            *size=140;
            return C::Success;
        }
        if (selector!=0x989) return C::Unsupported;
        if (bytes!=sizeof(config)) return C::Invalid;
        if (!out && (!size || !*size)) {
            auto data=static_cast<const uint8_t *>(input);
            // ICL 0x80ebe/0x80ed0: a zero field clears the negotiated state.
            configured=data[10] && data[19];
            if (configured) __builtin_memcpy(config,input,sizeof(config));
            else __builtin_memset(config,0,sizeof(config));
            return C::Success;
        }
        if (!out || !size || *size<sizeof(config)) return C::Invalid;
        if (!configured) return C::Offline;
        __builtin_memcpy(out,config,sizeof(config));
        *size=sizeof(config);
        return C::Success;
    }
};
}

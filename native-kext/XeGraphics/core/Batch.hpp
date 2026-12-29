// SPDX-License-Identifier: MIT
#pragma once
#include "Profiles.hpp"

namespace xe {
// Device gate held throughout admission and publication. Never execute a
// second fetch from shared memory. Only the kernel emits GGTT operations.
class Batch {
    friend class AddressSpace;
    friend class Contexts;
    XeInlineBatch packet{};
    unsigned length=0;
    uint64_t execVA=0; // V1 user PPGTT batch, independent of the M1 snapshot
    const void *primary=nullptr;
    const void *access[XeMaxResources]{};
    bool writes=false;
    template<class Resolve> bool scan(const void *data,uintptr_t bytes,Resolve resolve) {
        if (!data || bytes<20 || bytes>sizeof(packet) || (bytes&3)) return false;
        __builtin_memcpy(&packet,data,bytes);
        if (packet.opcode!=XeInlineMI || packet.bytes!=bytes || packet.reserved ||
            packet.engine>XeMICopy) return false;
        length=unsigned(bytes/4)-5;
        auto w=packet.words;
        if (w[length]!=XeMIEnd) return false;
        if (length && w[0]!=XeMIStore && w[0]!=XeMIMove && w[0])
            return profile::scan(packet,length,resolve);
        if (length>=XeMaxMIWords) return false;
        for (unsigned i=0;i<length;) {
            auto op=w[i];
            if (!op) { ++i; continue; }
            // Exact headers exclude GGTT, qword and alternate length bits.
            unsigned n=op==XeMIStore ? 4:op==XeMIMove ? 5:0;
            if (!n || n>length-i) return false;
            for (unsigned j=1;j<n-1;j+=2) {
                uint64_t va=w[i+j] | (uint64_t(w[i+j+1])<<32);
                if ((va&3) || !resolve(va,4,j==1,profile::Data)) return false;
            }
            i+=n;
        }
        return true;
    }
};
}

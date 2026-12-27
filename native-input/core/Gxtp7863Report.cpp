// SPDX-License-Identifier: MIT
#include "Gxtp7863Report.hpp"

namespace flmh {
bool Gxtp7863Report::decode(const uint8_t *p, size_t size) {
    if (!p || size!=30 || p[0]!=4 || p[28]>5 || (p[29]&0xfe)) return false;
    Gxtp7863Report next{};
    next.scan=le16(p+26);
    next.count=p[28];
    next.click=p[29]&1;
    uint16_t seen=0;
    for (unsigned i=0; i<next.count; ++i) {
        const auto *slot=p+1+5*i;
        const uint8_t flags=*slot;
        Contact &c=next.contacts[i];
        c={uint8_t(flags>>4), bool(flags&1), bool(flags&2), le16(slot+1), le16(slot+3)};
        const auto bit=1u<<c.id;
        if ((seen&bit) || (flags&12) || c.x>3684 || c.y>2176) return false;
        seen|=bit;
        if (c.tip && c.confident) next.active|=bit;
    }
    next.released=active & ~next.active;
    *this=next;
    return true;
}
}

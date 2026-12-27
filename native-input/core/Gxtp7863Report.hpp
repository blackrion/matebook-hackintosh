// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flmh {
inline uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | (p[1]<<8)); }
struct Contact {
    uint8_t id;
    bool confident, tip;
    uint16_t x, y;
    uint16_t areaMm2=0; // Unknown on the 665-byte GXTP descriptor.
};
struct Gxtp7863Report {
    Contact contacts[5];
    uint16_t scan, active, released;
    uint8_t count;
    bool click;
    bool decode(const uint8_t *p, size_t size);
};
}

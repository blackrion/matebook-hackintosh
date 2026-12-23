#pragma once
#include "kbd.h"
#include <IOKit/hid/IOHIDDeviceTypes.h>

namespace kbd {
namespace hid {
// Tahoe's KeyboardBacklight scales levelPercentage by logicalMin/Max.
// Unit exponent zero gives a 1:1 mapping to the shared 12-bit mailbox.
// Without a separate Enable pair, newElementsArray sends Level=0 for off.
constexpr uint8_t descriptor[] = {
    0x06, 0x00, 0xff, 0x09, 0x0f, 0xa1, 0x01, // Application
    0x06, 0x70, 0xff, 0x15, 0x00, 0x26, 0xff, 0x0f,
    0x75, 0x10, 0x95, 0x01,
    0x09, 0x01, 0xb1, 0x02, // Level, Data/Variable/Absolute
    0x27, 0xff, 0xff, 0x00, 0x00,
    0x09, 0x02, 0xb1, 0x02, // LevelFadeSpeed
    0xc0
};
// Both Feature fields share one unnumbered report: LE16 Level, LE16 FadeSpeed.
constexpr size_t size = 4;
inline bool validGet(IOHIDReportType type, unsigned options, size_t capacity) {
    return type == kIOHIDReportTypeFeature && !(options & 0xff) && capacity >= size;
}
inline bool validSet(IOHIDReportType type, unsigned options, size_t length) {
    return length == size && validGet(type, options, length);
}
inline bool decode(const uint8_t *p, size_t length, uint16_t &level, uint16_t &fade) {
    if (!p || length != size || p[1] > 15) return false;
    level = uint16_t(p[0] | (p[1] << 8));
    fade = uint16_t(p[2] | (p[3] << 8));
    return true;
}
inline bool encode(uint64_t ticket, uint16_t fade, uint8_t *p, size_t capacity) {
    if (!p || capacity < size || !(ticket & Mailbox::Ready)) return false;
    const auto level = Mailbox::value(ticket);
    p[0] = uint8_t(level);
    p[1] = uint8_t(level >> 8);
    p[2] = uint8_t(fade);
    p[3] = uint8_t(fade >> 8);
    return true;
}
}
}

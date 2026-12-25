#pragma once
#include <stdint.h>
inline bool flmh_model(uint32_t signature) {
  // Meteor Lake-U/H, family 6 model AA. Ignore stepping.
  return (signature & 0x0fff0ff0u) == 0x000a06a0u;
}
inline bool flmh_mtl_cpu() {
#if defined(__x86_64__) || defined(__i386__)
  uint32_t a, b, c, d;
  asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
  if (a < 6 || b != 0x756e6547 || d != 0x49656e69 || c != 0x6c65746e)
    return false;
  asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
  return flmh_model(a);
#else
  return false;
#endif
}
enum FlmhIdleLayout {
  FLMH_IDLE_INVALID = 0,
  FLMH_IDLE_EXCLUSIVE = 1,    // legacy (c10,c8,c3) == (0,0,1) or (1,1,0): safe to toggle
  FLMH_IDLE_ALL_ENABLED = 2,  // Tahoe 25G342 native (1,1,1): C8/C10 already enabled natively
};
inline FlmhIdleLayout flmh_idle_layout(unsigned h0, unsigned h2, unsigned h6,
                                       unsigned c10, unsigned c8, unsigned c3) {
  if (h0 != 0x60 || h2 != 0x40 || h6 != 0x10 || c10 > 1 || c8 > 1 || c3 > 1)
    return FLMH_IDLE_INVALID;
  if (c8 == c10 && c3 == 1 - c10)
    return FLMH_IDLE_EXCLUSIVE;
  if (c10 == 1 && c8 == 1 && c3 == 1)
    return FLMH_IDLE_ALL_ENABLED;
  return FLMH_IDLE_INVALID;
}
inline bool flmh_idle_valid(unsigned h0, unsigned h2, unsigned h6, unsigned c10,
                            unsigned c8, unsigned c3) {
  return flmh_idle_layout(h0, h2, h6, c10, c8, c3) != FLMH_IDLE_INVALID;
}

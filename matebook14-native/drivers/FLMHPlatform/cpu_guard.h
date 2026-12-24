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
inline bool flmh_idle_valid(unsigned h0, unsigned h2, unsigned h6, unsigned c10,
                            unsigned c8, unsigned c3) {
  return h0 == 0x60 && h2 == 0x40 && h6 == 0x10 && c10 <= 1 && c8 == c10 &&
         c3 == 1 - c10;
}

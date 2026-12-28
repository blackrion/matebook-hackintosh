// SPDX-License-Identifier: MIT
#pragma once
namespace xe {
// 25G342 IOAccelConfig starts with a borrowed const char *. Family2
// retains the pointer, not a copy. Do not clear its initialized defaults.
inline void populateConfig(void *config) {
    static constexpr char name[]="XeGraphics";
    static_assert(sizeof(name)<=64);
    const char *source=name;
    if (config) __builtin_memcpy(config,&source,sizeof(source));
}
}

// SPDX-License-Identifier: MIT
#pragma once
namespace xe {
// 25G342 IOAccelConfig starts with a borrowed const char *. Family2
// retains the pointer, not a copy. Do not clear its initialized defaults.
inline void populateConfig(void *config) {
    static constexpr char name[]="XeGraphics";
    static_assert(sizeof(name)<=64);
    const char *source=name;
    if (!config) return;
    __builtin_memcpy(config,&source,sizeof(source));
    // ICL 0x240a6, Family2 0x3e254 checks accelerator+0xccf.
    static_cast<unsigned char *>(config)[0x47]=1;
}
inline bool allowClient(unsigned type,bool windowServer) {
    return (type==4 && windowServer) || type==5 || type==6 || type==8;
}
}

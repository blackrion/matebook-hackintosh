// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Pipe.hpp"
#include "../core/Resource.hpp"
class IOSurface;
class IOAccelSysMemory;

// These callbacks belong to the serialized GGTT/display and task owners.
// No userspace handles, virtual addresses or raw PAs are trusted here.
struct Family {
    void *ctx;
    uint64_t (*stage)(void *,const IOMemoryDescriptor *,uint64_t,uint64_t);
    struct Range {
        const IOSurface *surface;
        IOMemoryDescriptor *descriptor;
        uint64_t va;
        unsigned bytes;
    };
    bool (*resolve)(void *, IOAccelShared2 *, IOAccelResource2 *, Range &);
    IOAccelSysMemory *(*framebuffer)(void *, IOFramebuffer *, IOAccelResource2 *);
    void (*destroy)(void *, IOFramebuffer *, IOAccelResource2 *);
    bool (*decode)(void *, IOAccelDisplayPipeTransaction2 *, void *, xe::Flip &);
    bool (*submit)(void *, IOFramebuffer *, xe::Flip, void *, void (*)(void *, uint64_t));
    void (*cancel)(void *, IOFramebuffer *, void *);
    void (*mode)(void *, bool);
    void *hardware = nullptr;
    uint32_t (*scanout)(void *) = nullptr;
};

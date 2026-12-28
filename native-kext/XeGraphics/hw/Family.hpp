// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Pipe.hpp"
#include "../core/DisplayArgs.hpp"
#include "../../XeFramebuffer/core/DptPool.hpp"
#include "../core/Resource.hpp"
class IOSurface;
class IOAccelSysMemory;

// These callbacks belong to the serialized GGTT/display and task owners.
// No userspace handles, virtual addresses or raw PAs are trusted here.
struct Family {
    void *ctx;
    struct Offer {
        xe::DptPool::Key key;
        XeSurfaceLayout layout;
        IOMemoryDescriptor *memory;
        OSObject *owner;
    };
    struct Transfer {
        Offer offer{};
        xe::DptPool::Pages pages{};
        xe::DptPool *(*acquire)(void *)=nullptr;
        void *provider=nullptr;
        Transfer()=default;
        Transfer(const Transfer &)=delete;
        Transfer &operator=(const Transfer &)=delete;
        ~Transfer() { if (pages.descriptor) pages.drop(pages.descriptor); }
    };
    uint64_t (*stage)(void *,const IOMemoryDescriptor *,uint64_t,uint64_t,const Offer &);
    struct Range {
        const IOSurface *surface;
        IOMemoryDescriptor *descriptor;
        uint64_t va;
        unsigned bytes;
    };
    bool (*resolve)(void *, IOAccelShared2 *, IOAccelResource2 *, Range &);
    IOAccelSysMemory *(*framebuffer)(void *, IOFramebuffer *, IOAccelResource2 *);
    void (*destroy)(void *, IOFramebuffer *, IOAccelResource2 *);
    bool (*decode)(void *, const xe::DisplayArgs &, xe::Flip &,Transfer &);
    // V4 distinguishes a real display-only retirement from cancellation
    // (both have token zero), and avoids a second IRQ on enabled VBL.
    using Completion=void (*)(OSObject *,uint64_t fence,bool display,bool pipeVBL);
    bool (*submit)(void *, IOFramebuffer *, xe::Flip, Transfer &, OSObject *, Completion);
    void (*cancel)(void *, IOFramebuffer *, OSObject *);
    void (*mode)(void *, bool);
    void *hardware = nullptr;
    uint32_t (*scanout)(void *) = nullptr;
};

// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "SlotTable.hpp"

namespace xe {
enum class Method {
    Unknown, Config, Name, EventMachine, Stereo, GlobalID, TraceFilter, DeviceInfo, Group,
    APIProperty, Workarounds, Caps, Debug, Telemetry, InitOA, ReadOA, MapOA, Capture, Hardware,
    NewResource, DeleteResource, PageOff, Purgeable, SurfaceInfo, ResourceInfo, CreateShmem,
    DestroyShmem, SharedInfo, DirtyRing, DirtyCommands, FenceMemory, DestroyEvent, MemoryData,
    Disconnect, BulkPurgeable, Owner, DepthResolve, MemoryInfo, ColorResolve, TelemetryRead,
    BufferBlit, Preferences, Notify, Submit, Priority, QoS, QueueInfo
};
Method route(unsigned type, unsigned selector);
bool implemented(unsigned type, unsigned selector);
bool accepts(Method, unsigned scalars, unsigned input, unsigned output, bool async,unsigned results=0);

// One serialized owner per process. Monotonic handles never alias recycled slots.
class XeAccelSharedUserClient {
    friend class Session;
    struct Resource { uint64_t id; unsigned refs; bool owned; };
    SlotTable<Resource> slots;
    uint64_t next = 1;
public:
    uint64_t allocate();
    bool retain(uint64_t id);
    bool remove(uint64_t id);
    bool release(uint64_t id);
    unsigned refs(uint64_t id) const;
    void close();
};

class XeAccelCommandQueue {
    friend class Session;
    struct Slot { uint64_t handle, fence; };
    Slot ring[8]{};
    unsigned head = 0, count = 0;
    uint64_t next = 1, completed = 0;
    XeAccelSharedUserClient &shared;
public:
    explicit XeAccelCommandQueue(XeAccelSharedUserClient &owner) : shared(owner) {}
    uint64_t submit(uint64_t handle);
    bool complete(uint64_t fence);
    bool cancel(uint64_t fence);
    uint64_t timeline() const { return completed; }
    void close();
};

// Normalized offline calls only. No assumptions about private wire structs.
class Session {
    unsigned phase = 0;
    bool closed = false;
    uint64_t nextResource = 1, nextFence = 1;
    XeAccelSharedUserClient shared;
    XeAccelCommandQueue queue{shared};
public:
    // Reopen only after the old client and all DMA have been detached.
    bool renew() {
        if (!closed) return !phase;
        if (!nextResource || nextResource > UINT32_MAX || !nextFence) return false;
        shared.next = nextResource;
        queue.next = nextFence;
        closed = false;
        return true;
    }
    Session() = default;
    Session(const Session &) = delete;
    bool open(unsigned type);
    bool isOpen(unsigned type) const { return !closed && phase >= type; }
    bool externalMethod(unsigned type, unsigned selector, uint64_t input, uint64_t &output);
    bool complete(uint64_t fence) { return queue.complete(fence); }
    bool cancel(uint64_t fence) { return queue.cancel(fence); }
    void close();
};
}

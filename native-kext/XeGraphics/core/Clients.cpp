// SPDX-License-Identifier: MIT
#include "Clients.hpp"

namespace xe {
// 25G342 Family2 tables 6fbb0, 77cb0/780a0, 7c770 and ICL 11a800/12a380.
// Only selectors evidenced in the synchronous call inventory.
Method route(unsigned type, unsigned selector) {
    using M = Method;
    static constexpr M device[] = {
        M::Config, M::Name, M::EventMachine, M::Unknown, M::Stereo, M::GlobalID,
        M::TraceFilter, M::DeviceInfo, M::Group, M::APIProperty, M::Workarounds,
        M::Caps, M::Debug, M::Unknown, M::Telemetry, M::InitOA, M::ReadOA, M::MapOA,
        M::Unknown, M::Unknown, M::Capture, M::Unknown, M::Unknown, M::Unknown, M::Hardware
    };
    static constexpr M shared[] = {
        M::NewResource, M::DeleteResource, M::PageOff, M::Unknown, M::Purgeable,
        M::SurfaceInfo, M::ResourceInfo, M::CreateShmem, M::DestroyShmem, M::SharedInfo,
        M::DirtyRing, M::DirtyCommands, M::FenceMemory, M::Unknown, M::DestroyEvent,
        M::MemoryData, M::Disconnect, M::BulkPurgeable, M::Unknown, M::Unknown, M::Owner
    };
    static constexpr M extended[] = {M::DepthResolve, M::MemoryInfo, M::ColorResolve,
        M::Unknown, M::Unknown, M::TelemetryRead, M::Unknown, M::BufferBlit, M::Preferences};
    static constexpr M queue[] = {M::Notify, M::Submit, M::Priority, M::Unknown, M::QoS, M::QueueInfo};
    if (type == 5 && selector < sizeof(device)/sizeof(M)) return device[selector];
    if (type == 6 && selector < sizeof(shared)/sizeof(M)) return shared[selector];
    if (type == 6 && selector - 256 < sizeof(extended)/sizeof(M)) return extended[selector - 256];
    if (type == 8 && selector < sizeof(queue)/sizeof(M)) return queue[selector];
    return M::Unknown;
}

uint64_t XeAccelSharedUserClient::allocate() {
    if (!next || next>UINT32_MAX) return 0;
    for (auto &s : slots) if (!s.refs) {
        s = {next++, 1, true};
        return s.id;
    }
    auto s=slots.grow();
    if (!s) return 0;
    *s={next++,1,true};
    return s->id;
}
unsigned XeAccelSharedUserClient::refs(uint64_t id) const {
    for (auto &s : slots) if (s.id == id) return s.refs;
    return 0;
}
bool XeAccelSharedUserClient::retain(uint64_t id) {
    for (auto &s : slots) if (s.id == id && s.owned && s.refs != ~0u) {
        ++s.refs;
        return true;
    }
    return false;
}
bool XeAccelSharedUserClient::remove(uint64_t id) {
    for (auto &s : slots) if (s.id == id && s.owned) {
        s.owned = false;
        return release(id);
    }
    return false;
}
bool XeAccelSharedUserClient::release(uint64_t id) {
    for (auto &s : slots) if (s.id == id && s.refs) {
        if (s.owned && s.refs == 1) return false;
        if (!--s.refs) s = {};
        return true;
    }
    return false;
}
void XeAccelSharedUserClient::close() {
    next = 0;
    slots.clear();
}

uint64_t XeAccelCommandQueue::submit(uint64_t handle) {
    if (!next || count == 8 || !shared.retain(handle)) return 0;
    ring[(head + count) % 8] = {handle, next};
    ++count;
    return next++;
}
bool XeAccelCommandQueue::complete(uint64_t fence) {
    if (!cancel(fence)) return false;
    completed = fence;
    return true;
}
bool XeAccelCommandQueue::cancel(uint64_t fence) {
    if (!count || ring[head].fence != fence) return false;
    shared.release(ring[head].handle);
    head = (head + 1) % 8;
    --count;
    return true;
}
void XeAccelCommandQueue::close() {
    next = 0;
    while (count) {
        shared.release(ring[head].handle);
        head = (head + 1) % 8;
        --count;
    }
}
bool Session::open(unsigned type) {
    if (closed) return false;
    if ((phase == 0 && type == 5) || (phase == 5 && type == 6) || (phase == 6 && type == 8)) {
        phase = type;
        return true;
    }
    return false;
}
bool Session::externalMethod(unsigned type, unsigned selector, uint64_t input, uint64_t &output) {
    output = 0;
    if (phase < type) return false;
    switch (route(type, selector)) {
        case Method::Config: output = 0x7d558086; return true;
        case Method::NewResource: output = shared.allocate(); return output != 0;
        case Method::DeleteResource: return shared.remove(input);
        case Method::ResourceInfo: output = shared.refs(input); return output != 0;
        case Method::Submit: output = queue.submit(input); return output != 0;
        default: return false;
    }
}
void Session::close() {
    if (closed) return;
    nextResource = shared.next;
    nextFence = queue.next;
    queue.close();
    shared.close();
    closed = true;
    phase = 0;
}
}

bool xe::implemented(unsigned type, unsigned selector) {
    switch (route(type, selector)) {
        case Method::Config: case Method::Name:
        case Method::NewResource: case Method::DeleteResource:
        case Method::CreateShmem: case Method::DestroyShmem:
        case Method::EventMachine: case Method::Stereo: case Method::GlobalID:
        case Method::TraceFilter: case Method::DeviceInfo: case Method::Group:
        case Method::APIProperty: case Method::Caps:
        case Method::PageOff: case Method::Purgeable: case Method::SurfaceInfo:
        case Method::ResourceInfo: case Method::SharedInfo: case Method::DirtyRing:
        case Method::DirtyCommands: case Method::FenceMemory: case Method::DestroyEvent:
        case Method::BulkPurgeable: case Method::Priority: case Method::QoS: case Method::QueueInfo:
        case Method::Notify: case Method::Submit: return true;
        default: return false;
    }
}

// KDK 25G342: Device 6fbb0, Shared 77cb0/780a0, Queue 7c770.
// Keep device-specific variable-length contents in their owning adapter.
bool xe::accepts(Method method, unsigned scalars, unsigned input, unsigned output, bool async,unsigned results) {
    if (async != (method == Method::Notify)) return false;
    if (method==Method::SurfaceInfo) return scalars==1 && !input && !output && results==5;
    if (method==Method::Purgeable) return scalars==2 && !input && !output && results==1;
    if (results) return false;
    switch (method) {
        case Method::EventMachine: return !scalars && !input && output==600;
        case Method::Stereo: return scalars==2 && !input && !output;
        case Method::GlobalID: case Method::TraceFilter: return !scalars && !input && output==8;
        case Method::DeviceInfo: case Method::DirtyRing: return !scalars && !input && output==24;
        case Method::APIProperty: return !scalars && input==16;
        case Method::Caps: return true; // Intel extension, parent decides availability.
        case Method::PageOff: return !scalars && input==8 && !output;
        case Method::ResourceInfo: return scalars==1 && !input && output;
        case Method::Group: case Method::SharedInfo: return !scalars && !input && output==16;
        case Method::DirtyCommands: return !scalars && !input && !output;
        case Method::FenceMemory: return !scalars && input==8 && output==8;
        case Method::DestroyEvent: return scalars==1 && !input && !output;
        case Method::BulkPurgeable: return !scalars && input && output;
        case Method::Priority: return !scalars && input==12 && !output;
        case Method::QoS: return !scalars && input==4 && !output;
        case Method::QueueInfo: return !scalars && input==1028 && output==8;
        case Method::Config: case Method::Name:
            return !scalars && !input && output == 64;
        case Method::NewResource:
            return !scalars && input && output;
        case Method::DeleteResource: case Method::DestroyShmem:
            return scalars == 1 && !input && !output;
        case Method::CreateShmem:
            return scalars == 1 && !input && output == 16;
        case Method::Notify:
            return !scalars && !input && !output;
        case Method::Submit:
            return !scalars && input && !output;
        default: return false;
    }
}

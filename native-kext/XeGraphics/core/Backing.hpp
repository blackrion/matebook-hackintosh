// SPDX-License-Identifier: MIT
#pragma once
#include "Lifecycle.hpp"
namespace xe {
// One prepared contiguous range or page-wise import. A failed deletion
// (GPU still running) keeps the descriptor pinned until queue cancellation.
class Backing {
    AddressSpace *owner = nullptr;
    void *descriptor = nullptr;
    void (*finish)(void *) = nullptr;
    uint32_t id = 0;
public:
    Backing() = default;
    Backing(const Backing &) = delete;
    bool bind(AddressSpace &space, uint64_t va, unsigned bytes, void *d,
              uint64_t (*prepare)(void *, unsigned), void (*complete)(void *), uint32_t &out) {
        out = 0;
        if (descriptor || !d || !prepare || !complete || !bytes) return false;
        auto pa = prepare(d, bytes);
        if (!pa) return false;
        if (!space.bind(va, pa, bytes, id)) { complete(d); return false; }
        owner = &space;
        descriptor = d;
        finish = complete;
        out = id;
        return true;
    }
    // Takes one pin even on failure. The descriptor can be discontiguous.
    bool import(AddressSpace &space, uint64_t va, unsigned bytes, void *d,
                uint64_t (*page)(void *, unsigned), void (*complete)(void *), uint32_t &out,
                profile::Program kind=profile::Data) {
        out = 0;
        bool ok=!descriptor && (kind==profile::Data ? space.importPages(va,bytes,d,page,id) :
            kind==profile::State ? bytes==4096 && space.importState(va,d,page,id) :
            va==profile::code && bytes==(kind==profile::Triangle ? 12288u:kind==profile::VecAdd ? 4096u:8192u) &&
            space.importProgram(kind,d,page,id));
        if (!ok) { complete(d); return false; }
        owner = &space;
        descriptor = d;
        finish = complete;
        out = id;
        return true;
    }
    bool remove(AddressSpace &space, uint32_t handle) {
        if (&space != owner || !descriptor || handle != id || !space.remove(id)) return false;
        afterUnmap();
        return true;
    }
    bool close(AddressSpace &space, Graphics &gpu) {
        if ((owner && owner != &space) || !space.close(gpu)) return false;
        afterUnmap();
        return true;
    }
private:
    void afterUnmap() {
        if (descriptor) finish(descriptor);
        owner = nullptr;
        descriptor = nullptr;
        id = 0;
    }
};
}

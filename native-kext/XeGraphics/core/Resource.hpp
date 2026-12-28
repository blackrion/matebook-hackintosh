// SPDX-License-Identifier: MIT
#pragma once
#include "Backing.hpp"
#include "Scheduler.hpp"

namespace xe {
// Family2 serializes these calls. Each slot owns one mapping and supports nested prepare.
// A submit holds an independent reference until the GPU stamp or GT reset.
struct Pages {
    void *descriptor;
    bool (*pin)(void *, unsigned);
    uint64_t (*page)(void *, unsigned);
    void (*drop)(void *);
};
class Resource {
    Backing binding;
    AddressSpace *space = nullptr;
    void *object = nullptr;
    unsigned depth = 0;
    uint32_t id = 0;
    uint64_t address = 0;
    unsigned length = 0, proof = 0;
    void *descriptor = nullptr;
public:
    unsigned profileMask() const { return proof; }
    bool prepare(AddressSpace &as, void *key, uint64_t va, unsigned bytes, Pages pages,
                 profile::Program kind=profile::Data,unsigned mask=0) {
        if (!key || (object && (!depth || key != object || space != &as ||
            address != va || length != bytes || pages.descriptor != descriptor)) || depth == ~0u) return false;
        if (!object) {
            if (!pages.pin || !pages.page || !pages.drop || !pages.descriptor ||
                !pages.pin(pages.descriptor, bytes)) return false;
            if (!binding.import(as, va, bytes, pages.descriptor, pages.page, pages.drop, id, kind))
                return false;
            object = key;
            address = va;
            length = bytes;
            proof = mask;
            descriptor = pages.descriptor;
            space = &as;
        }
        ++depth;
        return true;
    }
    void *prepared(uint64_t va) const { return depth && va == address ? object : nullptr; }
    uint32_t handle(void *key) const { return key == object && depth ? id : 0; }
    bool submit(Graphics &gpu, void *key, const void *begin, const void *end, void *ctx, Stage stage) {
        if (!handle(key) || uintptr_t(end)<uintptr_t(begin)) return admission.reject(Admission::bounds);
        return space->dispatch(gpu,id,begin,uintptr_t(end)-uintptr_t(begin),ctx,stage);
    }
    bool complete(void *key) {
        if (!depth || object != key) return false;
        --depth;
        reap();
        return true;
    }
    void reap() {
        if (!depth && object && binding.remove(*space, id)) clear();
    }
    bool close(AddressSpace &as, Graphics &gpu) {
        if (!binding.close(as, gpu)) return false;
        clear();
        return true;
    }
private:
    void clear() { depth = id = length = proof = 0; address = 0; descriptor = object = nullptr; space = nullptr; }
};
}

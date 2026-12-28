// SPDX-License-Identifier: MIT
#pragma once

namespace flmh {
// One serialized writer per device. handleReport consumes input synchronously.
template<unsigned Capacity> struct InputBuffer {
    IOBufferMemoryDescriptor *memory=nullptr;
    bool prepare() {
        if (!memory) {
            static const uint8_t zero[Capacity]{};
            memory=IOBufferMemoryDescriptor::withBytes(zero,Capacity,kIODirectionNone);
        }
        return memory!=nullptr;
    }
    template<class Device> bool submit(Device *device,const uint8_t *data,unsigned size) {
        if (!memory || size>Capacity) return false;
        memory->setLength(size);
        return memory->writeBytes(0,data,size)==size &&
               device->handleReport(memory,kIOHIDReportTypeInput)==kIOReturnSuccess;
    }
    void clear() { OSSafeReleaseNULL(memory); }
};
}

// SPDX-License-Identifier: MIT
#pragma once
// Exercise the production ACPI parser, including ownership of replies on errors.
namespace firmware {
using UInt64=unsigned long long;
constexpr int kIOReturnTimeout=-3;
enum Fault { Normal, MissingMethod, WrongType, TimedOut };
inline Fault fault=Normal;
struct OSObject {
    static inline int live=0;
    OSObject() { ++live; }
    virtual ~OSObject() { --live; }
    void release() { delete this; }
};
struct OSData : OSObject {
    unsigned char bytes[32]{};
    unsigned length=0;
    static OSData *withBytes(const void *data,unsigned n) {
        auto b=new OSData;
        assert(n<=sizeof(b->bytes));
        memcpy(b->bytes,data,n);
        b->length=n;
        return b;
    }
    unsigned getLength() const { return length; }
    const void *getBytesNoCopy() const { return bytes; }
};
struct OSNumber : OSObject {
    UInt64 value=0;
    static OSNumber *withNumber(UInt64 n,unsigned) {
        auto obj=new OSNumber;
        obj->value=n;
        return obj;
    }
    UInt64 unsigned64BitValue() const { return value; }
};
struct OSArray : OSObject {
    OSObject *item;
    explicit OSArray(OSObject *obj):item(obj) {}
    ~OSArray() override { item->release(); }
    unsigned getCount() const { return 1; }
    OSObject *getObject(unsigned i) { assert(!i); return item; }
};
struct IORegistryEntry : OSObject {
    static IORegistryEntry *fromPath(const char *);
};
struct IOACPIPlatformDevice : IORegistryEntry {
    bool bat=false;
    OSObject *copyProperty(const char *) { return OSData::withBytes(bat?"PNP0C0A":"PNP0C14",8); }
    int validateObject(const char *) { return fault==MissingMethod ? -1 : 0; }
    int evaluateObject(const char *method,OSObject **reply,OSObject **,unsigned) {
        if (fault==Normal && bat)
            *reply=new OSArray(OSNumber::withNumber(!strcmp(method,"CBIS") ? 0x810000 : 2981,32));
        else *reply=new OSObject;
        return fault==TimedOut ? kIOReturnTimeout : 0;
    }
};
inline IORegistryEntry *IORegistryEntry::fromPath(const char *path) {
    auto d=new IOACPIPlatformDevice;
    d->bat=strstr(path,"BAT0")!=nullptr;
    return d;
}
#include "Acpi.hpp"
}

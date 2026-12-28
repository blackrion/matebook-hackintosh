// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSContainers.h>

struct Acpi {
    static IOACPIPlatformDevice *open(const char *path, const char *hid) {
        IORegistryEntry *entry=IORegistryEntry::fromPath(path);
        auto device=OSDynamicCast(IOACPIPlatformDevice,entry);
        OSObject *name=device ? device->copyProperty("name") : nullptr;
        auto bytes=OSDynamicCast(OSData,name);
        bool ok=bytes && bytes->getLength()==8 && !memcmp(bytes->getBytesNoCopy(),hid,8);
        if (name) name->release();
        if (!ok && entry) entry->release();
        return ok ? device : nullptr;
    }
    static UInt64 number(IOACPIPlatformDevice *device, const char *method) {
        OSObject *reply=nullptr;
        UInt64 value=0;
        if (device->validateObject(method)==kIOReturnSuccess &&
            device->evaluateObject(method,&reply)==kIOReturnSuccess) {
            auto a=OSDynamicCast(OSArray,reply);
            auto n=a && a->getCount()==1 ? OSDynamicCast(OSNumber,a->getObject(0)) : nullptr;
            if (n) value=n->unsigned64BitValue();
        }
        if (reply) reply->release();
        return value;
    }
    UInt64 battery() {
        auto bat=open("IOACPIPlane:/_SB/PC00/LPCB@1f0000/HWEC/BAT0","PNP0C0A");
        if (!bat) return 0;
        UInt64 dk=number(bat,"CBIS")==0x810000 ? number(bat,"CBSS") : 0;
        bat->release();
        return dk;
    }
    bool wmaa(unsigned op, unsigned arg, unsigned char *out, unsigned size) {
        auto dev=open("IOACPIPlane:/_SB/WMI1","PNP0C14");
        if (!dev) return false;
        unsigned char request[32]={2,(unsigned char)op,(unsigned char)arg};
        OSObject *args[]={OSNumber::withNumber(0ULL,32),OSNumber::withNumber(1ULL,32),
                          OSData::withBytes(request,sizeof(request))};
        OSObject *result=nullptr;
        bool ok=false;
        if (args[0] && args[1] && args[2] && dev->validateObject("WMAA")==kIOReturnSuccess &&
            dev->evaluateObject("WMAA",&result,args,3)==kIOReturnSuccess) {
            auto pair=OSDynamicCast(OSArray,result);
            auto buffer=pair && pair->getCount()==2 ? OSDynamicCast(OSData,pair->getObject(1))
                                                    : (op==8 ? OSDynamicCast(OSData,result) : nullptr);
            if (buffer && buffer->getLength()>=size) {
                memcpy(out,buffer->getBytesNoCopy(),size);
                ok=true;
            }
        }
        if (result) result->release();
        for (auto argObj:args) if (argObj) argObj->release();
        dev->release();
        return ok;
    }
};

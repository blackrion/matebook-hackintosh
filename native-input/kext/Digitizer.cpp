// SPDX-License-Identifier: MIT
#include <libkern/c++/OSObject.h>
#include <mach/mach_time.h>
#include "../core/Digitizer.hpp"

// Opaque x86_64 ABI calls. No guessed private class layouts or vtable slots.
class IOHIDEventService;
namespace {
using Event=OSObject;
extern "C" Event *digitizer(uint64_t,unsigned,unsigned,bool,unsigned,int,int,int,int,int,int,unsigned)
    asm("__ZN10IOHIDEvent14digitizerEventEyjjbjiiiiiij");
extern "C" void integer(Event *,unsigned,int,unsigned)
    asm("__ZN10IOHIDEvent15setIntegerValueEjij");
extern "C" void appendChild(Event *,Event *) asm("__ZN10IOHIDEvent11appendChildEPS_");
extern "C" void dispatchEvent(IOHIDEventService *,Event *,unsigned)
    asm("__ZN17IOHIDEventService13dispatchEventEP10IOHIDEventj");

struct Native {
    IOHIDEventService *service;
    Event *create(uint64_t time,unsigned index,unsigned type,bool range,unsigned buttons,int x,int y) {
        return digitizer(time,index,type,range,buttons,x,y,0,0,0,0,0);
    }
    void field(Event *e,unsigned key,int value) { integer(e,key,value,0); }
    void append(Event *e,Event *child) { appendChild(e,child); }
    void dispatch(Event *e) { dispatchEvent(service,e,0); }
    void drop(Event *e) { e->release(); }
};
}

bool emitDigitizer(void *service,const flmh::Collection &frame) {
    if (!service) return false;
    Native api{static_cast<IOHIDEventService *>(service)};
    return flmh::dispatchCollection(api,frame,mach_absolute_time());
}

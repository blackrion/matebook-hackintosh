// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Stamp.hpp"
#include "../XeFramebuffer/core/Callbacks.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    xe::Stamp stamp;
    assert(!stamp.advance(1));
    stamp.start(0xfffffffe);
    assert(stamp.advance(0xffffffff) && stamp.advance(0) && !stamp.advance(0));
    assert(!stamp.advance(0xffffffff) && !stamp.advance(0x80000000));
    stamp.stop();
    assert(!stamp.advance(1));

    xe::VBlankCallback<unsigned> cb;
    unsigned count = 0, step = 2;
    auto proc = [](unsigned *p, void *r) { *p += *static_cast<unsigned *>(r); };
    assert(!cb.install(nullptr, &count, &step));
    auto id = cb.install(proc, &count, &step);
    assert(id && !cb.install(proc, &count, &step));
    cb.deliver();
    assert(cb.enable(id, false));
    cb.deliver();
    assert(count == 2 && cb.enable(id, true));
    cb.deliver();
    assert(cb.remove(id) && !cb.remove(id));
    cb.deliver();
    assert(count == 4 && cb.install(proc, &count, &step) != id && !cb.enable(id, false));
    cb.clear();
    cb.deliver();
    assert(count == 4);

    xe::Control ctrl;
    unsigned char data[221];
    memset(data, 0xcc, sizeof(data));
    unsigned long size = sizeof(data);
    assert(ctrl.query(1,0,data,&size) == ctrl.Offline);
    ctrl.setOnline(true);
    assert(ctrl.query(2,0,data,&size) == ctrl.Unsupported);
    assert(ctrl.query(1,1,data,&size) == ctrl.Invalid);
    assert(ctrl.query(1,0,nullptr,&size) == ctrl.Invalid);
    assert(ctrl.query(1,0,data,nullptr) == ctrl.Invalid);
    size = 43;
    assert(ctrl.query(1,0,data,&size) == ctrl.Invalid && data[0] == 0xcc);
    size = sizeof(data);
    assert(ctrl.query(1,0,data,&size) == ctrl.Success && size == 44);
    assert(!strcmp(reinterpret_cast<char *>(data+4),"XeFramebuffer"));
    assert(data[36] == 0x86 && data[37] == 0x80 && data[40] == 1 && data[44] == 0xcc);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Invalid);
    size = sizeof(data);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Success && size == 220);
    assert(data[40] == 2 && data[44] == 3 && data[48] == 1 && data[220] == 0xcc);
    uint32_t port[4]={1,42,42,42};
    size=11;
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Invalid && port[1]==42);
    size=16;
    assert(ctrl.query(0x925,3,port,&size,port)==ctrl.Invalid);
    assert(ctrl.query(0x925,4,port,&size)==ctrl.Invalid);
    port[0]=2;
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Unsupported && port[2]==42);
    port[0]=1;
    assert(ctrl.query(0x925,12,port,&size,port)==ctrl.Success && size==12);
    assert(port[0]==1 && !port[1] && port[2]==1 && port[3]==42);
    assert(ctrl.query(0x941,4,port,&size,port)==ctrl.Invalid && port[3]==42);
    size=16;
    assert(ctrl.query(0x941,4,port,&size,port)==ctrl.Success && size==16);
    assert(port[0]==1 && !port[1] && port[2]==0x0101001a && port[3]==13);
    assert(ctrl.query(0x921,4,port,&size,port)==ctrl.Unsupported);
    ctrl.setOnline(false);
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Offline);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Offline);
    puts("Stamp wrap, VBlank cancellation and AGDC bounds passed");
}

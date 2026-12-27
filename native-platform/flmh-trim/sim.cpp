// SPDX-License-Identifier: MIT
#include "Policy.hpp"
#include <cassert>
using namespace flmh;
void simulateService();
int main() {
    simulateService();
    Policy p;
    constexpr Topology board{4,8,16};
    assert(!p.select(Profile::AC,0,255) && !p.rollback());
    assert(!p.wake({5,8,16},true) && !p.wake({4,7,16},true));
    assert(!p.wake({4,8,15},true) && !p.wake(board,false));
    assert(p.wake(board,true) && p.epp()==48);
    assert(p.select(Profile::Battery,128,128) && p.epp()==128);
    assert(!p.select(Profile::Interactive,33,255));
    assert(!p.select(Profile::AC,0,256));
    assert(!p.select(Profile::AC,50,20));
    assert(!p.select(static_cast<Profile>(99),0,255) && p.epp()==128);
    assert(p.rollback() && p.epp()==48 && !p.rollback());
    for (int i=0; i<100; ++i) {
        assert(p.select(Profile::Interactive,0,255) && p.epp()==32);
        assert(p.select(Profile::Battery,0,255));
        assert(p.rollback() && p.epp()==32);
        assert(p.select(Profile::AC,0,255));
        p.sleep();
        p.sleep();
        assert(p.epp()==Policy::invalid && !p.rollback());
        assert(!p.select(Profile::Battery,0,255));
        assert(!p.wake(board,false) && p.epp()==Policy::invalid);
        assert(p.wake(board,true) && p.epp()==48 && !p.rollback());
    }
}

#include "FLMHPlatformNative.cpp"
void simulateService() {
    IOService board;
    FLMHPlatformNative service;
    assert(!service.start(nullptr));
    const unsigned inputs[] = {4,8,16,1,0};
    for (unsigned i=0; i<5; ++i) board.numbers[i].value = inputs[i];
#if FLMH_NATIVE_ALLOW_START
    board.numbers[0].value += 1ULL << 32;
    assert(!service.start(&board));
    board.numbers[0].value = 4;
    service.failPM = true;
    assert(!service.start(&board) && !service.pm && !service.provider && !service.valid);
    service.failPM = false;
    assert(service.start(&board) && service.pm && service.valid && service.proposed==48);
    assert(service.setPowerState(2,&service)==kIOReturnBadArgument);
    assert(service.setPowerState(0,&board)==kIOReturnBadArgument);
    for (unsigned i=0; i<100; ++i) {
        assert(service.setPowerState(0,&service)==IOPMAckImplied && !service.valid);
        board.numbers[4].value = i%3;
        assert(service.setPowerState(1,&service)==IOPMAckImplied && service.valid);
        assert(service.proposed==Policy::target(static_cast<Profile>(i%3)));
    }
    board.numbers[3].value = 0;
    assert(service.setPowerState(1,&service)==IOPMAckImplied && !service.valid);
    board.numbers[3].value = 1;
    board.numbers[4].value = 3;
    assert(service.setPowerState(1,&service)==IOPMAckImplied && !service.valid);
    service.stop(&board);
#else
    assert(!service.start(&board));
#endif
    assert(!service.pm && !service.valid && !service.provider);
    for (auto &number : board.numbers) assert(!number.references);
}

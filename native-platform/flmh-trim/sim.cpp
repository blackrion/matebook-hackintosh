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
#include <thread>
void simulateService() {
    IOService board;
    FLMHPlatformNative service;
    assert(!service.start(nullptr));
#if FLMH_NATIVE_ALLOW_START
    Board<Acpi> b;
    constexpr auto invalid=Board<Acpi>::unknown;
    assert(!b.set(1));
    b.wake();
    assert(b.temperature==2981 && b.rpm[0]==0 && b.rpm[1]==0x1234 && b.level==1);
    assert(!b.set(3) && !b.set(invalid) && !b.io.writes);
    for (unsigned i=0;i<100;++i) {
        unsigned wanted=1+i%2;
        assert(b.set(wanted));
        b.sleep();
        b.sleep();
        assert(!b.set(0) && b.temperature==invalid && b.level==invalid);
        b.io.percent=0;
        b.wake();
        assert(b.level==wanted && !b.restoreFailed);
        b.io.dk=i%2 ? 2330 : 3732;
        b.io.fail=8;
        b.sample();
        assert(b.temperature==invalid && b.rpm[0]==invalid && b.rpm[1]==invalid);
        b.io.fail=6;
        unsigned before=b.io.writes;
        assert(!b.set(0) && b.level==invalid);
        b.sleep();
        b.io.fail=0;
        b.io.percent=0;
        b.wake();
        assert(!b.level && b.io.writes==before);
        b.io.percent=99;
        assert(!b.set(2) && b.io.writes==before);
        b.io.percent=0;
        b.io.mismatch=true;
        assert(!b.set(1) && !b.level);
        b.io.mismatch=false;
        b.io.status=true;
        assert(!b.set(1) && b.level==invalid);
        b.io.status=false;
        b.sample(); // Last confirmed value before the PM callback.
        b.sleep();
        b.io.percent=100;
        b.io.fail=7;
        b.wake();
        assert(b.restoreFailed && b.level==invalid);
        b.io.fail=0;
        b.wake();
        b.sample();
        assert(b.level==2 && b.io.writes==before+1);
    }
    board.battery.value="wrong";
    assert(!service.start(&board));
    board.battery.value="FLMH-BAT";
    FLMHPlatformNative failed;
    failed.failPM=true;
    assert(!failed.start(&board) && !failed.pm && !failed.provider);
    assert(static_cast<IOService &>(failed).diag.at("failure")&PlatformDiag::Startup);
    assert(firmware::Acpi{}.battery()==2981 && !firmware::OSObject::live);
    FLMHPlatformNative cold;
    auto &d=static_cast<IOService &>(cold).diag;
    auto notify=[&]{ cold.message(kIOMessageServicePropertyChange,&board,nullptr); };
    cold.backend.writable=false; // Actual 25G342 KPI constraints.
    board.known=false;
    cold.delay=true;
    assert(cold.start(&board) && !cold.valid && cold.busy);
    assert(d.at("failure")==unsigned(PlatformDiag::UnknownPower|PlatformDiag::Pending));
    board.known=true;
    cold.backend.disabled=4;
    notify();
    assert(!cold.valid && !d.at("hwp_enabled") && d.at("core_topology")==0x040810);
    assert(d.at("cpuid_model")==0xaa && (d.at("failure")&15)==Hardware<Intel>::Probe);
    cold.backend.disabled=99;
    cold.backend.badCpu=0;
    for (unsigned reg:{enable,capabilities,request}) {
        cold.backend.failRead=reg;
        notify();
        assert(!cold.valid && d.at("epp_after")==256 && !cold.backend.writes);
    }
    cold.backend.failRead=0;
    cold.backend.caps=~0ULL;
    notify();
    assert((d.at("failure")&15)==Hardware<Intel>::Probe);
    cold.backend.caps=0x040d2039;
    cold.backend.values[0]=~0ULL;
    notify();
    assert(d.at("epp_before")==256);
    cold.backend.values[0]=Intel::initial(0);
    cold.backend.status=~0ULL;
    notify();
    assert(d.at("pkg_temp_c")==256 && (d.at("failure")&15)==Hardware<Intel>::ReadOnly);
    cold.backend.status=0x00190000;
    cold.drain();
    cold.delay=false;
    notify();
    assert(d.at("pkg_temp_c")==85 && d.at("epp_before")==80 && d.at("epp_after")==80);
    unsigned count=cold.publications;
    for (int i=0;i<100;++i) notify();
    assert(count==cold.publications && !cold.backend.writes);
    for (unsigned i=0;i<100;++i) {
        cold.setPowerState(0,&cold);
        cold.setPowerState(0,&cold);
        firmware::fault=static_cast<firmware::Fault>(1+i%3);
        board.ac.value=i%2;
        cold.setPowerState(1,&cold);
        assert(d.at("step")==PlatformDiag::Wake && d.at("wake_count")==i+1);
        assert(d.at("ac_power")==i%2 && d.at("acpi_error")==(1u<<(i%3)));
        assert(!d.at("acpi_temp_ok") && !d.at("acpi_fan_ok") && !d.at("acpi_kbd_bl_ok"));
        assert(d.at("kbd_bl_level")==invalid && !firmware::OSObject::live);
        firmware::fault=firmware::Normal;
        board.ac.value=!board.ac.value;
        notify();
        assert(d.at("acpi_fan_ok") && d.at("acpi_temp_ok") && d.at("kbd_bl_level")==1);
    }
    board.ac.value=true;
    for (auto &v:cold.backend.values) v=(v&~mask)|(48ULL<<24);
    notify();
    assert(d.at("failure")==PlatformDiag::BacklightRestore);
    cold.setPowerState(0,&cold);
    cold.setPowerState(1,&cold);
    assert(cold.valid && !d.at("failure") && !cold.backend.writes);
    cold.delay=true;
    notify();
    Acpi::hold=true;
    std::thread delayed([&]{ cold.drain(); });
    while (!Acpi::waiting.load()) std::this_thread::yield();
    cold.setPowerState(0,&cold);
    cold.stop(&board);
    Acpi::hold=false;
    delayed.join();
    assert(!cold.busy && d.at("step")==PlatformDiag::Stop && !d.at("acpi_fan_ok"));
    cold.free();
    failed.free();
    assert(service.start(&board) && service.valid && service.appliedValue==48);
    assert(service.thermalDelta==25);
    assert(service.setLevel(2)==0 && service.setLevel(3)==kIOReturnBadArgument);
    assert(service.setPowerState(2,&service)==kIOReturnBadArgument);
    assert(service.setPowerState(0,&board)==kIOReturnBadArgument);
    auto update=[&]{ service.message(kIOPMMessageBatteryStatusHasChanged,&board,nullptr); };
    board.ac.value=false;
    update();
    assert(service.appliedValue==128);
    board.known=false;
    update();
    assert(!service.valid && !service.pending);
    board.known=board.ac.value=service.interactive=true;
    update();
    assert(service.appliedValue==32);
    service.interactive=false;
    update();
    assert(service.appliedValue==48);
    for (unsigned i=0;i<100;++i) {
        assert(service.setPowerState(0,&service)==0 && !service.valid);
        assert(service.setLevel(1)!=0);
        board.ac.value=i%2;
        update();
        assert(!service.valid);
        assert(service.setPowerState(1,&service)==0 && service.valid);
        assert(service.appliedValue==(i%2 ? 48u : 128u));
    }
    std::thread notifications([&]{ for (int i=0;i<100;++i) update(); });
    for (int i=0;i<100;++i) service.setPowerState(i%2,&service);
    notifications.join();
    service.systemWillShutdown(0);
    update();
    assert(!service.valid && !service.pending);
    service.stop(&board);
    service.free();
    Intel io;
    Hardware<Intel> h(io);
    for (unsigned leaf:{0u,1u,6u,7u,26u,31u,0x80000003u}) {
        io.badLeaf=leaf;
        assert(!h.apply(Profile::AC) && !io.writes);
    }
    io.badLeaf=99;
    for (unsigned n:{15u,17u}) {
        io.count=n;
        assert(!h.apply(Profile::AC) && !io.writes);
    }
    io.count=16;
    io.duplicate=2;
    assert(!h.apply(Profile::AC) && !io.writes);
    io.duplicate=99;
    for (unsigned reg:{enable,capabilities,request}) {
        io.failRead=reg;
        assert(!h.apply(Profile::AC) && !io.writes);
    }
    io.failRead=0;
    io.disabled=4;
    assert(!h.apply(Profile::AC) && !io.writes);
    io.disabled=99;
    io.values[5]=1ULL<<42;
    assert(!h.apply(Profile::AC) && !io.writes);
    io.values[5]=Intel::initial(5);
    auto restored=[&]{
        assert(!h.pending());
        for (unsigned i=0;i<16;++i) assert(io.values[i]==Intel::initial(i));
    };
    for (unsigned i=0;i<16;++i) {
        io.fault=i;
        assert(!h.apply(Profile::AC));
        restored();
        io.badWrite=i;
        assert(!h.apply(Profile::Battery));
        restored();
    }
    io.badCpu=0;
    io.failRead=thermal;
    assert(h.apply(Profile::AC) && h.delta==Policy::invalid);
    io.failRead=0;
    assert(h.apply(Profile::Battery) && h.delta==25 && h.measured.valid());
    for (unsigned i=0;i<16;++i) assert((io.values[i]&mask)==(128ULL<<24));
    io.disabled=5;
    assert(!h.apply(Profile::AC) && h.pending());
    io.disabled=99;
    assert(h.restore());
    restored();
    assert(h.apply(Profile::Interactive));
    io.values[2]^=8;
    assert(h.restore() && io.values[2]==(Intel::initial(2)^8));
#else
    assert(!service.start(&board));
#endif
    assert(!service.pm && !service.valid && !service.provider);
}

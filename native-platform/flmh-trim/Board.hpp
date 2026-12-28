// SPDX-License-Identifier: MIT
#pragma once
namespace flmh {
// Serialized by the service. Unknown is distinct from off and a stopped fan.
template<class Transport> struct Board {
    static constexpr unsigned unknown=~0u;
    Transport io{};
    unsigned temperature=unknown, rpm[2]={unknown,unknown}, level=unknown;
    unsigned saved=unknown;
    bool active=false, restoreFailed=false;

    unsigned query() {
        unsigned char data[3]{};
        if (!io.wmaa(6,0,data,3) || data[0] || data[1] ||
            (data[2]!=0 && data[2]!=50 && data[2]!=100)) return unknown;
        return data[2]/50;
    }
    void sample() {
        if (!active) return;
        io.error=0;
        auto dk=io.battery();
        temperature=dk>=2331 && dk<=3731 ? unsigned(dk) : unknown;
        for (unsigned i=0;i<2;++i) {
            unsigned char data[3]{};
            rpm[i]=io.wmaa(8,i,data,3) && !data[0] ? data[1]+256u*data[2] : unknown;
        }
        level=query();
    }
    bool set(unsigned value) { return set(value,[]{ return true; }); }
    template<class Current> bool set(unsigned value,Current current) {
        if (!active || value>2) return false;
        level=query();
        if (level==unknown) return false;
        if (level!=value) {
            unsigned char status=0;
            level=unknown;
            if (!current() || !io.wmaa(7,2*value,&status,1) || status) return false;
            level=query();
        }
        return level==value;
    }
    void sleep() {
        if (!active) return;
        saved=level; // PM must never wait for AML.
        reset();
    }
    void reset() {
        active=false;
        io.error=0;
        temperature=rpm[0]=rpm[1]=level=unknown;
    }
    void wake() { wake([]{ return true; }); }
    template<class Current> void wake(Current current) {
        if (active) return;
        active=true;
        sample();
        // Never replay an unconfirmed request or retry on later notifications.
        restoreFailed=saved!=unknown && (level==unknown || (level!=saved && !set(saved,current)));
        saved=unknown;
    }
};
}

#include "../xe_idle_diag.h"
#include <assert.h>
#include <string.h>

int main() {
    using namespace XeIdle;
    Gets gets{};
    gets.note(GT); gets.note(Media); gets.note(GT); gets.note(GtOnly); gets.note(Engines);
    Snapshot s{};
    unsigned reads = 0;
    auto read = [&](uint32_t reg) -> uint32_t {
        ++reads;
        switch (reg) {
            case 0x138060: return 3;
            case 0x138108: return 0xabc;
            case 0xc60: return 1;
            case 0x138048: assert(s.mtl); return 0x123;
            case 0x380c60: assert(s.mtl); return 6 << 9;
            default: assert(false); return Missing;
        }
    };
    char buf[448];
    auto report = [&] {
        int n = format(buf, sizeof(buf), s, gets);
        assert(n > 0 && (size_t)n == strlen(buf) && !strchr(buf, '\n'));
    };
    s.collect(read, 0x380000);
    s.up = s.suspended = true;
    s.collect(read, 0x380000);
    report();
    assert(!reads && strstr(buf, "fw_gt=-1") && strstr(buf, "rc6_valid=0 mc6_valid=0"));
    s.suspended = false;
    s.collect(read, 0x380000);
    report();
    assert(reads == 3 && strstr(buf, "media_wp1=0x0") && strstr(buf, "rc6=-1 mc6=-1"));
    s.mtl = s.refsValid = true;
    for (unsigned i = 0; i < Count; ++i) s.refs[i] = i;
    s.collect(read, 0x380000);
    report();
    assert(reads == 8 && strstr(buf, "fw_gt=0 fw_media=1 fw_gtonly=2 media_eng=3 fw_gets=2/1/1/1"));
    assert(strstr(buf, "rc6_raw=0xabc mc6_raw=0x123") && strstr(buf, "rc6=1 mc6=1 rc6_valid=1 mc6_valid=1"));
    s.status = 0; s.wp1 = 6 << 9; s.mediaWp1 = 1;
    report(); assert(strstr(buf, "rc6=1 mc6=0"));
    s.collect([](uint32_t) { return Missing; }, 0x380000);
    report(); assert(strstr(buf, "gt_state=-1 rc6=-1 mc6=-1 rc6_valid=0 mc6_valid=0"));
    char tiny[4] = {'x','x','x','x'};
    assert(format(tiny, 3, s, gets) == 2 && !tiny[2] && tiny[3] == 'x');
    assert(!format(nullptr, 0, s, gets));
    puts("PASS: passive Xe idle telemetry");
}

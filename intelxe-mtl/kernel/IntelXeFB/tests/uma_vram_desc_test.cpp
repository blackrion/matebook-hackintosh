#include "../IntelXeUmaDesc.h"
#include <cassert>
#include <cstdio>

using namespace xeuma_desc;
static_assert(NVRM_VRAM_ABI_VERSION == 2 && sizeof(NVRMVramRequest) == 80);
static_assert(NVRM_VRAM_REQ_ALLOW_DISCRETE == 1 && NVRM_VRAM_RES_DISCRETE_DESC == 65536);

static void segments() {
    assert(segmentLength(8192, 0, 123, 4096) == 4096);
    assert(segmentLength(8192, 4096, 9000, 65536) == 4096);
    assert(segmentLength(8192, 8191, 123, ~0ull) == 1);
    assert(segmentLength(8192, 8192, 123, 4096) == 0);
    assert(segmentLength(8192, ~0ull, 123, 4096) == 0);
    assert(segmentLength(8192, 0, 0, 4096) == 0);
    assert(segmentLength(8192, 0, 123, 0) == 0);
    assert(segmentLength(0, 0, 123, 1) == 0);
}

static void aperture() {
    int a = 0, b = 0;
    assert(current(7, 7, true, &a, &a));
    assert(!current(7, 8, true, &a, &a)); // address recycled
    assert(!current(7, 7, true, &a, &b));
    assert(!current(7, 7, true, &a, nullptr));
    assert(!current(7, 7, false, nullptr, &b));
    assert(current(7, 7, false, &a, &b)); // BAR1 wrapper
    assert(!current(7, 8, false, &a, &b));
    assert(!current(0, 0, false, &a, &b));
}

static void lifetime() {
    for (unsigned mask = 0; mask < 8; ++mask) {
        const bool uma = mask & 1, enabled = mask & 2;
        const unsigned flags = (mask & 4) ? NVRM_VRAM_REQ_ALLOW_DISCRETE : 0;
        bool active = requested(uma, enabled, flags), parked = false;
        assert(active == (mask == 7));
        assert(!discrete(flags));
        moveBacking(parked, active);
        assert(!active && parked == (mask == 7));
        assert(reusable(8192, 8192) && reusable(8192, 4096));
        assert(!reusable(8192, 0) && !reusable(8192, 8193));
        // Growth releases the old park with its original type, even after a toggle.
        bool replacement = requested(uma, !enabled, flags);
        assert(discrete(freeFlags(parked)) == (mask == 7));
        assert(discrete(freeFlags(replacement)) == (mask == 5));
        moveBacking(active, parked);
        assert(!parked && active == (mask == 7));
        assert(discrete(freeFlags(active)) == (mask == 7));
    }
}

static void retirement() {
    RetireStats s = {};
    assert(!s.distinct());
    s.arm(17);
    s.done(ownsFlip(true, 8, 7), false, 2, 0);
    s.done(ownsFlip(true, 8, 8), false, 2, 0);
    s.done(ownsFlip(false, 8, 8), true, 2, 0); // duplicate
    s.done(true, true, 2, -1);
    s.done(true, false, 3, 0); // home
    assert(s.armed == 1 && s.stale == 3 && s.live == 1 && !s.late);
    s.arm(17); s.done(true, false, 2, -1);
    s.arm(18); s.done(true, false, 2, -2);
    s.arm(19); s.done(true, false, 2, -3);
    assert(s.distinct() == 3 && s.consecutive == 1);
    assert(s.armed == s.live + s.late + s.abandoned && s.abandoned == 2 && s.late == 1);
    for (unsigned i = 0; i < 8; ++i) s.arm(1 + i % 2);
    assert(s.distinct() == 2 && s.consecutive == 1);
    for (unsigned i = 0; i < 8; ++i) s.arm(10 + i);
    assert(s.distinct() == 8);
    for (unsigned i = 0; i < 8; ++i) s.arm(17);
    assert(s.distinct() == 1 && s.consecutive == 9);
    // Fast VBlank callback completing before arm return counts arm exactly once,
    // and a refused/immediate flip on one head never rolls back another head's retirement.
    RetireStats race = {};
    bool head0Counted = false, head1Counted = false;
    race.armOnce(head0Counted, 21); // fast callback arrived first on head0
    race.done(true, false, 2, 0);
    race.armOnce(head0Counted, 21); // nmxArm post-call idempotent no-op
    (void)head1Counted;             // head1 refused -> never calls armOnce
    assert(race.armed == 1 && race.live == 1 && race.consecutive == 0);
}

int main() {
    segments(); aperture(); lifetime(); retirement();
    std::puts("UMA descriptor and retirement tests passed");
}

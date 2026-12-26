// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "../../../../../kernel/IntelXe/xe_bcs_gen125.h"
#include "../nmx_la08.hpp"

int main() {
    constexpr unsigned la08 = 0x4c413038;
    const XeBcs::Layout raw{};
    // QuartzCore at 2x on the 2880 x 1920 panel (with and without the scroller).
    const unsigned widths[] = {2846, 2848, 2880};
    for (unsigned width : widths)
        assert(nmxLinearLA08(raw, la08, width, 1920, 5888, 11304960));
    assert(nmxLinearLA08(raw, la08, 63, 1, 128, 4096));
    assert(!nmxLinearLA08(raw, 0x32433038, 2880, 1920, 5888, 11304960)); // unrelated 2C08
    assert(!nmxLinearLA08(raw, la08, UINT64_MAX, 1, 128, 4096));
    assert(!nmxLinearLA08(raw, la08, 1, UINT64_MAX, 128, 4096));
    assert(!nmxLinearLA08(raw, la08, 64, 1, 126, 4096));
    assert(!nmxLinearLA08(raw, la08, 64, 1, 129, 4096));
    assert(!nmxLinearLA08(raw, la08, 64, 1, 128, 8192));
    assert(!nmxLinearLA08(raw, la08, 2880, 1920, 5888, 11304959));
    auto tiled = raw;
    tiled.modifier = XeBcs::tile4;
    assert(!nmxLinearLA08(tiled, la08, 2880, 1920, 5888, 11304960));
    const XeBcs::Layout typed = {0, 5888, 2, 2880, 1920, 5888};
    assert(!nmxLinearLA08(typed, la08, 2880, 1920, 5888, 11304960));
    assert(!XeBcs::valid(typed, 11304960, 11304960, 11304960));
    auto partial = raw;
    partial.pitch = 5888;
    assert(!nmxLinearLA08(partial, la08, 2880, 1920, 5888, 11304960));
    puts("LA08: observed byte mirrors accepted, malformed, typed and tiled layouts rejected");
}

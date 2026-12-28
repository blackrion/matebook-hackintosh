// SPDX-License-Identifier: MIT
#include "Display.hpp"
#include "../../XeMTLDriver/Surface.h"

namespace xe {
bool PanelMode::valid() const {
    XeSurfaceLayout layout{rgb10a2 ? XeRGB10A2 : XeBGRA8,1,tile4,w,h,uint64_t(pitch)*h,{{w,h,4,pitch,0}}};
    return xeValidSurface(&layout) && w == width && h == height && (hz == 120 || hz == 60) &&
           ((bpc==10 && rgb10a2) || (bpc==8 && !rgb10a2 && hz==120)) &&
           tile4 && pitch >= width * 4 && !(pitch % 128);
}

bool DisplayPipe::enqueueFlip(const PanelMode &mode, uint64_t id, uint64_t target) {
    if (!mode.valid() || count == 4 || id <= lastID || target <= lastVbl || target <= lastTarget)
        return false;
    ring[(head + count) % 4] = {id, target, false};
    lastID = id;
    lastTarget = target;
    ++count;
    return true;
}

bool DisplayPipe::produced(uint64_t id) {
    for (unsigned i = 0; i < count; ++i) {
        auto &flip = ring[(head + i) % 4];
        if (flip.id == id && !flip.ready) {
            flip.ready = true;
            return true;
        }
    }
    return false;
}

uint64_t DisplayPipe::vblank(uint64_t sequence) {
    if (sequence <= lastVbl) return 0;
    // Count each target once, including gaps and head-of-line blocking.
    for (unsigned i = 0; i < count; ++i) {
        const auto &flip = ring[(head + i) % 4];
        if (flip.target > lastVbl && flip.target <= sequence) {
            if (!flip.ready) ++late;
            if (i || !flip.ready || flip.target < sequence) ++misses;
        }
    }
    lastVbl = sequence;
    const auto &first = ring[head];
    if (!count || !first.ready || first.target > sequence) return 0;
    delayed=first.target<sequence;
    head = (head + 1) % 4;
    --count;
    return first.id;
}
}

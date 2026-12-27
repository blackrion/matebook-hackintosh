// SPDX-License-Identifier: MIT
// Offline only. Synthetic 4 KiB pages and MOCS=2 are test data.
#include "avc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    // Layout comparison only. Neither output is a hardware submission format.
    bool lpm = argc == 2 && !strcmp(argv[1], "--xe-lpm-plus");
    if (argc != 1 && !lpm) return 2;
    uint8_t frame[512];
    size_t size = fread(frame, 1, sizeof frame, stdin);
    assert(size == 411 && !ferror(stdin));
    size_t idr = 3;
    while (idr < size && memcmp(frame + idr - 3, "\0\0\1\x65", 4)) idr++;
    assert(idr < size);
    struct avc_fields f;
    assert(avc_fields_nv12(&f, 16, 16, 64, 16, 0x100001000));
    f.buffers[13] = 0x2000; f.buffers[14] = 1;
    f.buffers[16] = 0x3000; f.buffers[17] = 1;
    const unsigned attrs[] = {3,6,9,12,15,18,51,54,57,60,64};
    for (unsigned i = 0; i < sizeof attrs / sizeof *attrs; i++) f.buffers[attrs[i]] = 2;

    const uint32_t streamout[3] = {0}; // disabled slice-size streamout
    if (lpm) {
        f.surface[3] &= ~3u; // Xe_LPM+ Tilemode LINEAR, no separate TileWalk
        f.buffers[0] = 0x70020042;
    }
    const uint32_t start[] = {0x13000082,0,0,0,0, 0x0e800000,0x03000200, 0x68000100};
    const uint32_t wait[] = {0x68000100};
    const uint32_t indirect[26] = {0x70030018,0x4000,1,2,[8]=2,[13]=2,[18]=2,[23]=2};
    const uint32_t bsp[10] = {0x70040008,0x5000,1,2,0x6000,1,2,[9]=2};
    const uint32_t dpb[27] = {0x71260019};
    uint32_t picid[10] = {0x71250008};
    for (unsigned i = 2; i < 10; i++) picid[i] = UINT32_MAX;
    const uint32_t img[21] = {0x71000013,1,[4]=0x414,0x08000000,[13]=0x10100,0x8000};
    uint32_t qm[18] = {0x70070010};
    for (unsigned i = 2; i < 14; i++) qm[i] = 0x10101010;
    const uint32_t direct[71] = {0x71020045,[33]=2,0x7000,1,2};
    const uint32_t bsd[7] = {0x71280005,(uint32_t)(size-idr),(uint32_t)idr,0,0x88,0x80000003,0};
    const uint32_t end[] = {0x13000003,0,0,0,0,0x05000000};
#define EMIT(a) do { if (fwrite(a, sizeof(a), 1, stdout) != 1) return 1; } while (0)
    EMIT(start); EMIT(f.mode); EMIT(wait); EMIT(f.surface); EMIT(f.buffers);
    if (lpm) EMIT(streamout);
    EMIT(indirect); EMIT(bsp); EMIT(dpb); EMIT(picid); EMIT(img);
    EMIT(qm); qm[1] = 1; EMIT(qm);
    EMIT(direct); EMIT(bsd); EMIT(end);
    return 0;
}

// SPDX-License-Identifier: MIT
// Offline picture fragments only. No batch prologue, BBE, VM or submit path.
// Synthetic 4 KiB pages above 4 GiB. Attribute 2 models index 1, not a policy.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void address(uint32_t *p, unsigned page) {
    p[0] = page << 12;
    p[1] = 1;
}

int main(int argc, char **argv) {
    if ((argc != 2 && argc != 3) || (strcmp(argv[1], "short") && strcmp(argv[1], "long"))) return 2;
    if (argc == 3 && strcmp(argv[2], "internal")) return 2;
    const int long_mode = !strcmp(argv[1], "long");
    const uint32_t wait[] = {0x68000100};
    // Short format always enables ILDB. Long knows disable_deblocking_filter_idc=1.
    const uint32_t mode[5] = {0x70000003, 2 | (long_mode ? (1u<<17)|(1u<<8) : 1u<<9)};
    const uint32_t surface[6] = {0x70010004, 0, (15u<<18)|(15u<<4),
                                 (4u<<28)|(1u<<27)|(63u<<3), 16, 16};
    uint32_t pipe[68] = {0x70020042, [15]=2, [18]=2, [51]=2};
    unsigned dst = long_mode ? 1 : 4;
    address(pipe+dst, 1);
    pipe[dst+2] = 2;
    address(pipe+13, 2); // external intra
    address(pipe+16, 3); // external deblock
    uint32_t indirect[26] = {0x70030018, [3]=2};
    address(indirect+1, 4);
    address(indirect+4, 5); // exclusive upper bound
    uint32_t bsp[10] = {0x70040008, [3]=2, [6]=2};
    address(bsp+1, 5);
    address(bsp+4, 6);
    if (argc == 3) {
        // Intel progressive AVC cache bases in 64-byte units. No external VA or MOCS.
        pipe[13] = 512u << 6;
        pipe[16] = 768u << 6;
        bsp[1] = 0;
        bsp[4] = 256u << 6;
        pipe[14] = pipe[17] = bsp[2] = bsp[5] = 0;
        pipe[15] = pipe[18] = bsp[3] = bsp[6] = 1u << 12;
    }
    const uint32_t dpb[27] = {0x71260019};
    const uint32_t picid[10] = {0x71250008, 1}; // remapping disabled
    const uint32_t img[21] = {0x71000013,1,[4]=0x414,1u<<27,[13]=0x10100,1u<<15};
    uint32_t qm[18] = {0x70070010};
    uint32_t direct[71] = {0x71020045,[33]=2,[36]=2};
    address(direct+34, 7);
    for (unsigned i = 0; i < 16; i++) {
        address(pipe+19+2*i, 1); // no dummy surface, no prior picture
        address(direct+1+2*i, 8); // separate default DMV
    }
    const uint32_t slice[11] = {0x71030009,2,0,(26u<<16)|(1u<<27),0,1u<<16,
                                1u<<19,[9]=(5u<<24)|(1u<<27)|(2u<<28)};
    // Non-Intel entrypoint, one NAL header byte. 20 bits precede mb_type.
    const uint32_t bsd[7] = {0x71280005,390,21,1u<<29,
                             0x88 | (long_mode ? (3u<<16)|4 : 0),0x80000003,0};
    const uint32_t flush[5] = {0x13000002}; // no QWord, final DW is padding
#define EMIT(a) do { if (fwrite(a, sizeof(a), 1, stdout) != 1) return 1; } while (0)
    EMIT(wait); EMIT(mode); EMIT(wait); EMIT(surface); EMIT(pipe);
    EMIT(indirect); EMIT(bsp);
    if (!long_mode) EMIT(dpb);
    EMIT(picid); EMIT(img);
    for (unsigned type = 0; type < 4; type++) {
        qm[1] = type;
        for (unsigned i = 2; i < (type < 2 ? 14u : 18u); i++) qm[i] = 0x10101010;
        EMIT(qm);
    }
    EMIT(direct);
    if (long_mode) EMIT(slice);
    EMIT(bsd); EMIT(flush);
    return fflush(stdout) != 0;
}

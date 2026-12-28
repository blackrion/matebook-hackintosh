// SPDX-License-Identifier: MIT
// Fixed, digest-pinned C1 fixture only. No command submission.
#include "c2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Batch, Intra, Deblock, Stream, Mpc, Mpr, Current, Default, NV12, Post, Fence, Count };
enum { Page = 4096, Words = 315, Frame = 411, Surface = 7, Pipe = 13,
       Ind = Pipe+68, Bsp = Ind+26, Direct = Bsp+10+10+21+72,
       Bsd = Direct+71+11, Flush = Bsd+7 };
_Static_assert(Flush+6 == Words, "C1 command boundaries");

#define REGION(name, page, pages) [name] = {#name, 0x100000000ull + Page*(page), Page*(pages), NULL}
static struct c2_region map[Count] = {
    REGION(Batch,1,1), REGION(Intra,2,1), REGION(Deblock,3,1), REGION(Stream,4,1),
    REGION(Mpc,5,1), REGION(Mpr,6,1), REGION(Current,7,1), REGION(Default,8,1),
    REGION(NV12,9,3), REGION(Post,12,1), REGION(Fence,13,1)
};

static uint64_t addr(const uint32_t *w) {
    return w[0] | ((uint64_t)w[1] << 32);
}

static bool covers(unsigned id, uint64_t base, size_t bytes) {
    return map[id].va == base && bytes <= map[id].bytes;
}

static bool valid(const uint32_t *w, uint64_t fence) {
    for (unsigned i = 0; i < Count; ++i) {
        const struct c2_region *r = map+i;
        if (!r->cpu || !r->va || !r->bytes || ((r->va | r->bytes | (uintptr_t)r->cpu) & 4095) ||
            r->va >= (1ull<<48) || r->bytes > (1ull<<48)-r->va) return false;
        for (unsigned k = 0; k < i; ++k)
            if (r->va < map[k].va + map[k].bytes && map[k].va < r->va + r->bytes) return false;
    }
    const uint32_t *p = w+Pipe, *d = w+Direct, *s = w+Surface;
    if (w != map[Batch].cpu || map[Batch].bytes < Words*4 ||
        s[0] != 0x70010004 || s[2] != ((31u<<18)|(15u<<4)) ||
        s[3] != 0x480003fb || s[4] != 32 || s[5] != 32 ||
        p[0] != 0x70020042 || p[3] != 7 || p[15] != 18 || p[18] != 6 ||
        p[51] != 9 || p[61] || w[Ind] != 0x70030018 || w[Ind+3] != 18 ||
        w[Bsp] != 0x70040008 || w[Bsp+3] != 18 || w[Bsp+6] != 18 ||
        d[0] != 0x71020045 || d[33] != 18 || d[36] != 18 ||
        w[Bsd] != 0x71280005 || w[Bsd+2] != 21 || w[Bsd+1] != Frame-w[Bsd+2] ||
        w[Flush] != 0x13004003 || w[Words-1] != (10u<<23)) return false;

    // One MB. Scratch in cache lines: intra 1, deblock 4, MPC/MPR 2.
    // DMV height rounds to two MBs. MTL pads the last NV12 plane to 64 rows.
    if (!covers(NV12, addr(p+1), 128*(s[4]+64)) ||
        !covers(Intra, addr(p+13), 64) || !covers(Deblock, addr(p+16), 256) ||
        !covers(Stream, addr(w+Ind+1), Frame) ||
        addr(w+Ind+4) != map[Stream].va + map[Stream].bytes ||
        !covers(Mpc, addr(w+Bsp+1), 128) || !covers(Mpr, addr(w+Bsp+4), 128) ||
        !covers(Current, addr(d+34), 128) || !covers(Post, addr(w+Flush+1), 8) ||
        !covers(Fence, fence, 8)) return false;
    for (unsigned i = 0; i < 16; ++i)
        if (!covers(NV12, addr(p+19+2*i), 12288) ||
            !covers(Default, addr(d+1+2*i), 128)) return false;
    return true;
}

static bool selftest(uint32_t *w) {
    uint64_t fence = map[Fence].va;
    if (!valid(w, fence) || valid(w, fence+8)) return false;
    for (unsigned i = 0; i < Count; ++i) {
        size_t size = map[i].bytes;
        map[i].bytes -= Page;
        bool accepted = valid(w, fence);
        map[i].bytes = size;
        if (accepted) return false;
    }
    map[Batch].bytes += Page;
    bool overlap = valid(w, fence);
    map[Batch].bytes -= Page;
    if (overlap) return false;
    const unsigned fields[] = {Pipe+1, Pipe+13, Pipe+16, Ind+1, Ind+4, Bsp+1, Bsp+4,
                               Direct+34, Flush+1, Bsd+1, Surface+4, Surface+5, Pipe+51};
    for (unsigned i = 0; i < sizeof fields/sizeof *fields + 32; ++i) {
        unsigned k = i < 16 ? Pipe+19+2*i : i < 32 ? Direct+1+2*(i-16) : fields[i-32];
        for (unsigned j = 0; j < (i < 32+9 ? 2u : 1u); ++j) {
            w[k+j] ^= j ? 1 : Page;
            bool accepted = valid(w, fence);
            w[k+j] ^= j ? 1 : Page;
            if (accepted) return false;
        }
    }
    return true;
}

static bool read_exact(const char *path, void *out, size_t bytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(out, 1, bytes, f) == bytes && fgetc(f) == EOF && !ferror(f);
    return fclose(f) == 0 && ok;
}

int main(int argc, char **argv) {
    if (argc != 4 || (strcmp(argv[1], "--offline") && strcmp(argv[1], "--bind"))) return 64;
    int result = 1;
    for (unsigned i = 0; i < Count; ++i) {
        if (posix_memalign(&map[i].cpu, Page, map[i].bytes)) goto done;
        memset(map[i].cpu, 0, map[i].bytes);
    }
    uint32_t *w = map[Batch].cpu;
    if (!read_exact(argv[2], w, Words*4) || !read_exact(argv[3], map[Stream].cpu, Frame)) goto done;
    // DDI aligned height 32. Replace C1 no-post flush and its padding with QWord PostSync.
    w[Surface+2] = (31u<<18)|(15u<<4);
    w[Flush] = 0x13004003;
    w[Flush+1] = (uint32_t)map[Post].va;
    w[Flush+2] = map[Post].va >> 32;
    w[Flush+3] = 0x7d55;
    w[Flush+4] = 1;
    if (!selftest(w) || !valid(w, map[Fence].va)) goto done;
    if (!strcmp(argv[1], "--bind") && !c2_bind(map, Count)) goto done;
    puts("C2 PASS 11 regions / 13 pages, 16 refs + 16 DMV, no EXEC");
    result = 0;
done:
    for (unsigned i = 0; i < Count; ++i) free(map[i].cpu);
    return result;
}

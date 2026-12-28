// SPDX-License-Identifier: MIT
#pragma once
static bool verify_msaa(const uint32_t *pixels, bool io, bool tiled) {
    const unsigned dx[] = {3,7,1,5}, dy[] = {1,3,5,7};
    unsigned count[5] = {0}, errors = 0;
    for (int y=0; y<SIDE; y++) for (int x=0; x<SIDE; x++) {
        unsigned hits=0;
        // Screen vertices (32,32), (208,32), (32,160). Work in eighths.
        if (x>=32 && y>=32) for (unsigned s=0; s<4; s++)
            hits += 8*(8*(x-32)+dx[s]) + 11*(8*(y-32)+dy[s]) < 8*8*176;
        uint32_t got = pixels[y*SIDE+x];
        uint32_t want = 0xff000000u | ((255*hits+2)/4)*0x010101u;
        if (got == want) count[hits]++;
        else if (errors++ < 6) fprintf(stderr,"(%d,%d) %08x expected %08x\n",x,y,got,want);
    }
    printf("MSAA4x exact=%u/65536 coverage 0/25/50/75/100%%=%u/%u/%u/%u/%u\n",
           SIDE*SIDE-errors,count[0],count[1],count[2],count[3],count[4]);
    return io && !tiled && !errors && count[0] && count[1] && count[2] && count[3] && count[4] &&
           count[1]+count[2]+count[3]==160;
}

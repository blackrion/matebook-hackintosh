// SPDX-License-Identifier: MIT
#include "compute_live.h"

static void histogram(float *input, float *expected, unsigned groups, unsigned lanes) {
    uint32_t bins[18] = {0};
    for (unsigned i=0; i<groups*lanes; i++) {
        uint32_t key = (i*4051u + 29u) % 8191u;
        memcpy(input+i,&key,sizeof(key));
        bins[key%16]++;
        if (key > bins[16]) bins[16] = key;
        bins[17] += key;
        expected[i] = -99999.0f;
    }
    memcpy(expected,bins,sizeof(bins));
}

int main(int argc, char **argv) {
    if (argc != 2 && !(argc == 3 && !strcmp(argv[1],"--offline"))) return 1;
    return run_compute(argc,argv,NULL,histogram);
}

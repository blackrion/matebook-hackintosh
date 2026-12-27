// SPDX-License-Identifier: MIT
#define NM_SIMDGROUP
#include "compute_live.h"

static void reference(float *a, float *expected, unsigned groups, unsigned width) {
    for (unsigned g = 0; g < groups; g++) {
        float sum = 0;
        for (unsigned j = 0; j < width; j++) {
            unsigned i = g * width + j;
            a[i] = (int)((i * 4051 + 29) % 8191) - 4095;
            sum += a[i];
        }
        // Integer sum and distinct fractional lane tags occupy disjoint bits.
        for (unsigned j = 0; j < width; j++)
            expected[g * width + j] = sum + (j ^ 13) / 32.f;
    }
}

int main(int argc, char **argv) {
    if (argc != 2 && !(argc == 3 && !strcmp(argv[1],"--offline"))) return 1;
    return run_compute(argc,argv,reference,NULL);
}

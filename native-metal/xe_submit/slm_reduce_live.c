// SPDX-License-Identifier: MIT
#include "compute_live.h"

static void reference(float *input, float *expected, unsigned groups, unsigned lanes) {
    // Exact multiples of 1/16. Serial addition is independent of the GPU tree.
    for (unsigned g=0; g<groups; g++) {
        float sum = 0;
        for (unsigned j=0; j<lanes; j++) {
            unsigned i = g*lanes+j;
            input[i] = ((int)((i*4051u + 29u) % 8191u) - 4095) / 16.0f;
            sum += input[i];
        }
        expected[g] = sum;
    }
    for (unsigned i=groups; i<groups*lanes; i++) expected[i] = -99999.0f;
}

int main(int argc, char **argv) {
    if (argc != 2 && !(argc == 3 && !strcmp(argv[1],"--offline"))) return 1;
    return run_compute(argc,argv,reference,NULL);
}

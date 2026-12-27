// SPDX-License-Identifier: MIT
#define NM_ARGBUF
#include "compute_live.h"

int main(int argc, char **argv) {
    if (argc!=2 && !(argc==3 && !strcmp(argv[1],"--offline"))) return 1;
    return run_compute(argc,argv,NULL,NULL);
}

// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <string.h>

int run_array(const char *path, bool offline, bool use_indirect);

int main(int argc, char **argv) {
    bool offline=argc==3 && !strcmp(argv[1],"--offline");
    if (argc!=2 && !offline) return 1;
    return run_array(argv[argc-1],offline,false) || run_array(argv[argc-1],offline,true);
}

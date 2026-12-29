// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/Native.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include "../tools/M1Compiler.inc"

int main(int argc,char **argv) {
    assert(argc==2);
    assert(loadCompiler(argv[1]));
    XeWork work={0};
    assert(!compileM1(XeTimestamp,&work));
    assert(!verifyCompiler(argv[1]));
    puts("M1 bundle AIR -> Xe-LPG vec_add / tri_vs+tri_fs packets and ISA/state exact");
}

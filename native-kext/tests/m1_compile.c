// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/Native.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

static void compare(const char *name,const void *data,size_t bytes) {
    unsigned char expected[12288];
    FILE *f=fopen(name,"rb");
    assert(f && bytes<=sizeof(expected) && fread(expected,1,bytes,f)==bytes);
    assert(fgetc(f)==EOF && !fclose(f) && !memcmp(expected,data,bytes));
}
int main(int argc,char **argv) {
    assert(argc==2);
    void *module=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    assert(module);
    const XeNativeAPI *(*factory)(void)=dlsym(module,"xeNativeAccel");
    assert(factory);
    const XeNativeAPI *api=factory();
    assert(api && api->version==1 && api->run);
    XeWork work={0};
    assert(!api->compile(XeTimestamp,&work));
    assert(api->compile(XeComputeStage,&work));
    compare("build/vector.dw",work.words,4*work.count);
    compare("build/vector.state",work.code,4096);
    assert(api->compile(XeRenderStage,&work));
    compare("build/triangle.dw",work.words,4*work.count);
    compare("build/triangle.state",work.code,12288);
    puts("M1 bundle AIR -> Xe-LPG vec_add / tri_vs+tri_fs packets and ISA/state exact");
}

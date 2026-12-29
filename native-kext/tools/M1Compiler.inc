// SPDX-License-Identifier: MIT
// No user client or GPU is opened by the offline check.
#include "xe_submit/generic_encoder.h"
#include "compiler/air_to_intel.h"
#include "compiler/air_render.h"
#define NM_TWO_LAYERS
#include "xe_submit/render_batch.h"
#include "xe_submit/compute_batch.h"
#define XE_M1_PROBE

static uint64_t address(unsigned index,bool mrt,unsigned target) {
    return BASE + target + index * (mrt ? RT_BYTES : 1u << 24);
}
#include "../XeMTLDriver/NativeCompile.inc"
#undef XE_M1_PROBE

// The probe is single-threaded. Pin one image until process exit so every
// allocation and its disposal use the same compiler, including --stage=all.
static bool loadCompiler(const char *path) {
    if (compiler.nm_metallib_parse) return true;
    void *module=dlopen(path,RTLD_NOW|RTLD_LOCAL|RTLD_FIRST);
    if (!module) { fprintf(stderr,"M1 dlopen %s: %s\n",path,dlerror()); return false; }
    XeM1Compiler loaded={0};
#define RESOLVE(fn) do { \
    loaded.fn=dlsym(module,#fn); \
    if (!loaded.fn) { fprintf(stderr,"M1 missing %s: %s\n",#fn,dlerror()); return false; } \
} while (0);
    XE_M1_COMPILER_FUNCTIONS(RESOLVE);
#undef RESOLVE
    if (dlsym(module,"xeNativeAccel") || dlsym(module,"xeNativeRun")) {
        fputs("M1 expected production plugin, found prototype transport\n",stderr);
        return false;
    }
    compiler=loaded;
    return true;
}
#undef XE_M1_COMPILER_FUNCTIONS

static bool matchesFixture(const char *path,const void *data,size_t size) {
    uint8_t bytes[sizeof(XeWork)];
    FILE *f=fopen(path,"rb");
    if (!f) { perror(path); return false; }
    bool ok=size && size<=sizeof(bytes) && fread(bytes,1,size,f)==size &&
            fgetc(f)==EOF && !ferror(f) && !memcmp(bytes,data,size);
    fclose(f);
    if (!ok) fprintf(stderr,"M1 fixture mismatch: %s\n",path);
    return ok;
}

static int verifyCompiler(const char *path) {
    if (!loadCompiler(path)) return 1;
    for (enum XeStage stage=XeComputeStage;stage<=XeRenderStage;++stage) {
        XeWork work={0};
        bool cs=stage==XeComputeStage;
        if (!compileM1(stage,&work) ||
            !matchesFixture(cs ? "build/vector.dw":"build/triangle.dw",work.words,4*work.count) ||
            !matchesFixture(cs ? "build/vector.state":"build/triangle.state",work.code,cs ? 4096:12288)) return 1;
        printf("M1 production %s: %u dwords, ISA/state exact\n",cs ? "compute":"render",work.count);
    }
    return 0;
}

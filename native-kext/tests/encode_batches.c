// SPDX-License-Identifier: MIT
// Exercise the transport's actual packers before optional MMIO timing instrumentation.
// No device discovery, queue creation or GPU submission.
#include "../XeMTLDriver/XeTransport.c"
#include <assert.h>

static nm_air_module_t load(const char *path,const char *name) {
    static unsigned char data[2][65536];
    unsigned i=!strcmp(name,"vec_add");
    FILE *f=fopen(path,"rb");
    assert(f);
    size_t n=fread(data[i],1,sizeof(data[i]),f);
    assert(feof(f) && !fclose(f));
    nm_metallib_t lib={0};
    nm_air_module_t m={0};
    char err[256]={0};
    assert(nm_metallib_parse(data[i],n,&lib,err,sizeof(err)));
    const nm_metallib_fn_t *fn=nm_metallib_find(&lib,name);
    assert(fn && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err)));
    nm_metallib_dispose(&lib);
    return m;
}

static uint8_t image[BYTES];
static void save(const char *path,size_t bytes,const char *program,unsigned span) {
    if (program) {
        FILE *out=fopen(program,"wb");
        assert(out && fwrite(image+VS_OFFSET,1,span,out)==span && !fclose(out));
    }
    FILE *f=fopen(path,"wb");
    assert(f && bytes && bytes<=VS_OFFSET && !(bytes%4));
    assert(fwrite(image,1,bytes,f)==bytes && !fclose(f));
    memset(image,0,sizeof(image));
}

int main(void) {
    nm_air_module_t v=load("build/tri_render.metallib","tri_vs");
    nm_air_module_t p=load("build/tri_render.metallib","tri_fs");
    nm_air_module_t k=load("build/vec_add.metallib","vec_add");
    nm_render_program r={0};
    nm_intel_cs_binary_t cs={0};
    char err[256]={0};
    assert(nm_compile_render(&v,&p,&r) && r.validated && !r.sampled);
    assert(nm_compile_air_to_intel_cs(&k,32,&cs,err,sizeof(err)) && cs.validated);
    XeDraw draw={.width=SIDE,.height=SIDE};
    assert(r.vs.base.base.program_size<=4096 && r.fs.base.program_size<=4096 && cs.binary_size<=4096);
    memcpy(image+VS_OFFSET,r.vs_code,r.vs.base.base.program_size);
    memcpy(image+FS_OFFSET,r.fs_code,r.fs.base.program_size);
    save("build/triangle.dw",encodeDraw(image,&r,false,&draw),"build/triangle.state",3*4096);
    memcpy(image+VS_OFFSET,cs.binary,cs.binary_size);
    save("build/vector.dw",emit_compute_batch((uint32_t *)image,&cs,BASE+VS_OFFSET,
        address(0,false,RT),address(1,false,RT),address(2,false,RT),BASE+SYNC+8,128,1,0),"build/vector.state",4096);
    save("build/copy.dw",encodeCopy(image,SIDE,false,true),NULL,0);
    nm_render_dispose(&r);
    nm_intel_cs_binary_dispose(&cs);
    nm_air_module_dispose(&v);
    nm_air_module_dispose(&p);
    nm_air_module_dispose(&k);
}

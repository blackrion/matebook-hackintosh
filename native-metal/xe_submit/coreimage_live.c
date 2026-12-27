// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 384
#include "storage_2d.h"
#include "../compiler/isa_cache.h"
#include "../air/direct.h"
#include <CommonCrypto/CommonDigest.h>

// uint width, source row bytes, destination row bytes. Four pixels per
// ushort2 invocation. Leave one group of four at the right and three rows below.
enum { WIDTH = 252, HEIGHT = 253, PITCH = 768, PARAM = 32768 };
_Static_assert(TEX + HEIGHT*PITCH <= RT && WIDTH%4 == 0, "RGB extent");

static uint8_t channel(unsigned x, unsigned y, unsigned c) {
    return (uint8_t)(x*37 + y*13 + c*79 + (x^y)*c);
}

static bool chain;
enum { INTERMEDIATE = TEX + SIDE*SIDE*4 };
_Static_assert(INTERMEDIATE + SIDE*SIDE*4 <= RT, "chain extent");

// The second kernel sees the first pass's RGBA stream in triples. Alpha
// bytes must survive as ordinary input channels, including across pixels.
static unsigned component(unsigned x, unsigned y, unsigned c) {
    if (!chain) return channel(x,y,c);
    unsigned i=3*x+c;
    return i%4==3 ? 255 : channel(i/4,y,i%4);
}

static uint32_t clear_pixel(bool tiled) {
    (void)tiled;
    return SENTINEL;
}

static bool verify(const uint32_t *pixels, bool texture, bool tiled) {
    unsigned bad = 0, guard = 0;
    for (unsigned y=0; y<SIDE; y++) {
        for (unsigned x=0; x<SIDE; x++) {
            bool active = x<WIDTH && y<HEIGHT;
            uint32_t expected = SENTINEL;
            if (active) {
                unsigned r=component(x,y,0), g=component(x,y,1), b=component(x,y,2);
                expected = 0xff000000u | g<<8 | (texture ? r<<16 | b : b<<16 | r);
            }
            uint32_t got = pixels[y*SIDE+x];
            if (got != expected) {
                if (bad+guard < 5) fprintf(stderr,"(%u,%u) got=%08x expected=%08x\n",x,y,got,expected);
                if (active) bad++; else guard++;
            }
        }
    }
    unsigned n = WIDTH*HEIGHT, padding = SIDE*SIDE-n;
    printf("%s exact=%u/%u sentinel=%u/%u total=%u/%u\n",
           texture ? "BGRA8 IOSurface" : "RGBA8 UMA",n-bad,n,padding-guard,padding,
           SIDE*SIDE-bad-guard,SIDE*SIDE);
    return !bad && !guard && !tiled;
}

static bool known_kernel(const nm_metallib_fn_t *fn, bool texture) {
    // Pin the audited Tahoe AIR bodies including the parameter and store layout.
    const char *expected = texture ?
        "7c12ecbdafe1ae517634c5473c6935b3bca05c9dc0a59a593bc2dbfcbc9072c7" :
        "bf4d23eb319dc678497710ee17bf093ed19008b34786542397bbb44f4f1ddb43";
    if (!fn || fn->bitcode_size > UINT32_MAX) return false;
    unsigned char hash[32];
    char hex[65];
    CC_SHA256(fn->bitcode,(CC_LONG)fn->bitcode_size,hash);
    for (unsigned i=0; i<32; i++) snprintf(hex+2*i,3,"%02x",hash[i]);
    return !strcmp(hex,expected);
}

int main(int argc, char **argv) {
    if (argc != 4) return 1;
    chain = !strcmp(argv[1],"chain");
    bool texture = chain || !strcmp(argv[1],"texture");
    if (!texture && strcmp(argv[1],"buffer")) return 1;
    FILE *fp = fopen(argv[3],"rb");
    if (!fp || fseek(fp,0,SEEK_END)) return 1;
    long length = ftell(fp);
    rewind(fp);
    uint8_t *data = length>0 && length<=16*1024*1024 ? malloc(length) : NULL;
    bool read_ok = data && fread(data,length,1,fp)==1;
    fclose(fp);
    nm_metallib_t lib = {0};
    nm_intel_cs_binary_t bin = {0}, first = {0};
    uint8_t *next = NULL;
    nm_isa_cache *cache = nm_isa_open(argv[2]);
    nm_isa_source source;
    char err[256] = {0};
    int status = 1;
    uint8_t *image = calloc(1,BYTES);
    if (!cache || !image || !read_ok || !direct(data,length,&lib)) goto done;
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib,texture ?
        "convert_rgb8_to_rgba8_texture" : "convert_rgb8_to_rgba8_buffer");
    alarm(5);
    if (!known_kernel(fn,texture) || !nm_isa_get(cache,fn,32,&bin,&source,err,sizeof(err))) goto done;
    alarm(0);
    if (!bin.validated || bin.scratch_bytes || bin.push_size || !bin.uses_inline_data ||
        bin.num_buffers != (texture ? 2u : 3u) || bin.binary_size > STATE-VS_OFFSET ||
        bin.prog_offset >= bin.binary_size || bin.local_size[0] != 32 ||
        bin.local_size[1] != 1 || bin.local_size[2] != 1) goto done;
    if (texture && !bind_storage_2d(image)) goto done;
    const uint32_t params[] = {WIDTH,PITCH,SIDE*4,0,WIDTH,SIDE*4,SIDE*4};
    memcpy(image+PARAM,params,sizeof(params));
    for (unsigned y=0; y<HEIGHT; y++)
        for (unsigned x=0; x<WIDTH; x++)
            for (unsigned c=0; c<3; c++) image[TEX+y*PITCH+3*x+c] = channel(x,y,c);
    for (unsigned i=0; i<SIDE*SIDE; i++) ((uint32_t *)(image+RT))[i] = SENTINEL;
    memcpy(image+VS_OFFSET,bin.binary,bin.binary_size);
    size_t bytes = emit_compute_batch((uint32_t *)image,&bin,BASE+VS_OFFSET,BASE+PARAM+(chain ? 16 : 0),
        BASE+(chain ? INTERMEDIATE : TEX),texture ? 0 : BASE+RT,BASE+SYNC+8,SIDE/4/32,HEIGHT,texture ? BASE+STATE : 0);
    if (!bytes || bytes>VS_OFFSET) goto done;
    // Gen125 STATE_BASE_ADDRESS DW15 holds the instruction extent in pages.
    uint32_t extent = ((uint32_t *)image)[GFX125_PIPELINE_SELECT_length + 15];
    if (!(extent & 1) || (extent >> 12) != (bin.binary_size+4095)/4096) goto done;
    printf("instruction pages=%u\n",extent >> 12);
    printf("%s ISA=%uB SIMD%u batch=%zuB source=%s\n",fn->name,bin.binary_size,bin.simd_size,
           bytes,source==NM_DISK ? "disk" : "compile");
    if (chain) {
        const nm_metallib_fn_t *buffer=nm_metallib_find(&lib,"convert_rgb8_to_rgba8_buffer");
        alarm(5);
        if (!known_kernel(buffer,false) || !nm_isa_get(cache,buffer,32,&first,&source,err,sizeof(err)))
            goto done;
        alarm(0);
        if (!first.validated || first.scratch_bytes || first.push_size || !first.uses_inline_data ||
            first.num_buffers!=3 || first.binary_size>STATE-VS_OFFSET || first.prog_offset>=first.binary_size ||
            first.local_size[0]!=32 || first.local_size[1]!=1 || first.local_size[2]!=1) goto done;
        next=malloc(SYNC+4096);
        if (!next) goto done;
        memcpy(next,image,SYNC+4096);
        memset(image,0,SYNC+4096);
        memcpy(image+VS_OFFSET,first.binary,first.binary_size);
        bytes=emit_compute_batch((uint32_t *)image,&first,BASE+VS_OFFSET,BASE+PARAM,
            BASE+TEX,BASE+INTERMEDIATE,BASE+SYNC+8,SIDE/4/32,HEIGHT,0);
        if (!bytes || bytes>VS_OFFSET) goto done;
        printf("CCS0 chain %s %uB -> %s %uB, same VM, pitch=%u\n",
            buffer->name,first.binary_size,fn->name,bin.binary_size,SIDE*4);
    }
    const scene test = {.background=clear_pixel,.verify=verify,.draws=1,
                        .resolve_commands=next,.compute_resolve=chain};
    status = getenv("NM_CI_OFFLINE") ? !audit_passed(audit_loaded_images()) :
             submit(image,texture,false,&test,true);
done:
    if (status) fprintf(stderr,"CoreImage %s failed %s\n",argv[1],err);
    nm_isa_close(cache);
    free(next);
    nm_intel_cs_binary_dispose(&first);
    nm_intel_cs_binary_dispose(&bin);
    nm_metallib_dispose(&lib);
    free(data);
    free(image);
    return status;
}

// SPDX-License-Identifier: MIT
#define NM_GLASS
#define NM_TEXTURE_SIDE 256
#include "edge_glass.h"

// Pin the inspected 25G342 AIR entry and its two constexpr samplers.
static const uint8_t glass_hash[32] = {
    0x9f,0xbf,0x94,0x58,0x35,0xe6,0x56,0xd5,0x82,0x77,0xec,0x1f,0x9b,0x16,0xdb,0x91,
    0xad,0x4e,0xa5,0x28,0x5c,0x82,0x66,0x22,0x6f,0xa9,0x73,0x15,0x4c,0xbe,0xcd,0x23
};

static const uint8_t sdf_hash[32] = {
    0x56,0x9b,0x34,0xfb,0x1f,0xfa,0xe2,0xe2,0x6c,0xf7,0xdd,0x27,0xd4,0x8b,0x65,0xc7,
    0xb1,0xdc,0xaf,0x66,0x3b,0x88,0x1e,0x35,0x2d,0x52,0x2d,0x2c,0xb0,0xe8,0xfb,0x8b
};

static unsigned pass;
static uint32_t first[SIDE*SIDE];

static uint32_t source(unsigned x, unsigned y) {
    return (pass==2 ? 192u : 64u) | ((64+y/2)<<8) | ((64+x/2)<<16) | 0xff000000u;
}

static bool verify(const uint32_t *pixels, bool io, bool tiled) {
    unsigned written=0, changed=0, exact=0;
    for (unsigned i=0; i<SIDE*SIDE; i++) {
        uint32_t c=pixels[i];
        written += c!=SENTINEL && (c&0xffffff) && (c>>24);
        uint32_t rgba=source(i%SIDE,i/SIDE);
        uint32_t expected=(rgba&0xff00ff00u) | ((rgba&255)<<16) | ((rgba>>16)&255);
        exact += c==expected;
        if (!pass) first[i]=c;
        changed += c!=first[i];
    }
    printf("Glass pass=%u written=%u changed=%u exact=%u first=%08x center=%08x last=%08x\n",
           pass,written,changed,exact,pixels[0],pixels[32896],pixels[65535]);
    return io && !tiled && written==SIDE*SIDE && exact==SIDE*SIDE && changed==(pass==2 ? SIDE*SIDE : 0u);
}

// AIR air.struct_type_info, offsets in bytes. Unused effects stay at zero.
typedef struct {
    _Alignas(16) float displacement[4];
    float inner, inner_inv_height, outer, outer_inv_height;
    float thresholds[2], blur_radius, bleed_radius, bleed, bleed_inv_height;
    float shadow, shadow_inv_height, shadow_offset[2], shadow_radius, shadow_inv_radius;
    _Float16 color_matrix[3][3][4];
    float shadow_contribution, shadow_face_opacity;
    _Float16 blur_alpha[4], blur_dist[4], bleed_dist[2], bleed_opacity, face_opacity;
    _Float16 darken[2], shadow_offset_dist, shadow_opacity, refraction_opacity, holding_tone;
    _Float16 sdr_dist[2], clamp_limit, preserve_hue, sdr_white, workaround, complex_refraction;
} glass_uniforms;
_Static_assert(sizeof(glass_uniforms)==224 && offsetof(glass_uniforms,color_matrix)==80 &&
               offsetof(glass_uniforms,face_opacity)==182 && offsetof(glass_uniforms,complex_refraction)==208,
               "GlassBackgroundUniforms ABI");
_Static_assert(BASE+SYNC+4096 <= NM_DUAL_BUFFER_VA(1) && NM_DUAL_BUFFER_VA(6)+2 <= BASE+TEX,
               "Glass constants overlap state or textures");

static void inputs(uint8_t *image, bool analytic) {
    glass_uniforms u = {
        .displacement={1,0,0,1}, .inner_inv_height=1, .outer_inv_height=1,
        .thresholds={0,1}, .blur_radius=1, .bleed_radius=1, .bleed_inv_height=1,
        .shadow_inv_height=1, .shadow_radius=1, .shadow_inv_radius=1,
        .blur_alpha={1,1,1,1}, .blur_dist={1,2,3,4}, .bleed_dist={0,1},
        .face_opacity=1, .refraction_opacity=1, .sdr_dist={0,1}, .clamp_limit=1, .sdr_white=1,
    };
    for (unsigned k=0;k<3;k++)
        for (unsigned j=0;j<3;j++) u.color_matrix[k][j][j]=1;
    uint8_t *uniforms=image+(NM_DUAL_BUFFER_VA(1)-BASE);
    if (analytic) {
        // Mode zero: max(abs(uv)-extent) is negative over the full quad.
        const float sdf[12]={2,2,0,0, 1,0,0,1, 0,0,0,0};
        memcpy(uniforms,sdf,sizeof(sdf));
        uniforms+=sizeof(sdf);
    }
    memcpy(uniforms,&u,sizeof(u));
    *(_Float16 *)(image+(NM_DUAL_BUFFER_VA(6)-BASE))=1;
    for (unsigned y=0;y<SIDE;y++) for (unsigned x=0;x<SIDE;x++) {
        unsigned i=y*SIDE+x;
        ((uint32_t *)(image+TEX))[i]=source(x,y);
        if (analytic) continue;
        _Float16 *sdf=(_Float16 *)(image+UPPER_TEX)+4*i;
        sdf[0]=-1; sdf[1]=0; sdf[2]=0; sdf[3]=1;
    }
}

int main(int argc,char **argv) {
    bool sdf=argc>1 && !strcmp(argv[1],"--sdf");
    if (sdf) { argc--; argv++; }
    bool offline=argc==3 && !strcmp(argv[1],"--offline");
    if (argc!=2 && !offline) return 1;
    const char *qc="/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib";
    nm_air_module_t vs={0},fs={0};
    uint8_t *image=calloc(1,BYTES);
    bool ok=image && decode_stage(argv[argc-1],sdf?"sdf_vs":"glass_vs",&vs,NULL) &&
        decode_stage(qc,sdf?"glass_background_sdf_lph":"glass_background_no_bleed_lph",&fs,sdf?sdf_hash:glass_hash) && fs.arg_count==(sdf?6u:7u) &&
        fs.helper_count==(sdf?4u:1u) && fs.args[0].kind==NM_ARG_POSITION && vs.varying_count==2;
    for (unsigned i=0;ok && i<2;i++) {
        nm_air_arg_t *a=fs.args+3+i, *b=fs.args+(sdf?4:5)+i;
        ok=fs.args[1+i].kind==NM_ARG_VARYING && !strcmp(vs.outputs[i],fs.args[1+i].semantic) &&
           ((sdf && i) || (a->kind==NM_ARG_TEXTURE && a->buffer_index==3+i && !a->writable)) &&
           b->kind==NM_ARG_BUFFER && b->buffer_index==(i ? 6u : 1u) && !b->writable;
        if (!sdf || !i) a->buffer_index=i;
    }
    if (ok) ok=prepare(image,GLASS,&vs,&fs);
    scene test={.background=background,.verify=verify,.draws=1};
    for (pass=0;ok && pass<3 && !offline;pass++) {
        inputs(image,sdf);
        ok=!submit(image,true,false,&test,false);
    }
    nm_air_module_dispose(&vs);
    nm_air_module_dispose(&fs);
    free(image);
    return !ok || !audit_passed(audit_loaded_images());
}

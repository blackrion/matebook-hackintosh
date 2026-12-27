// SPDX-License-Identifier: MIT
#include "../air/direct.h"
#include "../compiler/func_const.h"
#include "image_audit.h"
#include "../compiler/air_to_intel.h"
#include <stdlib.h>
#include <unistd.h>

// MPSCore derives kMPSDeviceIsNonAppleDevice from bit 10 in static_init.
// Check the whole kernel and BRW, without running MPS with synthetic caps.
static bool check_mps(const nm_metallib_fn_t *fn) {
    nm_air_module_t m={0};
    char err[256]={0};
    if (!nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err))) return false;
    nm_func_const_t caps={127,NM_FC_U32,{0}};
    nm_specialization spec={&caps,1};
    m.specialization=&spec;
    nm_intel_cs_binary_t bins[2]={0};
    bool ok=m.constant_count==1 && m.static_init && m.constants[0].index==127;
    for (unsigned i=0; ok && i<2; i++) {
        caps.bits[0]=i<<10;
        ok=nm_compile_air_to_intel_cs(&m,32,bins+i,err,sizeof(err)) && bins[i].validated;
    }
    if (ok) ok=bins[0].binary_size!=bins[1].binary_size ||
        memcmp(bins[0].binary,bins[1].binary,bins[0].binary_size);
    printf("%s caps=0/1024 ISA=%u/%u different=%d %s\n",fn->name,
           bins[0].binary_size,bins[1].binary_size,ok,err);
    for (unsigned i=0; i<2; i++) nm_intel_cs_binary_dispose(bins+i);
    nm_air_module_dispose(&m);
    return ok;
}

// Exercise the declaration -> typed NIR immediate boundary only. Never
// dispatch system kernels with invented resource bindings or dimensions.
static bool check_module(const nm_metallib_fn_t *fn, unsigned *entries) {
    nm_air_module_t m={0};
    char err[256]={0};
    if (!nm_air_bc_constants(fn->bitcode,fn->bitcode_size,&m,err,sizeof(err))) {
        fprintf(stderr,"%s: %s\n",fn->name,err);
        return false;
    }
    nir_shader_compiler_options opts={0};
    nir_builder b=nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,&opts,"fc reflection");
    bool ok=m.constant_count>0;
    for (size_t i=0; ok && i<m.constant_count; i++) {
        const nm_fc_decl *c=m.constants+i;
        if (!c->type || c->initializer>=m.value_count) { ok=false; break; }
        const nm_bc_value_t *v=m.values+c->initializer;
        const char *tag=strstr(v->name,".MTL_FC_INIT_");
        unsigned index;
        if (v->global_as!=2 || !tag || sscanf(tag,".MTL_FC_INIT_%u_",&index)!=1 || index!=c->index) {
            ok=false;
            break;
        }
        nm_func_const_t fc={c->index,c->type,{0}};
        unsigned bits=nm_fc_bits(fc.type), width=nm_fc_width(fc.type);
        if (v->type_id>=m.type_count) { ok=false; break; }
        const nm_bc_type_t *ty=m.types+v->type_id;
        if (ty->kind==NM_TY_VECTOR) {
            if (ty->bits!=width || ty->elem_type>=m.type_count) { ok=false; break; }
            ty=m.types+ty->elem_type;
        } else if (width!=1) { ok=false; break; }
        nm_bc_type_kind_t kind=c->type==NM_FC_HALF ? NM_TY_HALF :
            (c->type==NM_FC_F32 || c->type==NM_FC_FLOAT2 || c->type==NM_FC_FLOAT4) ?
            NM_TY_FLOAT : NM_TY_INT;
        if (ty->kind!=kind || ty->bits!=bits) { ok=false; break; }
        for (unsigned j=0; j<width; j++)
            fc.bits[j]=fc.type==NM_FC_BOOL ? index&1 : (index+j+1)&(UINT64_MAX>>(64-bits));
        nir_def *def=nm_fc_immediate(&b,&fc);
        nir_load_const_instr *imm=nir_def_as_load_const(def);
        ok=imm && def->bit_size==bits && def->num_components==width;
        for (unsigned j=0; ok && j<width; j++)
            ok=nir_const_value_as_uint(imm->value[j],bits)==fc.bits[j];
        (*entries)++;
    }
    if (!ok) fprintf(stderr,"%s invalid function constant\n",fn->name);
    ralloc_free(b.shader);
    nm_air_module_dispose(&m);
    return ok;
}

int main(int argc, char **argv) {
    unsigned modules=0, entries=0, examples=0;
    for (int k=1; k<argc; k++) {
        FILE *fp=fopen(argv[k],"rb");
        if (!fp || fseek(fp,0,SEEK_END)) return 1;
        long size=ftell(fp);
        rewind(fp);
        uint8_t *data=size>0 ? malloc(size) : NULL;
        nm_metallib_t lib={0};
        if (!data || fread(data,1,size,fp)!=(size_t)size || !direct(data,size,&lib)) return 1;
        fclose(fp);
        for (size_t i=0; i<lib.function_count; i++) {
            const nm_metallib_fn_t *fn=lib.functions+i;
            const char marker[]=".MTL_FC_INIT_";
            if (!memmem(fn->bitcode,fn->bitcode_size,marker,sizeof(marker)-1)) continue;
            alarm(15);
            if (!check_module(fn,&entries)) return 1;
            if (!strcmp(fn->name,"reduce_add_int8_int32")) {
                if (!check_mps(fn)) return 1;
                examples++;
            }
            alarm(0);
            modules++;
        }
        nm_metallib_dispose(&lib);
        free(data);
    }
    printf("25G342 FC metadata -> NIR immediates: %u modules, %u constants\n",modules,entries);
    return examples!=1 || modules!=2136 || entries!=8662 || !audit_passed(audit_loaded_images());
}

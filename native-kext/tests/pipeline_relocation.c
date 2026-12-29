// SPDX-License-Identifier: MIT
// Compile a real vector shader once and inspect the commands and relocated
// instructions written to different arenas. No GPU or driver installation.
#include "xe_submit/generic_encoder.h"
#include "air/metallib.h"
#include "../build/m1_air.inc"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    char msg[256]={};
    nm_metallib_t lib={};
    nm_air_module_t cs={};
    assert(nm_metallib_parse(m1_vector,sizeof(m1_vector),&lib,msg,sizeof(msg)));
    const nm_metallib_fn_t *fn=lib.functions;
    assert(nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&cs,msg,sizeof(msg)));
    cs.max_work_group_size=32;
    nm_pipeline p={},d={};
    assert(nm_link_relocatable(&p,&cs,NULL,NULL,false,false,64)==NM_RANGE);
    nm_pipeline_free(&p);
    assert(nm_link_relocatable(&p,&cs,NULL,NULL,false,false,32)==NM_OK);
    assert(p.cs.local_size[0]==32 && p.reflection.max_threads==32);
    const struct nm_table_relocs *t=&p.table_relocs[NM_AIR_STAGE_KERNEL];
    assert(t->count>=2 && t->entries);
    uint64_t arena[0x7000/8];
    uint8_t saved[8192];
    assert(p.cs.binary_size<=sizeof(saved));
    memcpy(saved,p.cs.binary,p.cs.binary_size);
    nm_range live[]={{0x200000,0x10000},{0x220000,0x10000},{0x240000,0x10000}};
    nm_va vm={.end=1ull<<48,.live=live,.count=3,.capacity=3};
    nm_bindings bind={.vm=&vm,.groups={4,1,1}};
    memcpy(bind.stages[NM_AIR_STAGE_KERNEL].buffers,live,sizeof(live));
    assert(nm_rebase_dispatch(&d,&p,0)==NM_RANGE);
    assert(nm_rebase_dispatch(&d,&p,0x1008)==NM_RANGE);
    for (unsigned i=0;i<1000;i++) {
        // Change both words, including a carry into the upper address word.
        vm.base=0x1000ffffb000ull+0x100001000ull*i;
        assert(nm_rebase_dispatch(&d,&p,vm.base)==NM_OK);
        size_t n=0;
        assert(nm_encode(&d,&bind,arena,sizeof(arena),&n)==NM_OK);
        assert(n>0 && n<=4096 && d.cs.binary==p.cs.binary);
        assert(!memcmp(saved,p.cs.binary,p.cs.binary_size));
        bool lo=false,hi=false;
        for (unsigned j=0;j<t->count;j++) {
            const struct intel_shader_reloc *r=t->entries+j;
            // BRW gen_update_reloc_imm writes dword 3 of an uncompacted MOV.
            assert(r->type==INTEL_SHADER_RELOC_TYPE_MOV_IMM && r->offset+16<=p.cs.binary_size);
            uint32_t actual;
            memcpy(&actual,(uint8_t *)arena+0x1000+r->offset+12,4);
            uint64_t address=vm.base+0x5200;
            uint32_t expected=(uint32_t)(r->id==NM_TABLE_LOW ? address : address>>32)+r->delta;
            assert(actual==expected);
            lo|=r->id==NM_TABLE_LOW;
            hi|=r->id==NM_TABLE_HIGH;
        }
        assert(lo && hi);
    }
    nm_pipeline_free(&p);
    nm_air_module_dispose(&cs);
    nm_metallib_dispose(&lib);
    puts("1000 dynamic VA dispatches, both BRW MOV relocations and immutable source verified");
    return 0;
}

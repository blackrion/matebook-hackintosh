// SPDX-License-Identifier: MIT
#pragma once

// AIR 16x16 fragments contain eight components per SIMD32 lane.
// From low to high, row bits are L1 L2 L4 C2, column bits C0 C1 L0 L3.
// L is the subgroup lane and C the vector component. Exchange the four
// pairs independently. A lane/component exchange routes just one scalar
// per pair through shuffle_xor, retaining the other in its original lane.
static nir_def *transpose_fragment(nir_builder *b, nir_def *lane, nir_def *src) {
    nir_def *x[8];
    for (unsigned j=0;j<8;j++) x[j]=nir_channel(b,src,j);
    const unsigned lane_bits[] = {2,4,8};
    for (unsigned p=0;p<3;p++) {
        unsigned bit=1u<<p;
        nir_def *hi=nir_ine_imm(b,nir_iand_imm(b,lane,lane_bits[p]),0);
        for (unsigned j=0;j<8;j++) {
            if (j&bit) continue;
            nir_def *send=nir_bcsel(b,hi,x[j],x[j+bit]);
            nir_def *recv=nir_shuffle_xor(b,send,nir_imm_int(b,lane_bits[p]));
            x[j]=nir_bcsel(b,hi,recv,x[j]);
            x[j+bit]=nir_bcsel(b,hi,x[j+bit],recv);
        }
    }
    // Swap lane bits 0 and 4.
    nir_def *diff=nir_iand_imm(b,nir_ixor(b,lane,nir_ushr_imm(b,lane,4)),1);
    nir_def *index=nir_ixor(b,lane,nir_imul_imm(b,diff,17));
    for (unsigned j=0;j<8;j++) x[j]=nir_shuffle(b,x[j],index);
    return nir_vec(b,x,8);
}

// E4M3 has exponent bias 7. E4M3FN uses the top exponent for finite
// values too, except the all-ones magnitude. Preserve the sign of zero.
static nir_def *expand_e4m3(nir_builder *b, nir_def *src, bool finite) {
    nir_def *u=nir_u2u32(b,src);
    nir_def *mag=nir_iand_imm(b,u,127);
    nir_def *sign=nir_ishl_imm(b,nir_iand_imm(b,u,128),24);
    nir_def *normal=nir_iadd_imm(b,nir_ishl_imm(b,mag,20),120u<<23);
    nir_def *small=nir_fmul_imm(b,nir_u2f32(b,mag),1.0f/512.0f);
    nir_def *value=nir_bcsel(b,nir_ult_imm(b,mag,8),small,normal);
    nir_def *special=nir_ior_imm(b,nir_ishl_imm(b,nir_iand_imm(b,mag,7),20),0x7f800000);
    value=nir_bcsel(b,nir_uge_imm(b,mag,finite ? 127 : 120),special,value);
    return nir_ior(b,value,sign);
}

static nir_def *matrix_operand(nir_builder *b, nir_def *src, const char *type) {
    if (!src) return NULL;
    // E5M2 is exactly the high byte of binary16, including subnormals.
    if (src->bit_size==8 && !strcmp(type,"f8e5m2"))
        return nir_f2f32(b,nir_ishl_imm(b,nir_u2u16(b,src),8));
    if (src->bit_size==8 && !strcmp(type,"f8e4m3")) return expand_e4m3(b,src,false);
    if (src->bit_size==8 && !strcmp(type,"f8e4m3fn")) return expand_e4m3(b,src,true);
    if (src->bit_size==32 && !strcmp(type,"f32")) return src;
    if (src->bit_size==16 && !strcmp(type,"f16")) return nir_f2f32(b,src);
    if (src->bit_size==16 && !strcmp(type,"bf16")) return nir_ishl_imm(b,nir_u2u32(b,src),16);
    if (src->bit_size==8 && !strcmp(type,"s")) return nir_i2i32(b,src);
    if (src->bit_size==8 && !strcmp(type,"u")) return nir_u2u32(b,src);
    return NULL;
}

static nir_def *matrix_mad(nir_builder *b, const nm_air_module_t *m, const nm_bc_inst_t *op,
                           const char *name, nir_def **v) {
    if (op->count!=5 || b->shader->info.workgroup_size[0]%32) return NULL;
    char lhs[9],rhs[9];
    int end=0;
    bool fp=sscanf(name,"air.simdgroup_matrix_16x16x16_multiply_accumulate.f.f.v8f32.v8%8[^.].v8%8[^.].v8f32%n",
                   lhs,rhs,&end)==2 && end && !name[end];
    if (fp && (strlen(lhs)<3 || strlen(rhs)<3)) return NULL;
    if (!fp) {
        end=0;
        if (sscanf(name,"air.simdgroup_matrix_16x16x16_widening_multiply_accumulate.%1[us].%1[us].v8i32.v8i8.v8i8.v8i32%n",
                   lhs,rhs,&end)!=2 || !end || name[end]) return NULL;
    }
    const nm_bc_value_t *ta=m->values+op->ids[1], *tb=m->values+op->ids[3];
    if (ta->type_id>=m->type_count || tb->type_id>=m->type_count ||
        m->types[ta->type_id].bits!=1 || m->types[tb->type_id].bits!=1) return NULL;
    nir_def *a=matrix_operand(b,v[op->ids[0]],lhs);
    nir_def *d=matrix_operand(b,v[op->ids[2]],rhs);
    nir_def *acc=v[op->ids[4]];
    if (!ta->is_const || !tb->is_const || !a || !d || !acc ||
        a->num_components!=8 || d->num_components!=8 ||
        acc->num_components!=8 || acc->bit_size!=32) return NULL;

    b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
    nir_def *lane=nir_load_subgroup_invocation(b);
    if (ta->const_i64) a=transpose_fragment(b,lane,a);
    if (tb->const_i64) d=transpose_fragment(b,lane,d);
    nir_def *out[8];
    for (unsigned j=0;j<8;j++) out[j]=nir_channel(b,acc,j);
    for (unsigned k=0;k<16;k++) {
        nir_def *al=nir_ior_imm(b,nir_iand_imm(b,lane,22),(k&8)|((k&4)>>2));
        nir_def *bl=nir_ior_imm(b,nir_iand_imm(b,lane,9),((k&3)<<1)|((k&4)<<2));
        nir_def *col[4];
        for (unsigned j=0;j<4;j++)
            col[j]=nir_shuffle(b,nir_channel(b,d,j+((k&8)>>1)),bl);
        for (unsigned i=0;i<8;i+=4) {
            nir_def *row=nir_shuffle(b,nir_channel(b,a,i+(k&3)),al);
            for (unsigned j=0;j<4;j++)
                out[i+j]=fp ? nir_ffma(b,row,col[j],out[i+j])
                            : nir_iadd(b,nir_imul(b,row,col[j]),out[i+j]);
        }
    }
    return nir_vec(b,out,8);
}

#define MATRIX8 "air.simdgroup_matrix_8x8_"

// AIR 8x8 matrices reserve 64 components but only components 0 and 1
// are thread elements. Lane bits 4,2,1 select row, bits 3,0 select pair.
static nir_def *matrix8(nir_builder *b, const char *fn, unsigned n,
                        nir_def *a, nir_def *d, nir_def *acc, unsigned bits) {
    if (!a || b->shader->info.workgroup_size[0]%32 || (bits!=16 && bits!=32)) return NULL;
    b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
    nir_def *lane=nir_load_subgroup_invocation(b);
    nir_def *rowbits=nir_iand_imm(b,lane,22), *pairbits=nir_iand_imm(b,lane,9);
    if (n==1 && (!strcmp(fn,"init_diag.v64f32.f32") || !strcmp(fn,"init_diag.v64f16.f16") ||
                 !strcmp(fn,"init_diag.v64bf16.bf16"))) {
        if (a->num_components!=1 || a->bit_size!=bits) return NULL;
        nir_def *row=nir_ior(b,nir_iand_imm(b,nir_ushr_imm(b,lane,1),3),
                            nir_iand_imm(b,nir_ushr_imm(b,lane,2),4));
        nir_def *col=nir_ior(b,nir_iand_imm(b,nir_ishl_imm(b,lane,1),2),
                            nir_iand_imm(b,nir_ushr_imm(b,lane,1),4));
        nir_def *zero=nir_imm_zero(b,1,bits);
        return nir_vec2(b,nir_bcsel(b,nir_ieq(b,row,col),a,zero),
                        nir_bcsel(b,nir_ieq(b,row,nir_iadd_imm(b,col,1)),a,zero));
    }
    char out[9],left[9],right[9],add[9];
    int end=0;
    if (n!=3 || !d || !acc || a->num_components!=2 || d->num_components!=2 ||
        acc->num_components!=2 ||
        sscanf(fn,"multiply_accumulate.v64%8[^.].v64%8[^.].v64%8[^.].v64%8s%n",
               out,left,right,add,&end)!=4 || !end || fn[end]) return NULL;
    if ((bits==32 && strcmp(out,"f32")) ||
        (bits==16 && strcmp(out,"f16") && strcmp(out,"bf16"))) return NULL;
    a=matrix_operand(b,a,left);
    d=matrix_operand(b,d,right);
    acc=matrix_operand(b,acc,add);
    if (!a || !d || !acc) return NULL;
    for (unsigned k=0;k<8;k++) {
        nir_def *x=nir_shuffle(b,nir_channel(b,a,k&1),
            nir_ior_imm(b,rowbits,((k&4)<<1)|((k&2)>>1)));
        nir_def *y=nir_shuffle(b,d,nir_ior_imm(b,pairbits,((k&4)<<2)|((k&3)<<1)));
        acc=nir_ffma(b,x,y,acc);
    }
    if (!strcmp(out,"bf16")) return pack_bfloat(b,acc);
    return bits==16 ? nir_f2f16(b,acc) : acc;
}

// Each eight-lane group owns one 4x4 tile. Lane bits 2:1 select a
// row and bit 0 selects a column pair. Keep the upper lane bits intact.
static nir_def *matrix4(nir_builder *b, nir_def *a, nir_def *d, nir_def *acc, unsigned bits) {
    if (!a || !d || !acc || a->num_components!=2 || d->num_components!=2 ||
        acc->num_components!=2 || a->bit_size!=bits || d->bit_size!=bits ||
        acc->bit_size!=bits || b->shader->info.workgroup_size[0]%8) return NULL;
    nir_def *lane=nir_load_subgroup_invocation(b);
    nir_def *row=nir_iand_imm(b,lane,~1u), *pair=nir_iand_imm(b,lane,~6u);
    if (bits==16) {
        a=nir_f2f32(b,a);
        d=nir_f2f32(b,d);
        acc=nir_f2f32(b,acc);
    }
    for (unsigned k=0;k<4;k++) {
        nir_def *x=nir_shuffle(b,nir_channel(b,a,k&1),nir_ior_imm(b,row,k>>1));
        nir_def *y=nir_shuffle(b,d,nir_ior_imm(b,pair,k<<1));
        acc=nir_ffma(b,x,y,acc);
    }
    return bits==16 ? nir_f2f16(b,acc) : acc;
}

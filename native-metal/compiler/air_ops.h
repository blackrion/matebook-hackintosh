// SPDX-License-Identifier: MIT
#pragma once
#include "compiler/nir/nir_builtin_builder.h"

// AIR64 allocation size and alignment. Packed structures have no inter-field
// padding. A three-lane vector occupies the allocation of a four-lane vector.
static unsigned layout(const nm_air_module_t *m, unsigned ty, unsigned depth,
                       unsigned *align, unsigned field, bool fragments) {
    if (ty >= m->type_count || depth > 16) return 0;
    const nm_bc_type_t *t = m->types + ty;
    if (t->kind == NM_TY_STRUCT) {
        unsigned size = 0, max = 1;
        for (unsigned i = 0; i < t->param_count; i++) {
            unsigned a, n = layout(m, m->func_params[t->param_start+i], depth+1, &a, UINT32_MAX,fragments);
            if (!n) return 0;
            if (t->bits) a = 1;
            if (a > max) max = a;
            if (size>UINT32_MAX-(a-1)) return 0;
            size = (size + a-1) & ~(a-1);
            if (i == field) return size;
            if (size>UINT32_MAX-n) return 0;
            size += n;
        }
        if (size>UINT32_MAX-(max-1)) return 0;
        *align = max;
        return (size + max-1) & ~(max-1);
    }
    if (t->kind == NM_TY_ARRAY || t->kind == NM_TY_VECTOR) {
        unsigned n = layout(m, t->elem_type, depth+1, align, UINT32_MAX,fragments);
        if (!n || !t->bits || t->bits > UINT32_MAX / n) return 0;
        if (fragments && t->kind==NM_TY_VECTOR && t->bits==64) return *align=n*2;
        if (t->kind == NM_TY_VECTOR) return *align = n * (t->bits == 3 ? 4 : t->bits);
        return n * t->bits;
    }
    return *align = (t->bits + 7) / 8;
}

static nir_def *gep(nir_builder *b, const nm_air_module_t *m, const nm_bc_inst_t *op,
                    nir_def **v, unsigned *known_offset, bool fragments) {
    fragments = fragments && known_offset;
    nir_def *ptr = v[op->op0];
    unsigned ty = op->dst_type;
    if (!ptr || ptr->bit_size != 64) return NULL;
    for (unsigned i = 0; i < op->count; i++) {
        if (ty >= m->type_count) return NULL;
        const nm_bc_type_t *t = m->types + ty;
        unsigned id = op->ids[i], align;
        if (i && t->kind == NM_TY_STRUCT) {
            const nm_bc_value_t *c = m->values + id;
            if (!c->is_const || (uint64_t)c->const_i64 >= t->param_count) return NULL;
            unsigned field = c->const_i64;
            unsigned offset = layout(m, ty, 0, &align, field,fragments);
            if (field && !offset) return NULL;
            if (known_offset && *known_offset!=UINT32_MAX)
                *known_offset=offset>UINT32_MAX-*known_offset ? UINT32_MAX : *known_offset+offset;
            ptr = nir_iadd_imm(b, ptr, offset);
            ty = m->func_params[t->param_start+field];
        } else {
            if (i && t->kind != NM_TY_ARRAY && t->kind != NM_TY_VECTOR) return NULL;
            if (i) ty = t->elem_type;
            unsigned stride = layout(m, ty, 0, &align, UINT32_MAX,fragments);
            if (!stride || !v[id]) return NULL;
            if (known_offset && *known_offset!=UINT32_MAX) {
                const nm_bc_value_t *idx=m->values+id;
                if (!idx->is_const || (uint64_t)idx->const_i64>(UINT32_MAX-*known_offset)/stride)
                    *known_offset=UINT32_MAX;
                else *known_offset+=stride*idx->const_i64;
            }
            ptr = nir_iadd(b, ptr, nir_imul_imm(b, nir_i2i64(b, v[id]), stride));
        }
    }
    return ptr;
}

static nir_def *compare(nir_builder *b, unsigned pred, nir_def *x, nir_def *y) {
    if (!x || !y) return NULL;
    switch (pred) {
    case 1: return nir_feq(b,x,y);
    case 2: return nir_flt(b,y,x);
    case 3: return nir_fge(b,x,y);
    case 4: return nir_flt(b,x,y);
    case 5: return nir_fge(b,y,x);
    case 6: return nir_ior(b,nir_flt(b,x,y),nir_flt(b,y,x));
    case 9: return nir_inot(b,compare(b,6,x,y));
    case 10: return nir_inot(b,nir_fge(b,y,x));
    case 11: return nir_inot(b,nir_flt(b,x,y));
    case 12: return nir_inot(b,nir_fge(b,x,y));
    case 13: return nir_inot(b,nir_flt(b,y,x));
    case 14: return nir_fneu(b,x,y);
    case 32: return nir_ieq(b,x,y);
    case 33: return nir_ine(b,x,y);
    case 34: return nir_ult(b,y,x);
    case 35: return nir_uge(b,x,y);
    case 36: return nir_ult(b,x,y);
    case 37: return nir_uge(b,y,x);
    case 38: return nir_ilt(b,y,x);
    case 39: return nir_ige(b,x,y);
    case 40: return nir_ilt(b,x,y);
    case 41: return nir_ige(b,y,x);
    default: return NULL;
    }
}

// bfloat16 retains the high 16 bits of IEEE binary32. Round ties to even
// and quiet NaNs before narrowing so a tiny payload never becomes infinity.
static nir_def *pack_bfloat(nir_builder *b, nir_def *x) {
    nir_def *hi = nir_ushr_imm(b,x,16);
    nir_def *bias = nir_iadd_imm(b,nir_iand_imm(b,hi,1),0x7fff);
    nir_def *rounded = nir_ushr_imm(b,nir_iadd(b,x,bias),16);
    return nir_u2u16(b,nir_bcsel(b,nir_fneu(b,x,x),nir_ior_imm(b,hi,0x40),rounded));
}

static nir_def *math_call(nir_builder *b, const char *name, unsigned n,
                          nir_def *x, nir_def *y, nir_def *z) {
    if (!x || (n >= 2 && !y) || (n >= 3 && !z)) return NULL;
    if ((n == 1 || (n == 2 && y && y->bit_size == 1)) &&
        (!strcmp(name,"air.ctz.i16") || !strcmp(name,"air.ctz.i32")))
        return nir_u2uN(b,nir_bcsel(b,nir_ieq_imm(b,x,0),nir_imm_int(b,x->bit_size),
                                   nir_find_lsb(b,nir_u2u32(b,x))),x->bit_size);
    if ((n == 1 || (n == 2 && y->bit_size == 1)) && !strcmp(name,"air.clz.i32"))
        return nir_isub(b,nir_imm_int(b,31),nir_ufind_msb(b,x));
    if (n == 2 && y->bit_size == 1 && !strcmp(name,"llvm.abs.v4i32")) return nir_iabs(b,x);
    if ((n >= 2 && x->bit_size != y->bit_size) || (n >= 3 && x->bit_size != z->bit_size)) return NULL;
    if (n == 1 && !strcmp(name,"llvm.fabs.f32")) return nir_fabs(b,x);
    if (n == 3 && !strcmp(name,"llvm.fshl.i8")) {
        nir_def *pair = nir_ior(b,nir_ishl_imm(b,nir_u2u32(b,x),8),nir_u2u32(b,y));
        return nir_u2u8(b,nir_ushr_imm(b,nir_ishl(b,pair,nir_iand_imm(b,nir_u2u32(b,z),7)),8));
    }
    if (n == 2 && (!strcmp(name,"air.min.u.i8") || !strcmp(name,"air.min.u.v2i8") ||
                   !strcmp(name,"air.min.u.v4i8"))) return nir_umin(b,x,y);
    if (n == 2 && (!strcmp(name,"air.max.u.i8") || !strcmp(name,"air.max.u.v2i8") ||
                   !strcmp(name,"air.max.u.v4i8"))) return nir_umax(b,x,y);
    if (n == 1 && !strcmp(name,"air.fast_atanh.f32")) {
        nir_def *ratio=nir_fdiv(b,nir_fadd_imm(b,x,1),nir_fsub(b,nir_imm_float(b,1),x));
        return nir_bcsel(b,nir_flt_imm(b,nir_fabs(b,x),0.0005),x,
                         nir_fmul_imm(b,nir_flog2(b,ratio),0.34657359027997265));
    }
    if (n == 1 && (!strcmp(name,"air.fast_asinh.f32") || !strcmp(name,"air.fast_acosh.f32"))) {
        bool odd=!strcmp(name,"air.fast_asinh.f32");
        nir_def *t=odd ? nir_fabs(b,x) : x;
        nir_def *root=nir_fsqrt(b,nir_ffma(b,t,t,nir_imm_float(b,odd ? 1 : -1)));
        // Above 2^12 the correction to log(2t) is below float precision.
        nir_def *log2=nir_bcsel(b,nir_flt_imm(b,t,4096),nir_flog2(b,nir_fadd(b,t,root)),
                                nir_fadd_imm(b,nir_flog2(b,t),1));
        nir_def *value=nir_fmul_imm(b,log2,0.6931471805599453);
        return odd ? nir_bcsel(b,nir_flt_imm(b,t,0.0005),x,nir_fmul(b,nir_fsign(b,x),value)) : value;
    }
    if (n == 1 && !strcmp(name,"air.fast_asin.f32")) return nir_asin(b,x);
    if (n == 1 && !strcmp(name,"air.fast_acos.f32")) return nir_acos(b,x);
    if (n == 1 && !strcmp(name,"air.fast_sin.f32")) return nir_fsin(b,x);
    if (n == 1 && !strcmp(name,"air.fast_log10.f32")) return nir_fmul_imm(b,nir_flog2(b,x),0.3010299956639812);
    if (n == 2 && !strcmp(name,"air.min.s.v4i32")) return nir_imin(b,x,y);
    if (n == 2 && (!strcmp(name,"llvm.umin.i8") || !strcmp(name,"air.min.u.i64"))) return nir_umin(b,x,y);
    if (n == 2 && (!strcmp(name,"llvm.umax.i8") || !strcmp(name,"air.max.u.i64"))) return nir_umax(b,x,y);
    if (n == 1 && !strcmp(name,"air.convert.u.v4i8.u.v4i1")) return nir_b2i8(b,x);
    if (n == 1 && !strcmp(name,"air.convert.f.v4f32.u.v4i1")) return nir_b2f32(b,x);
    if (n == 2 && (!strcmp(name,"llvm.umin.i64") || !strcmp(name,"air.min.u.v4i64") || !strcmp(name,"air.min.u.v2i64"))) return nir_umin(b,x,y);
    if (n == 2 && (!strcmp(name,"llvm.umax.i64") || !strcmp(name,"air.max.u.v4i64") || !strcmp(name,"air.max.u.v2i64") ||
                   !strcmp(name,"air.max.u.i16"))) return nir_umax(b,x,y);
    if (n == 2 && !strcmp(name,"air.max.s.v4i32")) return nir_imax(b,x,y);
    if (n == 1 && !strcmp(name,"air.fast_exp10.f32")) return nir_fexp2(b,nir_fmul_imm(b,x,3.321928094887362));
    if (n == 1 && !strcmp(name,"air.convert.u.v4i1.u.v4i8")) return nir_ine_imm(b,x,0);
    if (n == 1 && !strncmp(name,"air.convert.",12) && x->bit_size != 1) {
        char lanes[8] = "", expected[64];
        if (x->num_components > 1) snprintf(lanes,sizeof(lanes),"v%u",x->num_components);
        // Match both encoded lane counts and the source width before lowering.
        const char *sep = strchr(name+12,'.');
        const char *src = sep ? strchr(sep+1,'.') : NULL;
        if (!src || !src[1]) return NULL;
        char to = name[12], from = src[1];
        if (!strchr("fsu",to) || !strchr("fsu",from)) return NULL;
        bool src_bf = strstr(src,"bf16") != NULL;
        bool dst_bf = strstr(sep,"bf16") != NULL && !src_bf;
        for (unsigned bits=8; bits<=64; bits*=2) {
            if ((to == 'f' && (bits == 8 || bits == 64)) || (dst_bf && bits != 16)) continue;
            snprintf(expected,sizeof(expected),"air.convert.%c.%s%s%u.%c.%s%s%u",
                     to,lanes,to=='f'?(dst_bf?"bf":"f"):"i",bits,
                     from,lanes,from=='f'?(src_bf?"bf":"f"):"i",x->bit_size);
            if (strcmp(name,expected)) continue;
            if (src_bf) x = nir_ishl_imm(b,nir_u2u32(b,x),16);
            if (to == 'f') {
                unsigned precision = dst_bf ? 32 : bits;
                nir_def *fp = from == 'f' ? nir_f2fN(b,x,precision) :
                    from == 's' ? nir_i2fN(b,x,precision) : nir_u2fN(b,x,precision);
                return dst_bf ? pack_bfloat(b,fp) : fp;
            }
            if (from == 'f') return to == 's' ? nir_f2iN(b,x,bits) : nir_f2uN(b,x,bits);
            return from == 's' ? nir_i2iN(b,x,bits) : nir_u2uN(b,x,bits);
        }
    }
    if (n == 2 && !strcmp(name,"llvm.maxnum.f32")) return nir_fmax(b,x,y);
    if (n == 2 && !strcmp(name,"llvm.minnum.f32")) return nir_fmin(b,x,y);
    if (n == 3 && !strcmp(name,"air.clamp.s.v2i32")) return nir_imin(b,nir_imax(b,x,y),z);
    if (n == 1 && (!strcmp(name,"llvm.ctpop.i32") || !strcmp(name,"air.popcount.v4i32") || !strcmp(name,"air.popcount.i32")))
        return nir_bit_count(b,x);
    if (n == 2 && !strcmp(name,"air.min.s.i16")) return nir_imin(b,x,y);
    if (n == 2 && !strcmp(name,"air.max.s.i16")) return nir_imax(b,x,y);
    if (n == 2 && (!strcmp(name,"air.max.u.i32") || !strcmp(name,"air.max.u.v4i32") || !strcmp(name,"air.max.u.v2i32"))) return nir_umax(b,x,y);
    if (n == 3 && !strcmp(name,"air.clamp.s.v4i32")) return nir_imin(b,nir_imax(b,x,y),z);
    if (n == 3 && !strcmp(name,"air.clamp.u.v4i32")) return nir_umin(b,nir_umax(b,x,y),z);
    if (n == 2 && !strcmp(name,"llvm.umin.i16")) return nir_umin(b,x,y);
    if (n == 1 && (!strcmp(name,"air.cospi.f32") || !strcmp(name,"air.sinpi.f32"))) {
        nir_def *angle = nir_fmul_imm(b,nir_frem(b,x,nir_imm_float(b,2)),3.14159265358979323846f);
        return name[4]=='c' ? nir_fcos(b,angle) : nir_fsin(b,angle);
    }
    if (n == 2 && (!strcmp(name,"air.min.u.i16") || !strcmp(name,"air.min.u.v3i16"))) return nir_umin(b,x,y);
    if (n == 2 && x->bit_size == 32 && x->num_components == 1 && y->num_components == 1) {
        if (!strcmp(name,"llvm.usub.sat.i32")) return nir_usub_sat(b,x,y);
        if (!strcmp(name,"air.mul_hi.u.i32")) return nir_umul_high(b,x,y);
        if (!strcmp(name,"llvm.umin.i32")) return nir_umin(b,x,y);
        if (!strcmp(name,"llvm.umax.i32")) return nir_umax(b,x,y);
        if (!strcmp(name,"llvm.smin.i32") || !strcmp(name,"air.min.s.i32")) return nir_imin(b,x,y);
        if (!strcmp(name,"llvm.smax.i32") || !strcmp(name,"air.max.s.i32")) return nir_imax(b,x,y);
    }
    if (n == 1 && !strcmp(name,"air.unpack.unorm4x8.v4f16")) return nir_f2f16(b,nir_unpack_unorm_4x8(b,x));
    if (n == 1 && !strcmp(name,"air.unpack.unorm4x8.v4f32")) return nir_unpack_unorm_4x8(b,x);
    if (n == 2 && (!strcmp(name,"air.min.u.i32") || !strcmp(name,"air.min.u.v4i32") || !strcmp(name,"air.min.u.v2i32") || !strcmp(name,"air.min.u.v2i16"))) return nir_umin(b,x,y);
    if (n == 3 && !strcmp(name,"air.clamp.s.v2i16")) return nir_imin(b,nir_imax(b,x,y),z);
    if (n == 1 && (!strcmp(name,"air.abs.s.i32") || !strcmp(name,"air.abs.s.v2i32"))) return nir_iabs(b,x);
    if (n == 2 && !strcmp(name,"air.max.s.i64")) return nir_imax(b,x,y);
    if (n == 2 && !strcmp(name,"air.min.s.i64")) return nir_imin(b,x,y);
    if (n == 2 && !strcmp(name,"air.min.u.v4i16")) return nir_umin(b,x,y);
    if (n == 2 && (!strcmp(name,"air.max.u.v2i16") || !strcmp(name,"air.max.u.v4i16"))) return nir_umax(b,x,y);
    if (n == 2 && !strcmp(name,"llvm.umax.i16")) return nir_umax(b,x,y);
    if (n == 2 && !strcmp(name,"air.rotate.i32")) return nir_ior(b,nir_ishl(b,x,y),nir_ushr(b,x,nir_ineg(b,y)));
    if (n == 3 && !strcmp(name,"air.clamp.s.i32")) return nir_imin(b,nir_imax(b,x,y),z);
    if (n == 1 && !strcmp(name,"air.reverse_bits.i32")) return nir_bitfield_reverse(b,x);
    if (n == 2 && !strcmp(name,"air.max.s.v2i32")) return nir_imax(b,x,y);
    if (n == 2 && (!strcmp(name,"llvm.smin.i16") || !strcmp(name,"air.min.s.i32") ||
                   !strcmp(name,"air.min.s.v2i32"))) return nir_imin(b,x,y);
    if (n == 2 && !strcmp(name,"air.fast_ldexp.f32")) return nir_ldexp(b,x,y);
    if (n == 1 && !strcmp(name,"air.fast_cos.f32")) return nir_fcos(b,x);
    char suffix[16];
    if (x->num_components == 1) snprintf(suffix, sizeof(suffix), ".f%u", x->bit_size);
    else snprintf(suffix, sizeof(suffix), ".v%uf%u", x->num_components, x->bit_size);
    if (n == 1 && (!strcmp(name,"air.convert.f.f32.u.i1") ||
                   !strcmp(name,"air.convert.f.v3f32.u.v3i1"))) return nir_b2f32(b,x);
    if (n == 1 && !strcmp(name,"air.convert.f.v3f16.u.v3i1")) return nir_b2f16(b,x);
    if (n == 1 && !strcmp(name,"air.convert.u.i1.f.f32")) return nir_fneu_imm(b,x,0);
    if (n == 1 && (!strcmp(name,"air.all.v4i1") || !strcmp(name,"air.all.v2i1") || !strcmp(name,"air.all.v3i1") || !strcmp(name,"air.any.v2i1") || !strcmp(name,"air.any.v3i1") || !strcmp(name,"air.any.v4i1"))) {
        nir_def *r = nir_channel(b,x,0);
        for (unsigned i = 1; i < x->num_components; i++)
            r = name[5] == 'l' ? nir_iand(b,r,nir_channel(b,x,i)) : nir_ior(b,r,nir_channel(b,x,i));
        return r;
    }
#define MATCH(op, argc) (n == argc && !strncmp(name,"air." op, sizeof("air." op)-1) && \
                         !strcmp(name+sizeof("air." op)-1,suffix))
    if (MATCH("fast_rint",1)) return nir_fround_even(b,x);
    if (MATCH("fast_tanh",1) || MATCH("tanh",1))
        return x->bit_size == 16 ? nir_f2f16(b,nir_tanh_emulated(b,nir_f2f32(b,x))) : nir_tanh_emulated(b,x);
    if (MATCH("fast_fmod",2)) return nir_frem(b,x,y);
    if (MATCH("round",1) || MATCH("fast_round",1)) return nir_fmul(b,nir_fsign(b,x),nir_ffloor(b,nir_fadd_imm(b,nir_fabs(b,x),0.5)));
    if (MATCH("fast_ceil",1) || MATCH("ceil",1)) return nir_fceil(b,x);
    if (MATCH("fast_fmax3",3) || MATCH("fmax3",3)) return nir_fmax(b,nir_fmax(b,x,y),z);
    if (MATCH("fast_exp",1) || MATCH("exp",1)) return nir_fexp2(b,nir_fmul_imm(b,x,1.4426950408889634));
    if (MATCH("fast_log",1) || MATCH("log",1)) return nir_fmul_imm(b,nir_flog2(b,x),0.6931471805599453);
    if (MATCH("fast_powr",2) || MATCH("powr",2)) return nir_fpow(b,x,y);
    if (MATCH("fwidth",1))
        return nir_fadd(b,nir_fabs(b,nir_ddx(b,x)),nir_fabs(b,nir_ddy(b,x)));
    if (MATCH("dfdx",1)) return nir_ddx(b,x);
    if (MATCH("dfdy",1)) return nir_ddy(b,x);
    if (n == 1 && !strcmp(name,"air.fast_atan.f32")) return nir_atan(b,x);
    if (n == 1 && !strcmp(name,"air.fast_tan.f32")) return nir_fdiv(b,nir_fsin(b,x),nir_fcos(b,x));
    if (n == 1 && (!strcmp(name,"air.fast_cosh.f32") || !strcmp(name,"air.fast_sinh.f32"))) {
        nir_def *t = nir_fmul_imm(b,x,1.4426950408889634);
        nir_def *neg = nir_fexp2(b,nir_fneg(b,t));
        return nir_fmul_imm(b,nir_fadd(b,nir_fexp2(b,t),strstr(name,"sinh") ? nir_fneg(b,neg) : neg),0.5);
    }
    if (n == 2 && !strcmp(name,"air.atan2.f16")) return nir_f2f16(b,nir_atan2(b,nir_f2f32(b,x),nir_f2f32(b,y)));
    if (MATCH("fast_atan2",2)) return nir_atan2(b,x,y);
    if (MATCH("mix",3)) return nir_flrp(b,x,y,z);
    if (MATCH("fast_floor",1) || MATCH("floor",1)) return nir_ffloor(b,x);
    if (MATCH("fast_log2",1) || MATCH("log2",1)) return nir_flog2(b,x);
    if (MATCH("fast_exp2",1) || MATCH("exp2",1)) return nir_fexp2(b,x);
    if (MATCH("dot",2)) return nir_fdot(b,x,y);
    if (MATCH("fast_rsqrt",1) || MATCH("rsqrt",1)) return nir_frsq(b,x);
    if (MATCH("fast_sqrt",1) || MATCH("sqrt",1)) return nir_fsqrt(b,x);
    if (MATCH("fast_pow",2) || MATCH("pow",2)) return nir_fpow(b,x,y);
    if (MATCH("fast_fract",1) || MATCH("fract",1)) return nir_ffract(b,x);
    if (MATCH("sign",1)) return nir_fsign(b,x);
    if (MATCH("fast_saturate",1) || MATCH("saturate",1)) return nir_fsat(b,x);
    if (MATCH("fast_fabs",1) || MATCH("fabs",1)) return nir_fabs(b,x);
    if (MATCH("fast_fmax",2) || MATCH("fmax",2)) return nir_fmax(b,x,y);
    if (MATCH("fast_fmin",2) || MATCH("fmin",2)) return nir_fmin(b,x,y);
    if (MATCH("fast_clamp",3) || MATCH("clamp",3)) return nir_fmin(b,nir_fmax(b,x,y),z);
    if (MATCH("fma",3) || MATCH("fast_fma",3)) return nir_ffma(b,x,y,z);
#undef MATCH
    return NULL;
}

// Compare the AIR64 signatures across two independently numbered type tables.
// Opaque resources are only compared by address space and wrapper layout.
static bool same_type(const nm_air_module_t *a, unsigned ai,
                      const nm_air_module_t *b, unsigned bi, unsigned depth) {
    if (depth > 16 || ai >= a->type_count || bi >= b->type_count) return false;
    const nm_bc_type_t *x = a->types+ai, *y = b->types+bi;
    if (x->kind != y->kind || x->bits != y->bits || x->addr_space != y->addr_space ||
        x->param_count != y->param_count) return false;
    if (x->kind == NM_TY_PTR || x->kind == NM_TY_FUNC ||
        x->kind == NM_TY_VECTOR || x->kind == NM_TY_ARRAY)
        if (!same_type(a,x->elem_type,b,y->elem_type,depth+1)) return false;
    for (unsigned i=0; i<x->param_count; i++)
        if (!same_type(a,a->func_params[x->param_start+i],
                       b,b->func_params[y->param_start+i],depth+1)) return false;
    return true;
}

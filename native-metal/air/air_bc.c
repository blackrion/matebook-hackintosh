// SPDX-License-Identifier: MIT
#include "air_bc.h"
#include "../compiler/reflection.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BC_BLK_BLOCKINFO = 0,
    BC_BLK_MODULE    = 8,
    BC_BLK_CONSTANTS = 11,
    BC_BLK_FUNCTION  = 12,
    BC_BLK_METADATA  = 15,
    BC_BLK_TYPE      = 17,
    BC_BLK_STRTAB    = 23,
};

enum {
    BC_ENC_LITERAL = 0,
    BC_ENC_FIXED   = 1,
    BC_ENC_VBR     = 2,
    BC_ENC_ARRAY   = 3,
    BC_ENC_CHAR6   = 4,
    BC_ENC_BLOB    = 5,
};

typedef struct {
    uint8_t enc;
    uint32_t arg;
} abbrev_field_t;

typedef struct {
    uint32_t count;
    abbrev_field_t fields[64];
} abbrev_t;

typedef struct {
    abbrev_t *items;
    uint32_t count;
    uint32_t cap;
} abbrev_list_t;

typedef struct {
    const uint8_t *buf;
    size_t pos;  // bit offset
    size_t end;  // total bits
    bool err;
} bitreader_t;

static uint64_t br_read(bitreader_t *br, unsigned width) {
    if (width == 0) return 0;
    if (width > 64 || br->pos + width > br->end) {
        br->err = true;
        return 0;
    }
    uint64_t out = 0;
    for (unsigned i = 0; i < width; ++i) {
        size_t p = br->pos++;
        uint64_t b = (uint64_t)((br->buf[p >> 3] >> (p & 7)) & 1u);
        out |= (b << i);
    }
    return out;
}

static uint64_t br_vbr(bitreader_t *br, unsigned width) {
    if (width < 2 || width > 32) {
        br->err = true;
        return 0;
    }
    uint64_t out = 0;
    unsigned shift = 0;
    uint64_t cont = 1ull << (width - 1);
    uint64_t mask = cont - 1;
    for (;;) {
        uint64_t piece = br_read(br, width);
        if (br->err) return 0;
        if (shift < 64) {
            out |= (piece & mask) << shift;
        }
        if ((piece & cont) == 0) return out;
        shift += (width - 1);
        if (shift >= 64) {
            br->err = true;
            return 0;
        }
    }
}

static void br_align32(bitreader_t *br) {
    size_t rem = br->pos & 31u;
    if (rem) {
        size_t skip = 32u - rem;
        if (br->pos + skip > br->end) {
            br->err = true;
            br->pos = br->end;
        } else {
            br->pos += skip;
        }
    }
}

static uint64_t br_decode_scalar(bitreader_t *br, const abbrev_field_t *f) {
    static const char kChar6[65] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";
    switch (f->enc) {
    case BC_ENC_LITERAL: return f->arg;
    case BC_ENC_FIXED:   return br_read(br, f->arg);
    case BC_ENC_VBR:     return br_vbr(br, f->arg);
    case BC_ENC_CHAR6:   return (uint64_t)(unsigned char)kChar6[br_read(br, 6) & 63u];
    default:
        br->err = true;
        return 0;
    }
}

static bool abbrev_list_push(abbrev_list_t *list, const abbrev_t *a) {
    if (list->count == list->cap) {
        uint32_t ncap = list->cap ? list->cap * 2 : 16;
        abbrev_t *n = (abbrev_t *)realloc(list->items, ncap * sizeof(*n));
        if (!n) return false;
        list->items = n;
        list->cap = ncap;
    }
    list->items[list->count++] = *a;
    return true;
}

static bool parse_abbrev_def(bitreader_t *br, abbrev_t *out) {
    memset(out, 0, sizeof(*out));
    uint64_t n = br_vbr(br, 5);
    if (br->err || n == 0 || n > 64) return false;
    out->count = (uint32_t)n;
    for (uint32_t i = 0; i < out->count; ++i) {
        uint64_t is_lit = br_read(br, 1);
        if (is_lit) {
            out->fields[i].enc = BC_ENC_LITERAL;
            out->fields[i].arg = (uint32_t)br_vbr(br, 8);
        } else {
            uint64_t enc = br_read(br, 3);
            out->fields[i].enc = (uint8_t)enc;
            if (enc == BC_ENC_FIXED || enc == BC_ENC_VBR) {
                out->fields[i].arg = (uint32_t)br_vbr(br, 5);
            }
        }
        if (br->err) return false;
    }
    return true;
}

typedef enum {
    MD_NONE = 0,
    MD_STRING,
    MD_VALUE,
    MD_NODE,
} md_kind_t;

typedef struct {
    md_kind_t kind;
    size_t str_offset;
    uint32_t str_len;
    uint32_t val_type;
    uint32_t val_id;
    uint32_t ref_start;
    uint32_t ref_count;
} md_node_t;

enum { MAX_BODIES = 2048 };

typedef struct {
    nm_air_module_t *mod;
    abbrev_list_t blockinfo[32];

    uint32_t type_cap;
    uint32_t func_param_cap;
    uint32_t val_cap;
    uint32_t inst_cap;
    uint32_t arg_cap;

    // Metadata storage (module-level only; function-local MD ignored)
    md_node_t *md;
    uint32_t md_count, md_cap;
    uint32_t *md_refs;
    uint32_t md_ref_count, md_ref_cap;
    char *md_strbuf;
    size_t md_str_len, md_str_cap;

    char pending_named_md[128];
    uint32_t air_kernel_md_nodes[16];
    uint32_t air_kernel_md_count;
    uint32_t *fc_nodes;
    bool constants_only;

    // Scratch operand buffer
    uint64_t *ops;
    uint32_t ops_cap;

    // Current constants type
    uint32_t const_cur_type;
    // Body order excludes declarations. Initializers may precede the entry.
    unsigned bodies[MAX_BODIES], body_count, next_body;
    bitreader_t body[MAX_BODIES];
    unsigned body_width[MAX_BODIES];
    bool decoded_kernel_body;

    char *err;
    size_t err_cap;
} decoder_t;

static void dec_err(decoder_t *d, const char *msg) {
    if (d->err && d->err_cap && d->err[0] == '\0') {
        snprintf(d->err, d->err_cap, "%s", msg);
    }
}

static bool ensure_ops(decoder_t *d, uint32_t need) {
    if (need <= d->ops_cap) return true;
    uint32_t ncap = d->ops_cap ? d->ops_cap : 64;
    while (ncap < need) ncap *= 2;
    uint64_t *n = (uint64_t *)realloc(d->ops, ncap * sizeof(*n));
    if (!n) return false;
    d->ops = n;
    d->ops_cap = ncap;
    return true;
}

static bool push_type(decoder_t *d, const nm_bc_type_t *t) {
    if (d->mod->type_count == d->type_cap) {
        uint32_t ncap = d->type_cap ? d->type_cap * 2 : 32;
        nm_bc_type_t *n = (nm_bc_type_t *)realloc(d->mod->types, ncap * sizeof(*n));
        if (!n) return false;
        d->mod->types = n;
        d->type_cap = ncap;
    }
    d->mod->types[d->mod->type_count++] = *t;
    return true;
}

static bool push_func_param(decoder_t *d, uint32_t ty) {
    if (d->mod->func_param_count == d->func_param_cap) {
        uint32_t ncap = d->func_param_cap ? d->func_param_cap * 2 : 16;
        uint32_t *n = (uint32_t *)realloc(d->mod->func_params, ncap * sizeof(*n));
        if (!n) return false;
        d->mod->func_params = n;
        d->func_param_cap = ncap;
    }
    d->mod->func_params[d->mod->func_param_count++] = ty;
    return true;
}

static uint32_t push_value(decoder_t *d, uint32_t type_id, bool is_const, int64_t cval) {
    if (d->mod->value_count == d->val_cap) {
        uint32_t ncap = d->val_cap ? d->val_cap * 2 : 64;
        nm_bc_value_t *n = (nm_bc_value_t *)realloc(d->mod->values, ncap * sizeof(*n));
        if (!n) return 0;
        d->mod->values = n;
        d->val_cap = ncap;
    }
    uint32_t id = d->mod->value_count++;
    d->mod->values[id] = (nm_bc_value_t){.name=""};
    d->mod->values[id].type_id = type_id;
    d->mod->values[id].is_const = is_const;
    d->mod->values[id].const_i64 = cval;
    return id;
}

static bool push_inst(decoder_t *d, const nm_bc_inst_t *in) {
    if (d->mod->inst_count == d->inst_cap) {
        uint32_t ncap = d->inst_cap ? d->inst_cap * 2 : 64;
        nm_bc_inst_t *n = (nm_bc_inst_t *)realloc(d->mod->insts, ncap * sizeof(*n));
        if (!n) return false;
        d->mod->insts = n;
        d->inst_cap = ncap;
    }
    d->mod->insts[d->mod->inst_count++] = *in;
    return true;
}

static bool push_md(decoder_t *d, const md_node_t *m) {
    if (d->md_count == d->md_cap) {
        uint32_t ncap = d->md_cap ? d->md_cap * 2 : 128;
        md_node_t *n = (md_node_t *)realloc(d->md, ncap * sizeof(*n));
        if (!n) return false;
        d->md = n;
        d->md_cap = ncap;
    }
    d->md[d->md_count++] = *m;
    return true;
}

static bool push_md_ref(decoder_t *d, uint32_t r) {
    if (d->md_ref_count == d->md_ref_cap) {
        uint32_t ncap = d->md_ref_cap ? d->md_ref_cap * 2 : 256;
        uint32_t *n = (uint32_t *)realloc(d->md_refs, ncap * sizeof(*n));
        if (!n) return false;
        d->md_refs = n;
        d->md_ref_cap = ncap;
    }
    d->md_refs[d->md_ref_count++] = r;
    return true;
}

static const char *copy_md_str(decoder_t *d, const uint8_t *s, uint32_t len) {
    if (d->md_str_len + len + 1 > d->md_str_cap) {
        size_t ncap = d->md_str_cap ? d->md_str_cap * 2 : 1024;
        while (ncap < d->md_str_len + len + 1) ncap *= 2;
        char *n = (char *)realloc(d->md_strbuf, ncap);
        if (!n) return NULL;
        d->md_strbuf = n;
        d->md_str_cap = ncap;
    }
    char *dst = d->md_strbuf + d->md_str_len;
    if (len) memcpy(dst, s, len);
    dst[len] = '\0';
    d->md_str_len += len + 1;
    return dst;
}

static bool handle_type_record(decoder_t *d, uint32_t code, const uint64_t *ops, uint32_t nops) {
    nm_bc_type_t t;
    memset(&t, 0, sizeof(t));
    t.kind = NM_TY_OTHER;
    switch (code) {
    case 1:  // NUMENTRY
        return true;
    case 2:  // VOID
        t.kind = NM_TY_VOID;
        return push_type(d, &t);
    case 3:  // FLOAT
        t.kind = NM_TY_FLOAT;
        t.bits = 32;
        return push_type(d, &t);
    case 23: // BFLOAT
        t.kind = NM_TY_BFLOAT;
        t.bits = 16;
        return push_type(d, &t);
    case 10: // HALF
        t.kind = NM_TY_HALF;
        t.bits = 16;
        return push_type(d, &t);
    case 7:  // INTEGER
        t.kind = NM_TY_INT;
        t.bits = (nops >= 1) ? (uint32_t)ops[0] : 32;
        return push_type(d, &t);
    case 8:  // POINTER (pointee_ty, addrspace)
        t.kind = NM_TY_PTR;
        t.bits = 64;
        t.elem_type = (nops >= 1) ? (uint32_t)ops[0] : 0;
        t.addr_space = (nops >= 2) ? (uint32_t)ops[1] : 0;
        return push_type(d, &t);
    case 11: // ARRAY
        if (nops != 2) return false;
        t.kind = NM_TY_ARRAY;
        t.bits = ops[0];
        t.elem_type = ops[1];
        return push_type(d, &t);
    case 12: // VECTOR (n, elem_ty)
        t.kind = NM_TY_VECTOR;
        t.bits = (nops >= 1) ? (uint32_t)ops[0] : 1;
        t.elem_type = (nops >= 2) ? (uint32_t)ops[1] : 0;
        return push_type(d, &t);
    case 18: case 20:
        if (!nops) return false;
        t.kind = NM_TY_STRUCT;
        t.bits = ops[0]; // packed
        t.param_start = d->mod->func_param_count;
        t.param_count = nops - 1;
        for (unsigned i = 1; i < nops; i++)
            if (!push_func_param(d, ops[i])) return false;
        return push_type(d, &t);
    case 21: // FUNCTION (isvararg, ret_ty, param0, param1, ...)
        t.kind = NM_TY_FUNC;
        t.elem_type = (nops >= 2) ? (uint32_t)ops[1] : 0;
        t.param_start = d->mod->func_param_count;
        t.param_count = (nops > 2) ? (nops - 2) : 0;
        for (uint32_t i = 2; i < nops; ++i) {
            if (!push_func_param(d, (uint32_t)ops[i])) return false;
        }
        return push_type(d, &t);
    case 16:
        t.kind = NM_TY_METADATA;
        return push_type(d, &t);
    case 4: case 5: case 6: case 9: case 13: case 14: case 15:
    case 19: case 22: case 24: case 25:
        // Other LLVM types that consume a TypeID slot (DOUBLE, LABEL, OPAQUE, ARRAY, STRUCT, METADATA, ...)
        return push_type(d, &t);
    default:
        // TYPE_CODE_STRUCT_NAME(19) does NOT produce a type entry; wait:
        // In LLVM Bitcode: STRUCT_NAME = 19 does NOT consume a type ID!
        return true;
    }
}

static bool handle_type_record_exact(decoder_t *d, uint32_t code, const uint64_t *ops, uint32_t nops) {
    // LLVM TypeCodes: 1=NUMENTRY, 19=STRUCT_NAME do NOT allocate a type ID.
    if (code == 1 || code == 19) return true;
    return handle_type_record(d, code, ops, nops);
}

static bool handle_metadata_record(decoder_t *d, uint32_t code, const uint64_t *ops, uint32_t nops,
                                   const uint8_t *blob, size_t blob_len, bool in_function) {
    if (in_function) return true; // Skip function-local debug/TBAA metadata

    if (code == 35 && blob && nops >= 2) {
        // METADATA_STRINGS: [count, offset_to_blob_payload]
        // Lengths are packed as 6-bit VBR values inside blob[0..str_off).
        uint32_t count = (uint32_t)ops[0];
        size_t str_off = (size_t)ops[1];
        if (str_off > blob_len) return false;
        bitreader_t lbr = { .buf = blob, .pos = 0, .end = str_off * 8u, .err = false };
        size_t cur_str = str_off;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t slen = br_vbr(&lbr, 6);
            if (lbr.err || slen > UINT32_MAX || slen > blob_len - cur_str) return false;
            const char *copied = copy_md_str(d, blob + cur_str, (uint32_t)slen);
            if (!copied) return false;
            md_node_t m;
            memset(&m, 0, sizeof(m));
            m.kind = MD_STRING;
            m.str_offset = copied - d->md_strbuf;
            m.str_len = (uint32_t)slen;
            if (!push_md(d, &m)) return false;
            cur_str += (size_t)slen;
        }
        return true;
    }
    if (code == 1) {
        // METADATA_STRING_OLD
        uint8_t tmp[512];
        uint32_t l = (nops < sizeof(tmp)) ? nops : (uint32_t)(sizeof(tmp) - 1);
        for (uint32_t i = 0; i < l; ++i) tmp[i] = (uint8_t)ops[i];
        const char *copied = copy_md_str(d, tmp, l);
        if (!copied) return false;
        md_node_t m = { .kind = MD_STRING, .str_offset = copied - d->md_strbuf, .str_len = l };
        return push_md(d, &m);
    }
    if (code == 2 && nops >= 2) {
        // METADATA_VALUE: [type_id, value_id]
        md_node_t m = { .kind = MD_VALUE, .val_type = (uint32_t)ops[0], .val_id = (uint32_t)ops[1] };
        return push_md(d, &m);
    }
    if (code == 3 || code == 5) {
        // METADATA_NODE / METADATA_DISTINCT_NODE (operands are 1-based MD indices, 0=null)
        md_node_t m;
        memset(&m, 0, sizeof(m));
        m.kind = MD_NODE;
        m.ref_start = d->md_ref_count;
        m.ref_count = nops;
        for (uint32_t i = 0; i < nops; ++i) {
            if (!push_md_ref(d, (uint32_t)ops[i])) return false;
        }
        return push_md(d, &m);
    }
    if (code == 4) {
        // METADATA_NAME (precedes METADATA_NAMED_NODE)
        uint32_t l = (nops < sizeof(d->pending_named_md) - 1) ? nops : (uint32_t)(sizeof(d->pending_named_md) - 1);
        for (uint32_t i = 0; i < l; ++i) d->pending_named_md[i] = (char)ops[i];
        d->pending_named_md[l] = '\0';
        return true;
    }
    if (code == 10) {
        // METADATA_NAMED_NODE (0-based MD indices!)
        if (!strcmp(d->pending_named_md,"air.function_constants") && nops) {
            if (d->fc_nodes || nops > 65536) return false;
            d->fc_nodes = calloc(nops,sizeof(*d->fc_nodes));
            if (!d->fc_nodes) return false;
            for (unsigned i=0; i<nops; i++) d->fc_nodes[i] = ops[i];
            d->mod->constant_count = nops;
        }
        nm_air_stage_t stage = NM_AIR_STAGE_UNKNOWN;
        if (!strcmp(d->pending_named_md, "air.kernel")) stage = NM_AIR_STAGE_KERNEL;
        if (!strcmp(d->pending_named_md, "air.vertex")) stage = NM_AIR_STAGE_VERTEX;
        if (!strcmp(d->pending_named_md, "air.fragment")) stage = NM_AIR_STAGE_FRAGMENT;
        if (stage != NM_AIR_STAGE_UNKNOWN) {
            if (d->air_kernel_md_count || nops != 1) return false;
            d->mod->stage = stage;
            d->air_kernel_md_nodes[d->air_kernel_md_count++] = (uint32_t)ops[0];
        }
        d->pending_named_md[0] = '\0';
        return true;
    }
    if (code == 38 || code == 39 || code == 6 || code == 7 || code == 8 || code == 9) {
        // INDEX_OFFSET(38), INDEX(39), KIND(6), ATTACHMENT(7) do not add MD nodes.
        return true;
    }
    // Other DI* metadata records consume an MD slot as placeholder.
    md_node_t m;
    memset(&m, 0, sizeof(m));
    m.kind = MD_NONE;
    return push_md(d, &m);
}

static bool handle_function_inst(decoder_t *d, uint32_t code, const uint64_t *ops, uint32_t nops) {
    uint32_t cur = d->mod->value_count;
    if (code == 1) {
        if (nops != 1 || !ops[0] || ops[0] > 16384) return false;
        d->mod->block_count = ops[0];
        return true;
    }
    if (code == 15 && !nops) {
        nm_bc_inst_t in = {.kind=NM_OP_UNREACHABLE};
        return push_inst(d,&in);
    }
    if (code == 58) {
        // Forward references carry their type and a modulo-2^32 delta.
        if (!nops || !ops[0] || ops[0]>UINT32_MAX) return false;
        bool forward = ops[0]>cur;
        if (nops!=(forward ? 2u : 1u) || (forward && ops[1]>=d->mod->type_count)) return false;
        nm_bc_inst_t in = {.kind=NM_OP_FREEZE,.op0=cur-ops[0]};
        in.dst_type = forward ? ops[1] : d->mod->values[in.op0].type_id;
        in.dst_val = push_value(d,in.dst_type,false,0);
        return push_inst(d,&in);
    }
    if (code == 19) {
        // ALLOCA uses an absolute count ID and an explicit element type.
        if (nops != 4 || ops[0] >= d->mod->type_count || ops[2] >= cur ||
            !(ops[3] & 64) || ops[1] >= d->mod->type_count ||
            d->mod->types[ops[1]].kind != NM_TY_INT) return false;
        nm_bc_inst_t in = {.kind=NM_OP_ALLOCA, .dst_type=ops[0], .op0=ops[2]};
        in.dst_val = push_value(d,in.dst_type,false,0);
        return push_inst(d,&in);
    }
    if (code == 12) {
        if (nops < 3 || nops > 259 || !(nops & 1) || ops[0] >= d->mod->type_count ||
            !ops[1] || ops[1] > cur) return false;
        nm_bc_inst_t in = {.kind=NM_OP_SWITCH,.op0=cur-ops[1],.subop=ops[2],.count=nops-3};
        for (unsigned i=0; i<in.count; i+=2) {
            if (ops[i+3]>=cur || !d->mod->values[ops[i+3]].is_const) return false;
            in.ids[i]=ops[i+3];
            in.ids[i+1]=ops[i+4];
        }
        return push_inst(d,&in);
    }
    if (code == 11) {
        if (nops != 1 && nops != 3) return false;
        // A zero relative ID refers to the next definition in serialization
        // order. Check the absolute ID once all blocks have been decoded.
        if (nops == 3 && ops[2] > UINT32_MAX) return false;
        nm_bc_inst_t in = {.kind = NM_OP_BR, .count = nops, .subop = ops[0],
            .flags = nops == 3 ? ops[1] : 0, .op0 = nops == 3 ? cur - ops[2] : 0};
        return push_inst(d, &in);
    }
    if (code == 16) {
        if (!(nops & 1) && nops) nops--; // optional fast math flags
        if (nops < 3 || nops > 257 || ops[0] >= d->mod->type_count) return false;
        nm_bc_inst_t in = {.kind = NM_OP_PHI, .dst_type = ops[0], .count = nops - 1};
        for (unsigned i = 1; i < nops; i += 2) {
            uint32_t diff = ops[i] >> 1;
            in.ids[i-1] = (ops[i] & 1) ? cur + diff : cur - diff;
            in.ids[i] = ops[i+1];
        }
        in.dst_val = push_value(d, in.dst_type, false, 0);
        return push_inst(d, &in);
    }
    if (code == 28 || code == 29 || code == 56) {
        unsigned n = code == 28 ? 2 : code == 29 ? 3 : 1;
        if (nops < (code == 56 ? 2u : 3u)) return false;
        bool forward = (code == 28 || code == 29) && ops[0] > cur;
        uint64_t pair[3];
        unsigned explicit_type = 0;
        if (forward) {
            if (nops < 4 || ops[1] >= d->mod->type_count) return false;
            explicit_type = ops[1];
            pair[0] = ops[0]; pair[1] = ops[2]; pair[2] = ops[3];
            ops = pair;
        }
        for (unsigned i = 0; i < n; i++)
            if (!ops[i] || ops[i] > UINT32_MAX ||
                (ops[i] > cur && !(forward && !i) && !(i && (code == 29 || code == 28)))) return false;
        nm_bc_inst_t in = {.kind = code == 28 ? NM_OP_CMP : code == 29 ? NM_OP_SELECT : NM_OP_NEG,
            .op0 = cur - ops[0], .op1 = n >= 2 ? cur - ops[1] : 0,
            .op2 = n == 3 ? cur - ops[2] : 0, .subop = n == 3 ? 0 : ops[n]};
        in.dst_type = forward ? explicit_type : d->mod->values[in.op0].type_id;
        if (code == 28) {
            if (in.dst_type >= d->mod->type_count) return false;
            const nm_bc_type_t *src = &d->mod->types[in.dst_type];
            for (unsigned j = 0; j < d->mod->type_count; j++) {
                const nm_bc_type_t *candidate = &d->mod->types[j];
                if (src->kind == NM_TY_VECTOR) {
                    if (candidate->kind != NM_TY_VECTOR || candidate->bits != src->bits ||
                        candidate->elem_type >= d->mod->type_count) continue;
                    candidate = &d->mod->types[candidate->elem_type];
                }
                if (candidate->kind == NM_TY_INT && candidate->bits == 1) {
                    in.dst_type = j;
                    break;
                }
            }
        }
        in.dst_val = push_value(d, in.dst_type, false, 0);
        return push_inst(d, &in);
    }
    if (code == 10) {
        // INST_RET
        if (nops > 2 || (nops && (!ops[0] || ops[0] > UINT32_MAX))) return false;
        if (nops && (ops[0] > cur) != (nops == 2)) return false;
        if (nops == 2 && ops[1] >= d->mod->type_count) return false;
        nm_bc_inst_t in = { .kind = NM_OP_RET, .op0 = nops ? cur - ops[0] : 0 };
        return push_inst(d, &in);
    }
    if (code == 34) {
        if (nops < 4 || !(ops[1] & 32768)) return false;
        unsigned k = 2 + !!(ops[1] & 131072); // optional fast math flags
        if (nops < k + 2 || ops[k] >= d->mod->type_count || !ops[k+1] || ops[k+1] > cur)
            return false;
        const nm_bc_type_t *fn = &d->mod->types[ops[k]];
        nm_bc_inst_t in = {.kind = NM_OP_CALL, .subop = cur - ops[k+1],
                           .dst_type = fn->elem_type, .count = nops - k - 2};
        unsigned ty = d->mod->values[in.subop].type_id;
        if (ty >= d->mod->type_count) return false;
        const nm_bc_type_t *callee = &d->mod->types[ty];
        if (fn->kind != NM_TY_FUNC || in.count != fn->param_count || in.count > 128 ||
            (ty != ops[k] && (callee->kind != NM_TY_PTR || callee->elem_type != ops[k])) || in.dst_type >= d->mod->type_count)
            return false;
        // This void declaration only introduces alias analysis metadata.
        // Its operand belongs to the metadata namespace, never SSA.
        if (in.count == 1 && d->mod->types[in.dst_type].kind == NM_TY_VOID &&
            !strcmp(d->mod->values[in.subop].name,"llvm.experimental.noalias.scope.decl")) {
            unsigned param = d->mod->func_params[fn->param_start];
            return param < d->mod->type_count && d->mod->types[param].kind == NM_TY_METADATA;
        }
        for (unsigned i = 0; i < in.count; i++) {
            uint64_t rel = ops[k+2+i];
            if (!rel || rel > UINT32_MAX) return false;
            in.ids[i] = cur - rel;
        }
        in.op0 = in.ids[0];
        in.op1 = in.ids[1];
        in.op2 = in.ids[2];
        if (d->mod->types[in.dst_type].kind != NM_TY_VOID)
            in.dst_val = push_value(d, in.dst_type, false, 0);
        return push_inst(d, &in);
    }
    if (code == 6 || code == 7 || code == 8 || code == 26 || code == 27) {
        // A forward first operand carries an extra type ID. The relative
        // offset is modulo 2^32. Other operands have an implied type.
        bool forward = (code == 26 && (nops == 3 || nops == 4) && ops[0] > cur) ||
                       ((code == 8 || code == 6 || code == 7) && nops == (code == 6 ? 3u : 4u) && ops[0] > cur);
        uint32_t explicit_type = forward ? ops[1] : 0;
        uint64_t normalized[3];
        if (forward) {
            normalized[0]=ops[0]; normalized[1]=ops[2];
            if (nops == 4) normalized[2]=ops[3];
            ops=normalized;
            nops--;
        }
        bool deep = (code == 27 && nops == 5) || (code == 26 && nops == 4);
        if (deep) nops--;
        bool nested = (code == 26 && nops == 3) || (code == 27 && nops == 4);
        if (nested) nops--;
        if (nops != (code == 6 || code == 26 ? 2u : 3u)) return false;
        unsigned ids = nops - (code >= 26);
        for (unsigned i = 0; i < ids; i++)
            if (!ops[i] || ops[i] > UINT32_MAX ||
                (ops[i] > cur && !(forward && !i) && !(i && (code == 6 || code == 7)))) return false;
        nm_bc_inst_t in = {.op0 = cur - ops[0], .op1 = ids >= 2 ? cur - ops[1] : 0,
                           .op2 = ids == 3 ? cur - ops[2] : 0};
        uint32_t ty = forward ? explicit_type : d->mod->values[in.op0].type_id;
        if (ty >= d->mod->type_count) return false;
        const nm_bc_type_t *type = &d->mod->types[ty];
        if (code >= 26) {
            if (type->kind == NM_TY_ARRAY) {
                if (ops[ids] >= type->bits) return false;
            } else if (type->kind != NM_TY_STRUCT || ops[ids] >= type->param_count) return false;
            in.subop = ops[ids];
            uint32_t field = type->kind == NM_TY_ARRAY ? type->elem_type : d->mod->func_params[type->param_start + in.subop];
            for (unsigned level = 1; level <= (unsigned)nested + deep; level++) {
                if (field >= d->mod->type_count || ops[ids+level] >= UINT32_MAX) return false;
                const nm_bc_type_t *inner = d->mod->types+field;
                unsigned index = ops[ids+level];
                if (inner->kind == NM_TY_STRUCT && index < inner->param_count)
                    field = d->mod->func_params[inner->param_start+index];
                else if (inner->kind == NM_TY_ARRAY && index < inner->bits)
                    field = inner->elem_type;
                else return false;
                if (level == 1) in.flags = index+1;
                else in.ids[in.count++] = index;
            }
            if (code == 27 && field != d->mod->values[in.op1].type_id) return false;
            in.kind = code == 27 ? NM_OP_INSERT_VALUE : NM_OP_EXTRACT_VALUE;
            if (code == 26) ty = field;
        } else {
            if (type->kind != NM_TY_VECTOR || (type->bits > 256 || type->bits < 1)) return false;
            in.kind = code == 6 ? NM_OP_EXTRACT_ELEMENT :
                      code == 7 ? NM_OP_INSERT_ELEMENT : NM_OP_SHUFFLE;
            if (code == 8) {
                unsigned mask = d->mod->values[in.op2].type_id;
                if (mask >= d->mod->type_count) return false;
                unsigned width = d->mod->types[mask].bits;
                for (unsigned j = 0; j < d->mod->type_count; j++) {
                    const nm_bc_type_t *t = d->mod->types + j;
                    if (t->kind == NM_TY_VECTOR && t->bits == width && t->elem_type == type->elem_type)
                        ty = j;
                }
            }
            if (code == 6) ty = type->elem_type;
        }
        in.dst_type = ty;
        in.dst_val = push_value(d, ty, false, 0);
        return push_inst(d, &in);
    }
    if (code == 3 && nops >= 3) {
        // INST_CAST: [rel_val, dest_ty, cast_op]
        uint32_t src = cur - (uint32_t)ops[0];
        unsigned pos = 1 + (ops[0] > cur);
        if (nops <= pos+1) return false;
        uint32_t dst_ty = ops[pos];
        uint32_t cast_op = ops[pos+1];
        uint32_t dst = push_value(d, dst_ty, false, 0);
        nm_bc_inst_t in = {
            .kind = NM_OP_CAST, .dst_val = dst, .dst_type = dst_ty,
            .subop = cast_op, .op0 = src
        };
        return push_inst(d, &in);
    }
    if (code == 43 && nops >= 4 && nops <= 19) {
        // Each GEP operand is a relative value/type pair. Forward
        // references wrap at 32 bits and carry an explicit type ID.
        nm_bc_inst_t in = {.kind=NM_OP_GEP,.flags=ops[0],.dst_type=ops[1]};
        uint32_t ptr_ty = 0;
        for (unsigned k=2; k<nops;) {
            bool base = k == 2;
            uint64_t rel = ops[k++];
            if (!rel || rel > UINT32_MAX) return false;
            uint32_t id = cur - (uint32_t)rel;
            if (id >= cur && (k >= nops || ops[k] >= d->mod->type_count)) return false;
            uint32_t ty = id >= cur ? ops[k++] : d->mod->values[id].type_id;
            if (base) {
                in.op0 = id;
                ptr_ty = ty;
            } else in.ids[in.count++] = id;
        }
        if (!in.count) return false;
        in.op1 = in.ids[0];
        in.dst_val = push_value(d,ptr_ty,false,0);
        return push_inst(d,&in);
    }
    if (code == 20 && nops >= 3) {
        // INST_LOAD: [rel_ptr, ty, align, isvolatile]
        uint32_t ptr = cur - (uint32_t)ops[0];
        uint32_t load_ty = (uint32_t)ops[1];
        uint32_t dst = push_value(d, load_ty, false, 0);
        nm_bc_inst_t in = {
            .kind = NM_OP_LOAD, .dst_val = dst, .dst_type = load_ty, .op0 = ptr, .flags = ops[2]
        };
        return push_inst(d, &in);
    }
    if (code == 2 && nops >= 3) {
        // INST_BINOP: [rel_lhs, rel_rhs, opcode, (optional flags)]
        uint32_t lhs = cur - (uint32_t)ops[0];
        unsigned k = lhs >= cur ? 2 : 1;
        if (nops < k+2 || !ops[0] || ops[0] > UINT32_MAX || !ops[k] || ops[k] > UINT32_MAX) return false;
        uint32_t rhs = cur - (uint32_t)ops[k];
        uint32_t binop = ops[k+1];
        uint32_t flags = nops > k+2 ? ops[k+2] : 0;
        uint32_t res_ty = lhs < cur ? d->mod->values[lhs].type_id : ops[1];
        if (res_ty >= d->mod->type_count) return false;
        uint32_t dst = push_value(d, res_ty, false, 0);
        nm_bc_inst_t in = {
            .kind = NM_OP_BINOP, .dst_val = dst, .dst_type = res_ty,
            .subop = binop, .op0 = lhs, .op1 = rhs, .flags = flags
        };
        return push_inst(d, &in);
    }
    if (code == 44 && nops >= 3) {
        // INST_STORE: [rel_ptr, rel_val, align, isvolatile]
        uint32_t ptr = cur - (uint32_t)ops[0];
        uint32_t val = cur - (uint32_t)ops[1];
        nm_bc_inst_t in = {
            .kind = NM_OP_STORE, .op0 = ptr, .op1 = val, .flags = ops[2]
        };
        return push_inst(d, &in);
    }
    // Skipping an instruction can silently shift all subsequent SSA IDs.
    return false;
}

static uint64_t ops_safe_first(const uint64_t *ops) { return ops[0]; }

static bool ops_is_func_type(const decoder_t *d, uint32_t tid) {
    return tid < d->mod->type_count && d->mod->types[tid].kind == NM_TY_FUNC;
}

static bool walk_block(decoder_t *d, bitreader_t *br, unsigned abbrev_w, int block_id, bool in_function) {
    abbrev_list_t local = {0};
    if (block_id >= 0 && block_id < 32) {
        for (uint32_t i = 0; i < d->blockinfo[block_id].count; ++i) {
            if (!abbrev_list_push(&local, &d->blockinfo[block_id].items[i])) {
                free(local.items);
                return false;
            }
        }
    }
    int bi_cur = -1;
    bool ok = true;

    while (ok && br->pos < br->end && !br->err) {
        uint64_t aid = br_read(br, abbrev_w);
        if (br->err) { ok = false; break; }
        if (aid == 0) {
            br_align32(br);
            break;
        }
        if (aid == 1) {
            uint64_t sub_id = br_vbr(br, 8);
            uint64_t new_aw = br_vbr(br, 4);
            br_align32(br);
            uint64_t nwords = br_read(br, 32);
            if (br->err || br->pos + nwords * 32ull > br->end) { ok = false; break; }
            size_t sub_end = br->pos + (size_t)nwords * 32u;

            if (sub_id == BC_BLK_FUNCTION) {
                if (d->constants_only) { br->pos=sub_end; continue; }
                if (d->next_body >= d->body_count) { ok = false; break; }
                unsigned index = d->next_body++;
                unsigned id = d->bodies[index];
                d->body[index] = *br;
                d->body[index].end = sub_end;
                d->body_width[index] = new_aw;
                // Library slices have no stage metadata. Select their body by
                // exact export name once the trailing STRTAB has been read.
                if (!d->air_kernel_md_count) { br->pos = sub_end; continue; }
                {
                    unsigned n = d->air_kernel_md_nodes[0];
                    if (n >= d->md_count || !d->md[n].ref_count) { ok = false; break; }
                    unsigned ref = d->md_refs[d->md[n].ref_start];
                    if (!ref || ref > d->md_count) { ok = false; break; }
                    if (d->md[ref-1].val_id != id) { br->pos = sub_end; continue; }
                }
                d->mod->kernel_fn_val_id = id;
                d->mod->kernel_fn_type_id = d->mod->values[id].type_id;
            }
            if (sub_id == BC_BLK_FUNCTION && !d->decoded_kernel_body &&
                d->mod->kernel_fn_type_id < d->mod->type_count &&
                d->mod->types[d->mod->kernel_fn_type_id].kind == NM_TY_FUNC) {
                // Bind function parameters into value table right after module values
                d->mod->first_param_val_id = d->mod->value_count;
                const nm_bc_type_t *ft = &d->mod->types[d->mod->kernel_fn_type_id];
                d->mod->kernel_param_count = ft->param_count;
                for (uint32_t pi = 0; pi < ft->param_count; ++pi) {
                    uint32_t pty = d->mod->func_params[ft->param_start + pi];
                    push_value(d, pty, false, 0);
                }
                ok = walk_block(d, br, (unsigned)new_aw, (int)sub_id, true);
                d->decoded_kernel_body = true;
            } else if (sub_id == BC_BLK_BLOCKINFO || sub_id == BC_BLK_MODULE ||
                       sub_id == BC_BLK_TYPE || sub_id == BC_BLK_CONSTANTS ||
                       sub_id == BC_BLK_METADATA || sub_id == BC_BLK_STRTAB) {
                ok = walk_block(d, br, (unsigned)new_aw, (int)sub_id, in_function);
            }
            br->pos = sub_end;
            continue;
        }
        if (aid == 2) {
            abbrev_t a;
            if (!parse_abbrev_def(br, &a)) { ok = false; break; }
            if (block_id == BC_BLK_BLOCKINFO) {
                if (bi_cur >= 0 && bi_cur < 32) {
                    ok = abbrev_list_push(&d->blockinfo[bi_cur], &a);
                }
            } else {
                ok = abbrev_list_push(&local, &a);
            }
            continue;
        }

        uint32_t code = 0;
        uint32_t nops = 0;
        const uint8_t *blob = NULL;
        size_t blob_len = 0;

        if (aid == 3) {
            code = (uint32_t)br_vbr(br, 6);
            nops = (uint32_t)br_vbr(br, 6);
            if (br->err || !ensure_ops(d, nops)) { ok = false; break; }
            for (uint32_t i = 0; i < nops; ++i) d->ops[i] = br_vbr(br, 6);
        } else {
            uint64_t idx = aid - 4;
            if (idx >= local.count) { ok = false; break; }
            const abbrev_t *a = &local.items[idx];
            uint32_t total = 0;
            for (uint32_t fi = 0; fi < a->count; ) {
                const abbrev_field_t *f = &a->fields[fi];
                if (f->enc == BC_ENC_ARRAY) {
                    uint64_t cnt = br_vbr(br, 6);
                    if (fi + 1 >= a->count || br->err) { ok = false; break; }
                    if (!ensure_ops(d, total + (uint32_t)cnt)) { ok = false; break; }
                    const abbrev_field_t *ef = &a->fields[fi + 1];
                    for (uint64_t k = 0; k < cnt; ++k) {
                        d->ops[total++] = br_decode_scalar(br, ef);
                    }
                    fi += 2;
                } else if (f->enc == BC_ENC_BLOB) {
                    uint64_t cnt = br_vbr(br, 6);
                    br_align32(br);
                    size_t byte_off = br->pos >> 3;
                    if (br->err || byte_off + cnt > (br->end >> 3)) { ok = false; break; }
                    blob = br->buf + byte_off;
                    blob_len = (size_t)cnt;
                    br->pos += (size_t)cnt * 8u;
                    br_align32(br);
                    fi += 1;
                } else {
                    if (!ensure_ops(d, total + 1)) { ok = false; break; }
                    d->ops[total++] = br_decode_scalar(br, f);
                    fi += 1;
                }
            }
            if (!ok || br->err || total == 0) { ok = false; break; }
            code = (uint32_t)d->ops[0];
            nops = total - 1;
            if (nops) memmove(d->ops, d->ops + 1, nops * sizeof(uint64_t));
        }

        if (block_id == BC_BLK_BLOCKINFO) {
            if (code == 1 && nops >= 1) bi_cur = (int)ops_safe_first(d->ops);
        } else if (block_id == BC_BLK_TYPE) {
            ok = handle_type_record_exact(d, code, d->ops, nops);
        } else if (block_id == BC_BLK_MODULE) {
            if (code == 7 && nops >= 3) {
                unsigned id = push_value(d, d->ops[2], false, 0);
                d->mod->values[id].name_offset = d->ops[0];
                d->mod->values[id].name_size = d->ops[1];
                if (nops >= 4) d->mod->values[id].global_as = d->ops[3] >> 2;
                if (nops >= 5) d->mod->values[id].initializer = d->ops[4];
            } else if (code == 8 && nops >= 8) {
                // MODULE_CODE_FUNCTION: [strtab_off, strtab_sz, type_id, callingconv, isproto, ...]
                // Note: LLVM 14+ with STRTAB prefixes [strtab_off, strtab_sz] before type_id!
                // Detect whether ops[2] is a FUNC type ID or ops[0] is a FUNC type ID.
                uint32_t fn_ty = 0;
                bool is_proto = false;
                if (ops_is_func_type(d, (uint32_t)d->ops[2])) {
                    fn_ty = (uint32_t)d->ops[2];
                    is_proto = (d->ops[4] != 0);
                } else if (ops_is_func_type(d, (uint32_t)d->ops[0])) {
                    fn_ty = (uint32_t)d->ops[0];
                    is_proto = (d->ops[2] != 0);
                }
                uint32_t vid = push_value(d, fn_ty, false, 0);
                d->mod->values[vid].name_offset = d->ops[0];
                d->mod->values[vid].name_size = d->ops[1];
                if (!is_proto && !d->constants_only) {
                    if (d->body_count == MAX_BODIES) { dec_err(d,"too many function bodies"); ok = false; break; }
                    d->bodies[d->body_count++] = vid;
                }
            } else if (code == 16 && nops > 0) {
                // SOURCE_FILENAME (optional)
            }
        } else if (block_id == BC_BLK_STRTAB && code == 1 && blob) {
            for (unsigned j = 0; j < d->mod->value_count; j++) {
                nm_bc_value_t *v = &d->mod->values[j];
                if (!v->name_size || (d->constants_only && v->global_as!=2)) continue;
                if (v->name_offset > blob_len || v->name_size > blob_len - v->name_offset ||
                    v->name[0] || memchr(blob+v->name_offset,0,v->name_size)) { ok = false; break; }
                char *name = malloc((size_t)v->name_size+1);
                if (!name) { ok=false; break; }
                memcpy(name,blob+v->name_offset,v->name_size);
                name[v->name_size]=0;
                v->name=name;
            }
        } else if (block_id == BC_BLK_CONSTANTS) {
            if (code == 1 && nops >= 1) {
                d->const_cur_type = (uint32_t)d->ops[0];
            } else if (code == 2 || code == 3 || code == 26) {
                push_value(d, d->const_cur_type, true, 0);
            } else if (code == 4 && nops >= 1) {
                // Signed VBR decode: (v >> 1) ^ -(v & 1)
                uint64_t raw_v = d->ops[0];
                int64_t sv = (raw_v & 1u) ? -(int64_t)(raw_v >> 1) : (int64_t)(raw_v >> 1);
                push_value(d, d->const_cur_type, true, sv);
            } else if (code == 6 && nops == 1) {
                push_value(d, d->const_cur_type, true, (uint32_t)d->ops[0]);
            } else if (code == 12 || code == 20) {
                // Plain and inbounds constant GEP share the typed operand layout.
                // Preserve the base and resolve the address during lowering.
                if (nops < 3 || !(nops & 1)) { ok = false; break; }
                unsigned id = push_value(d,d->const_cur_type,false,0);
                if (d->ops[2] < id && nops <= 35) {
                    nm_bc_value_t *v = d->mod->values+id;
                    v->gep_base = d->ops[2]+1;
                    v->gep_type = d->ops[0];
                    for (unsigned i=4; i<nops; i+=2) {
                        if (d->ops[i] >= id) { v->gep_base=0; break; }
                        v->indices[v->num_indices++] = d->ops[i];
                    }
                }
            } else if (code == 11) {
                // Module constant expression cast. Preserve numbering, never fold as zero.
                unsigned id = push_value(d, d->const_cur_type, false, 0);
                if (nops == 3 && d->ops[0] == 11 && d->ops[2] < id)
                    d->mod->values[id].cast_source = d->ops[2] + 1;
            } else if (code == 7 || code == 22) {
                uint32_t id = push_value(d, d->const_cur_type, true, 0);
                if (d->const_cur_type >= d->mod->type_count) { ok = false; break; }
                if (d->mod->types[d->const_cur_type].kind != NM_TY_VECTOR) {
                    d->mod->values[id].is_const = code == 22;
                    continue;
                }
                if (!id || nops > 64) {
                    dec_err(d,"vector constant exceeds 64 lanes");
                    ok = false;
                    break;
                }
                for (unsigned i = 0; i < nops; i++) {
                    uint64_t v = d->ops[i];
                    if (code == 7) {
                        if (v >= id || !d->mod->values[v].is_const) { ok = false; break; }
                        v = d->mod->values[v].const_i64;
                    }
                    d->mod->values[id].lanes[i] = (uint32_t)v;
                }
            } else ok = false;
        } else if (block_id == BC_BLK_METADATA) {
            ok = handle_metadata_record(d, code, d->ops, nops, blob, blob_len, in_function);
        } else if (block_id == BC_BLK_FUNCTION && in_function) {
            ok = handle_function_inst(d, code, d->ops, nops);
        }
        if (!ok && d->err && d->err_cap && !*d->err)
            snprintf(d->err, d->err_cap, "block=%d record=%u operands=%u inst=%u",
                     block_id, code, nops, d->mod->inst_count);
    }

    free(local.items);
    return ok && !br->err;
}

static bool md_is_str(const decoder_t *d, uint32_t md1, const char *s) {
    if (md1 == 0 || md1 > d->md_count) return false;
    const md_node_t *m = &d->md[md1 - 1];
    return m->kind == MD_STRING && m->str_len == strlen(s) && strcmp(d->md_strbuf + m->str_offset, s) == 0;
}

static bool md_get_i64(const decoder_t *d, uint32_t md1, int64_t *out) {
    if (md1 == 0 || md1 > d->md_count) return false;
    const md_node_t *m = &d->md[md1 - 1];
    if (m->kind != MD_VALUE) return false;
    if (m->val_id >= d->mod->value_count || !d->mod->values[m->val_id].is_const) return false;
    *out = d->mod->values[m->val_id].const_i64;
    return true;
}

static bool semantic(const decoder_t *d, uint32_t id, char dst[96]) {
    if (!id || id > d->md_count) return false;
    const md_node_t *m = &d->md[id - 1];
    if (m->kind != MD_STRING || !m->str_len || m->str_len >= 96) return false;
    memcpy(dst, d->md_strbuf + m->str_offset, m->str_len + 1);
    return true;
}

// AIR metadata refers to the externally initialized object. Entry loads
// normally use the corresponding translation-unit-local static instead.
static bool parse_constants(decoder_t *d) {
    nm_air_module_t *m = d->mod;
    if (!m->constant_count) return true;
    m->constants = calloc(m->constant_count,sizeof(*m->constants));
    if (!m->constants) return false;
    for (size_t i=0; i<m->constant_count; i++) {
        nm_fc_decl *c = m->constants+i;
        c->initializer = UINT32_MAX;
        if (d->fc_nodes[i] >= d->md_count) continue;
        const md_node_t *n = d->md+d->fc_nodes[i];
        if (n->kind != MD_NODE || n->ref_count < 4) continue;
        const uint32_t *ref = d->md_refs+n->ref_start;
        int64_t index;
        if (!ref[0] || ref[0]>d->md_count || !md_get_i64(d,ref[3],&index) ||
            index < 0 || index > UINT16_MAX) continue;
        const md_node_t *v = d->md+ref[0]-1;
        if (v->kind != MD_VALUE || v->val_id >= m->first_param_val_id) continue;
        c->index = index;
        c->initializer = v->val_id;
        c->type = md_is_str(d,ref[1],"bool") ? NM_FC_BOOL :
                  md_is_str(d,ref[1],"int") ? NM_FC_I32 :
                  md_is_str(d,ref[1],"uint") ? NM_FC_U32 :
                  md_is_str(d,ref[1],"float") ? NM_FC_F32 :
                  md_is_str(d,ref[1],"half") ? NM_FC_HALF :
                  md_is_str(d,ref[1],"short") ? NM_FC_SHORT :
                  md_is_str(d,ref[1],"ushort") ? NM_FC_USHORT :
                  md_is_str(d,ref[1],"uchar") ? NM_FC_UCHAR :
                  md_is_str(d,ref[1],"long") ? NM_FC_LONG :
                  md_is_str(d,ref[1],"ulong") ? NM_FC_ULONG :
                  md_is_str(d,ref[1],"int4") ? NM_FC_INT4 :
                  md_is_str(d,ref[1],"float2") ? NM_FC_FLOAT2 :
                  md_is_str(d,ref[1],"float4") ? NM_FC_FLOAT4 :
                  md_is_str(d,ref[1],"short2") ? NM_FC_SHORT2 :
                  md_is_str(d,ref[1],"ushort2") ? NM_FC_USHORT2 :
                  md_is_str(d,ref[1],"uchar2") ? NM_FC_UCHAR2 :
                  md_is_str(d,ref[1],"uchar4") ? NM_FC_UCHAR4 : 0;
    }
    return true;
}

// Fixed texture arrays carry their count in both the spelling and
// the by-value pointer's pointee. Require the two representations to agree.
static bool fixed_half_textures(const nm_air_module_t *m, unsigned type, const char *name) {
    if (type>=m->type_count || m->types[type].kind!=NM_TY_PTR) return false;
    unsigned array=m->types[type].elem_type;
    if (array>=m->type_count || m->types[array].kind!=NM_TY_ARRAY ||
        !m->types[array].bits || m->types[array].bits>128) return false;
    char expected[64];
    snprintf(expected,sizeof(expected),"array<texture2d<half, sample>, %u>",m->types[array].bits);
    return !strcmp(name,expected);
}

static bool parse_air_entry_metadata(decoder_t *d) {
    // Each metallib slice has a single kernel, vertex or fragment entry.
    // Each kernel node is: !{ptr @fn, !{}, !{arg0_md, arg1_md, ...}}
    for (uint32_t k = 0; k < d->air_kernel_md_count; ++k) {
        uint32_t kn_idx = d->air_kernel_md_nodes[k];
        if (kn_idx >= d->md_count) continue;
        const md_node_t *kn = &d->md[kn_idx];
        if (kn->kind != MD_NODE || kn->ref_count < 3) continue;

        uint32_t fn = d->md_refs[kn->ref_start];
        if (!fn || fn > d->md_count || d->md[fn - 1].kind != MD_VALUE ||
            d->md[fn - 1].val_id != d->mod->kernel_fn_val_id) return false;
        for (unsigned i=3;i<kn->ref_count;i++) {
            unsigned ref=d->md_refs[kn->ref_start+i];
            if (md_is_str(d,ref,"early_fragment_tests")) d->mod->early_fragment_tests=true;
            if (!ref || ref>d->md_count) continue;
            const md_node_t *attr=d->md+ref-1;
            if (attr->kind!=MD_NODE || !attr->ref_count ||
                !md_is_str(d,d->md_refs[attr->ref_start],"air.max_work_group_size")) continue;
            int64_t limit;
            if (attr->ref_count!=2 || !md_get_i64(d,d->md_refs[attr->ref_start+1],&limit) ||
                limit<1 || limit>UINT32_MAX) return false;
            d->mod->max_work_group_size=limit;
        }
        if (d->mod->stage != NM_AIR_STAGE_KERNEL) {
            uint32_t list = d->md_refs[kn->ref_start + 1];
            unsigned ret = d->mod->types[d->mod->kernel_fn_type_id].elem_type;
            if (list && list <= d->md_count && !d->md[list-1].ref_count &&
                d->mod->stage == NM_AIR_STAGE_FRAGMENT && ret < d->mod->type_count &&
                d->mod->types[ret].kind == NM_TY_VOID) goto arguments;
            if (!list || list > d->md_count || !d->md[list-1].ref_count) {
                dec_err(d,"missing stage outputs");
                return false;
            }
            uint32_t field = d->md_refs[d->md[list - 1].ref_start];
            if (!field || field > d->md_count || !d->md[field - 1].ref_count) return false;
            const md_node_t *output = &d->md[field - 1];
            bool vs = d->mod->stage == NM_AIR_STAGE_VERTEX;
            if (vs && !md_is_str(d, d->md_refs[output->ref_start],
                           "air.position")) return false;
            unsigned count = d->md[list - 1].ref_count - 1;
            if (count > 16) return false;
            d->mod->varying_count = vs ? count : 0;
            d->mod->color_count = vs ? 0 : count + 1;
            if (!vs && count >= 8) return false;
            unsigned used = 0;
            for (unsigned j = 0; !vs && j <= count; j++) {
                unsigned id = d->md_refs[d->md[list-1].ref_start+j];
                if (!id || id > d->md_count) return false;
                const md_node_t *node = d->md + id - 1;
                int64_t index;
                unsigned start = node->ref_start;
                unsigned skip = node->ref_count && md_is_str(d,d->md_refs[start],"air.function_constant") ? 2 : 0;
                if (node->ref_count < skip+2 || !md_is_str(d,d->md_refs[start+skip],"air.render_target") ||
                    !md_get_i64(d,d->md_refs[start+skip+1],&index) ||
                    index < 0 || index >= 8 || (used & (1u << index))) return false;
                used |= 1u << index;
                d->mod->color_slot[j] = index;
            }
            for (unsigned j = 0; vs && j < count; j++) {
                uint32_t id = d->md_refs[d->md[list - 1].ref_start + j + 1];
                if (!id || id > d->md_count) return false;
                const md_node_t *node = &d->md[id - 1];
                unsigned start = node->ref_start;
                unsigned skip = node->ref_count && md_is_str(d,d->md_refs[start],"air.function_constant") ? 2 : 0;
                if (node->ref_count < skip+2) return false;
                start += skip;
                if (md_is_str(d,d->md_refs[start],"air.point_size")) {
                    d->mod->point_size_field = j+1;
                    continue;
                }
                if (!md_is_str(d,d->md_refs[start],"air.vertex_output") ||
                    !semantic(d,d->md_refs[start+1],d->mod->outputs[j])) return false;
            }
        }
arguments: ;
        uint32_t args_md1 = d->md_refs[kn->ref_start + 2];
        if (args_md1 == 0 || args_md1 > d->md_count) continue;
        const md_node_t *args_node = &d->md[args_md1 - 1];
        if (args_node->kind != MD_NODE) continue;

        d->mod->args = (nm_air_arg_t *)calloc(args_node->ref_count ? args_node->ref_count : 1,
                                              sizeof(nm_air_arg_t));
        if (!d->mod->args) return false;
        d->mod->arg_count = 0;

        for (uint32_t i = 0; i < args_node->ref_count; ++i) {
            uint32_t a1 = d->md_refs[args_node->ref_start + i];
            if (a1 == 0 || a1 > d->md_count) continue;
            const md_node_t *an = &d->md[a1 - 1];
            if (an->kind != MD_NODE || an->ref_count < 2) continue;

            nm_air_arg_t arg;
            memset(&arg, 0, sizeof(arg));
            bool resource_type = false;
            int64_t param_ord = 0;
            if (md_get_i64(d, d->md_refs[an->ref_start + 0], &param_ord)) {
                arg.param_index = (uint32_t)param_ord;
            }
            if (arg.param_index < d->mod->kernel_param_count) {
                uint32_t pvid = d->mod->first_param_val_id + arg.param_index;
                if (pvid < d->mod->value_count) arg.type_id = d->mod->values[pvid].type_id;
            }

            for (uint32_t j = 1; j < an->ref_count; ++j) {
                uint32_t tok = d->md_refs[an->ref_start + j];
                if (md_is_str(d,tok,"air.visible_function_table")) {
                    arg.kind = NM_ARG_FUNCTION_TABLE;
                } else if (md_is_str(d,tok,"air.imageblock")) {
                    arg.kind = NM_ARG_IMAGEBLOCK;
                } else if (md_is_str(d, tok, "air.render_target")) {
                    int64_t index;
                    if (j+1 >= an->ref_count ||
                        !md_get_i64(d,d->md_refs[an->ref_start+j+1],&index) ||
                        index < 0 || index >= 8) return false;
                    arg.buffer_index = index;
                    arg.kind = NM_ARG_TARGET;
                } else if (md_is_str(d, tok, "air.vertex_input")) {
                    arg.kind = NM_ARG_ATTRIBUTE;
                } else if (md_is_str(d, tok, "air.vertex_id")) {
                    arg.kind = NM_ARG_VERTEX_ID;
                } else if (md_is_str(d, tok, "air.instance_id")) {
                    arg.kind = NM_ARG_INSTANCE_ID;
                } else if (md_is_str(d,tok,"air.point_coord")) {
                    arg.kind = NM_ARG_POINT_COORD;
                } else if (md_is_str(d, tok, "air.position")) {
                    arg.kind = NM_ARG_POSITION;
                } else if (md_is_str(d, tok, "air.fragment_input")) {
                    arg.kind = NM_ARG_VARYING;
                    if (j + 3 >= an->ref_count ||
                        !semantic(d, d->md_refs[an->ref_start+j+1], arg.semantic)) return false;
                    arg.flat = md_is_str(d,d->md_refs[an->ref_start+j+2],"air.flat");
                    if (arg.flat) continue;
                    if (!md_is_str(d, d->md_refs[an->ref_start+j+2], "air.center") ||
                        (!md_is_str(d,d->md_refs[an->ref_start+j+3],"air.perspective") &&
                         !md_is_str(d,d->md_refs[an->ref_start+j+3],"air.no_perspective"))) return false;
                    arg.linear = md_is_str(d,d->md_refs[an->ref_start+j+3],"air.no_perspective");
                } else if (md_is_str(d, tok, "air.texture")) {
                    arg.kind = NM_ARG_TEXTURE;
                    arg.buffer_index = UINT32_MAX;
                } else if (md_is_str(d, tok, "air.sampler")) {
                    arg.kind = NM_ARG_SAMPLER;
                    arg.buffer_index = UINT32_MAX;
                } else if (md_is_str(d, tok, "air.arg_type_name") && j + 1 < an->ref_count) {
                    uint32_t name = d->md_refs[an->ref_start + j + 1];
                    arg.array_ref = name && name <= d->md_count && d->md[name-1].kind == MD_STRING &&
                        (!strncmp(d->md_strbuf + d->md[name-1].str_offset,"array_ref<",10) ||
                         !strncmp(d->md_strbuf + d->md[name-1].str_offset,"array<",6));
                    if (arg.kind == NM_ARG_TEXTURE && name && name <= d->md_count &&
                        d->md[name-1].kind == MD_STRING) {
                        const char *type = d->md_strbuf + d->md[name-1].str_offset;
                        arg.dimension = strstr(type,"texture2d_array<") ? NM_ARRAY :
                            (strstr(type,"texture2d<") || strstr(type,"depth2d<")) ? NM_2D : strstr(type,"texture3d<") ? NM_3D :
                            strstr(type,"texturecube<") ? NM_CUBE :
                            strstr(type,"texture2d_ms<") ? NM_2D_MS : NM_UNKNOWN;
                    }
                    resource_type = (arg.kind == NM_ARG_TEXTURE &&
                                     (md_is_str(d, name, "depth2d<float, sample>") ||
                                      md_is_str(d, name, "texture2d<float, sample>") ||
                                      md_is_str(d, name, "texture2d_ms<float, read>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<ushort, write>>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<ushort, sample>>") ||
                                      md_is_str(d, name, "texture2d_array<ushort, write>") ||
                                      md_is_str(d, name, "texture2d_array<ushort, sample>") ||
                                      md_is_str(d, name, "texture2d_array<int, write>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<half, sample>>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<half, write>>") ||
                                      md_is_str(d, name, "texture2d<int, write>") ||
                                      md_is_str(d, name, "texture2d<short, read>") ||
                                      md_is_str(d, name, "texture2d<short, sample>") ||
                                      md_is_str(d, name, "texture2d_array<int, sample>") ||
                                      md_is_str(d, name, "array_ref<texture2d<float, sample>>") ||
                                      md_is_str(d, name, "array_ref<texture2d<uint, write>>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<uint, write>>") ||
                                      md_is_str(d, name, "array_ref<texture2d<float, write>>") ||
                                      md_is_str(d, name, "array_ref<texture2d<half, sample>>") ||
                                      md_is_str(d, name, "array_ref<texture2d<half, read>>") ||
                                      (arg.array_ref && fixed_half_textures(d->mod,arg.type_id,
                                          d->md_strbuf+d->md[name-1].str_offset)) ||
                                      md_is_str(d, name, "array_ref<texture2d<half, write>>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<float, sample>>") ||
                                      md_is_str(d, name, "array_ref<texture2d_array<float, write>>") ||
                                      md_is_str(d, name, "texture2d<uint, write>") ||
                                      md_is_str(d, name, "texture2d<int, sample>") ||
                                      md_is_str(d, name, "texture2d_array<half, sample>") ||
                                      md_is_str(d, name, "texture2d_array<half, write>") ||
                                      md_is_str(d, name, "texture2d_array<uint, write>") ||
                                      md_is_str(d, name, "texture2d_array<uint, sample>") ||
                                      md_is_str(d, name, "texture2d_array<float, read_write>") ||
                                      md_is_str(d, name, "texture2d<short, write>") ||
                                      md_is_str(d, name, "texture2d<uint, sample>") ||
                                      md_is_str(d, name, "texture2d<float, read_write>") ||
                                      md_is_str(d, name, "texture2d<half, read_write>") ||
                                      md_is_str(d, name, "texture2d<uint, read>") ||
                                      md_is_str(d, name, "texture2d<ushort, read>") ||
                                      md_is_str(d, name, "texture2d<ushort, write>") ||
                                      md_is_str(d, name, "texture2d_array<float, write>") ||
                                      md_is_str(d, name, "texture2d_array<float, read>") ||
                                      md_is_str(d, name, "texture2d_array<float, sample>") ||
                                      md_is_str(d, name, "texture2d<float, read>") ||
                                      md_is_str(d, name, "texture2d<half, read>") ||
                                      md_is_str(d, name, "texture2d<float, write>") ||
                                      md_is_str(d, name, "texture2d<half, write>") ||
                                      md_is_str(d, name, "texture2d<half, sample>") ||
                                      md_is_str(d, name, "texture1d_array<float, sample>") ||
                                      md_is_str(d, name, "texture3d<float, write>") ||
                                      md_is_str(d, name, "texture3d<float, read>") ||
                                      md_is_str(d, name, "texturecube<float, write>") ||
                                      md_is_str(d, name, "texturecube<float, read>") ||
                                      md_is_str(d, name, "texturecube<float, sample>") ||
                                      md_is_str(d, name, "texture3d<half, sample>") ||
                                      md_is_str(d, name, "texture3d<float, sample>") ||
                                      md_is_str(d, name, "texture1d<float, sample>"))) ||
                                    (arg.kind == NM_ARG_SAMPLER && md_is_str(d, name, "sampler"));
                } else if (md_is_str(d, tok, "air.buffer") || md_is_str(d,tok,"air.indirect_buffer")) {
                    arg.kind = NM_ARG_BUFFER;
                    arg.indirect_buffer = md_is_str(d,tok,"air.indirect_buffer");
                } else if (arg.kind == NM_ARG_BUFFER && j+1 < an->ref_count &&
                           ((arg.indirect_buffer && md_is_str(d,tok,"air.struct_type_info")) || md_is_str(d,tok,"air.buffer_size") ||
                            md_is_str(d,tok,"air.arg_type_size") ||
                            md_is_str(d,tok,"air.arg_type_align_size"))) {
                    uint32_t ref = d->md_refs[an->ref_start+j+1];
                    int64_t value;
                    if (md_is_str(d,tok,"air.struct_type_info")) {
                        if (!ref || ref>d->md_count) return false;
                        const md_node_t *fields = d->md+ref-1;
                        // Reflect flat AIR64 argument records. Leave nested layouts opaque.
                        if (fields->kind!=MD_NODE || fields->ref_count%7 || fields->ref_count>28) continue;
                        for (unsigned k=0;k<fields->ref_count;k+=7) {
                            const uint32_t *f=d->md_refs+fields->ref_start+k;
                            int64_t off,size,id;
                            if (!md_get_i64(d,f[0],&off) || !md_get_i64(d,f[1],&size) ||
                                !md_is_str(d,f[5],"air.indirect_argument") || !f[6] || f[6]>d->md_count) break;
                            const md_node_t *field=d->md+f[6]-1;
                            const uint32_t *info=d->md_refs+field->ref_start;
                            if (field->kind!=MD_NODE || field->ref_count<4 ||
                                !md_is_str(d,info[2],"air.location_index") || !md_get_i64(d,info[3],&id) ||
                                off<0 || off>UINT32_MAX || size<=0 || size>UINT32_MAX || id<0 || id>UINT32_MAX ||
                                !(md_is_str(d,info[1],"air.buffer") || md_is_str(d,info[1],"air.indirect_constant"))) break;
                            arg.fields[k/7].offset=off;
                            arg.fields[k/7].size=size;
                            arg.fields[k/7].id=id;
                            arg.fields[k/7].pointer=md_is_str(d,info[1],"air.buffer");
                            arg.field_count++;
                        }
                        if (arg.field_count!=fields->ref_count/7) arg.field_count=0;
                    } else if (md_get_i64(d,ref,&value) && value>=0 && value<=UINT32_MAX) {
                        if (md_is_str(d,tok,"air.buffer_size") ||
                            (!arg.buffer_size && md_is_str(d,tok,"air.arg_type_size"))) arg.buffer_size=value;
                        if (md_is_str(d,tok,"air.arg_type_align_size")) arg.buffer_align=value;
                    }
                } else if (md_is_str(d,tok,"air.thread_index_in_quadgroup")) {
                    arg.kind = NM_ARG_QUAD_LANE;
                } else if (md_is_str(d,tok,"air.quadgroup_index_in_threadgroup")) {
                    arg.kind = NM_ARG_QUAD_ID;
                } else if (md_is_str(d,tok,"air.thread_index_in_threadgroup")) {
                    arg.kind = NM_ARG_LID;
                } else if (md_is_str(d,tok,"air.threads_per_threadgroup")) {
                    arg.kind = NM_ARG_SIZE;
                } else if (md_is_str(d,tok,"air.threads_per_simdgroup")) {
                    arg.kind = NM_ARG_SIMD_WIDTH;
                } else if (md_is_str(d,tok,"air.threads_per_grid")) {
                    arg.kind = NM_ARG_THREADS_GRID;
                } else if (md_is_str(d,tok,"air.threadgroups_per_grid")) {
                    arg.kind = NM_ARG_GRID;
                } else if (md_is_str(d,tok,"air.simdgroup_index_in_threadgroup")) {
                    arg.kind = NM_ARG_SGID;
                } else if (md_is_str(d,tok,"air.simdgroups_per_threadgroup")) {
                    arg.kind = NM_ARG_SGCOUNT;
                } else if (md_is_str(d,tok,"air.thread_index_in_simdgroup")) {
                    arg.kind = NM_ARG_LANE;
                } else if (md_is_str(d, tok, "air.thread_position_in_grid")) {
                    arg.kind = NM_ARG_THREAD_POSITION_IN_GRID;
                } else if (md_is_str(d, tok, "air.threadgroup_position_in_grid")) {
                    arg.kind = NM_ARG_THREADGROUP_POSITION_IN_GRID;
                } else if (md_is_str(d, tok, "air.thread_position_in_threadgroup")) {
                    arg.kind = NM_ARG_THREAD_POSITION_IN_THREADGROUP;
                } else if (md_is_str(d,tok,"air.sample")) {
                    arg.sampled = true;
                } else if (md_is_str(d, tok, "air.read_write") || md_is_str(d, tok, "air.write")) {
                    arg.writable = true;
                    arg.write_only = md_is_str(d,tok,"air.write");
                } else if (md_is_str(d, tok, "air.location_index") && j + 1 < an->ref_count) {
                    int64_t loc = 0;
                    if (md_get_i64(d, d->md_refs[an->ref_start + j + 1], &loc)) {
                        arg.buffer_index = (uint32_t)loc;
                    } else if (d->mod->stage == NM_AIR_STAGE_KERNEL && arg.kind == NM_ARG_TEXTURE) {
                        uint32_t ref = d->md_refs[an->ref_start+j+1];
                        if (!ref || ref > d->md_count || d->md[ref-1].kind != MD_VALUE) return false;
                        unsigned id = d->md[ref-1].val_id;
                        if (id >= d->mod->first_param_val_id || arg.param_index >= 111) return false;
                        const nm_bc_value_t *g = d->mod->values + id;
                        if (g->global_as != 2 || !g->initializer ||
                            (strncmp(g->name,"_ZL3",4) || g->name[4] < '2' || g->name[4] > '9' ||
                             strncmp(g->name+5,"__metal_implicit_attr_int_expr_",31))) return false;
                        // Offline binding table reserves BTIs 129..239 for
                        // symbolic texture locations. Keep the global for relocation.
                        arg.location_global = id+1;
                        arg.buffer_index = 128 + arg.param_index;
                    }
                    j++;
                } else if (md_is_str(d, tok, "air.address_space") && j + 1 < an->ref_count) {
                    int64_t as = 0;
                    if (md_get_i64(d, d->md_refs[an->ref_start + j + 1], &as)) {
                        arg.addr_space = (uint32_t)as;
                    }
                    j++;
                }
            }
            if ((arg.kind == NM_ARG_TEXTURE || arg.kind == NM_ARG_SAMPLER) &&
                (!resource_type || arg.buffer_index == UINT32_MAX)) return false;
            d->mod->args[d->mod->arg_count++] = arg;
        }
        return true;
    }
    return false;
}

static bool decode_body(decoder_t *d, unsigned j) {
    nm_air_module_t *root = d->mod;
    nm_air_module_t *h = &root->helpers[root->helper_count++];
    root->values[d->bodies[j]].helper_index=root->helper_count;
    h->types = root->types;
    h->type_count = root->type_count;
    h->func_params = root->func_params;
    h->func_param_count = root->func_param_count;
    h->stage = root->stage;
    h->kernel_fn_val_id = d->bodies[j];
    h->kernel_fn_type_id = root->values[d->bodies[j]].type_id;
    const nm_bc_type_t *ft = &h->types[h->kernel_fn_type_id];
    h->kernel_param_count = ft->param_count;
    h->first_param_val_id = h->value_count = root->first_param_val_id;
    h->values = calloc(h->value_count, sizeof(*h->values));
    if (!h->values) return false;
    memcpy(h->values, root->values, h->value_count * sizeof(*h->values));
    d->mod = h;
    d->val_cap = h->value_count;
    d->inst_cap = 0;
    for (unsigned p = 0; p < ft->param_count; p++)
        if (!push_value(d, h->func_params[ft->param_start+p], false, 0)) return false;
    if (!walk_block(d, &d->body[j], d->body_width[j], BC_BLK_FUNCTION, true))
        return false;
    d->mod = root;
    return true;
}

// Decode after STRTAB resolution. Walking the growing list also discovers
// nested calls, irrespective of definition order. Decode each body once.
static bool decode_helpers(decoder_t *d) {
    nm_air_module_t *root = d->mod;
    if (d->next_body != d->body_count) return false;
    if (d->body_count <= 1) return true;
    root->helpers = calloc(d->body_count, sizeof(*root->helpers));
    if (!root->helpers) return false;
    for (unsigned j=0;j<d->body_count;j++) {
        unsigned id=d->bodies[j];
        if (id>=root->first_param_val_id) return false;
        root->values[id].body_index=j+1;
    }
    if (root->constant_count) {
        for (unsigned j=0; j<d->body_count; j++) {
            unsigned id = d->bodies[j];
            if (id >= root->first_param_val_id ||
                strncmp(root->values[id].name,"_GLOBAL__sub_I_",15)) continue;
            if (!decode_body(d,j)) return false;
            if (!root->static_init) root->static_init = root->helpers;
            root->static_init_count++;
        }
    }
    for (unsigned k = 0; k <= root->helper_count; k++) {
        const nm_air_module_t *caller = k ? &root->helpers[k-1] : root;
        for (unsigned i = 0; i < caller->inst_count; i++) {
            const nm_bc_inst_t *call = &caller->insts[i];
            // A function can escape through a select without a direct call.
            bool select=call->kind==NM_OP_SELECT;
            if (!select && call->kind!=NM_OP_CALL) continue;
            for (unsigned alt=0;alt<(select ? 2u : 1u);alt++) {
                unsigned id=select ? (alt ? call->op1 : call->op0) : call->subop;
                if (id>=root->first_param_val_id) continue;
                const nm_bc_value_t *fn=root->values+id;
                if (!fn->body_index || fn->helper_index) continue;
                if (id==root->kernel_fn_val_id || !decode_body(d,fn->body_index-1)) return false;
            }
        }
    }
    return true;
}

static bool decode(bool constants_only, const uint8_t *bc, size_t len, const char *entry_name,
                      nm_air_module_t *out, char *err, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    if (err && err_cap) err[0] = '\0';
    if (!bc || len < 8 || bc[0] != 'B' || bc[1] != 'C' || bc[2] != 0xC0 || bc[3] != 0xDE) {
        if (err && err_cap) snprintf(err, err_cap, "invalid LLVM bitcode magic");
        return false;
    }
    if (entry_name) {
        snprintf(out->kernel_name, sizeof(out->kernel_name), "%s", entry_name);
    }

    decoder_t d;
    memset(&d, 0, sizeof(d));
    d.mod = out;
    d.constants_only = constants_only;
    d.err = err;
    d.err_cap = err_cap;

    bitreader_t br = { .buf = bc, .pos = 32, .end = len * 8, .err = false };
    bool ok = walk_block(&d, &br, 2, -1, false);

    if (constants_only) {
        out->first_param_val_id = out->value_count;
        ok = ok && parse_constants(&d);
        goto cleanup;
    }
    if (ok && !d.air_kernel_md_count && entry_name) {
        out->stage = NM_AIR_STAGE_UNKNOWN;
        for (unsigned j=0; j<d.body_count; j++) {
            unsigned id = d.bodies[j];
            if (strcmp(out->values[id].name,entry_name)) continue;
            out->kernel_fn_val_id = id;
            out->kernel_fn_type_id = out->values[id].type_id;
            if (!ops_is_func_type(&d,out->kernel_fn_type_id)) { ok = false; break; }
            const nm_bc_type_t *ft = out->types + out->kernel_fn_type_id;
            out->first_param_val_id = out->value_count;
            out->kernel_param_count = ft->param_count;
            for (unsigned p=0; p<ft->param_count; p++)
                push_value(&d,out->func_params[ft->param_start+p],false,0);
            ok = walk_block(&d,&d.body[j],d.body_width[j],BC_BLK_FUNCTION,true);
            d.decoded_kernel_body = ok;
            break;
        }
    }
    if (ok && entry_name && (out->kernel_fn_val_id >= out->value_count ||
        strcmp(entry_name, out->values[out->kernel_fn_val_id].name))) {
        dec_err(&d, "AIR function name does not match metallib");
        ok = false;
    }
    if (ok && !d.decoded_kernel_body) {
        dec_err(&d, "no kernel FUNCTION_BLOCK decoded");
        ok = false;
    }
    if (ok && d.air_kernel_md_count && !parse_air_entry_metadata(&d)) {
        dec_err(&d, "invalid AIR entry metadata");
        ok = false;
    }

    if (ok) ok = parse_constants(&d) && decode_helpers(&d);

    // Forward SSA IDs can only be checked once each body is complete.
    for (unsigned h=0; ok && h<=out->helper_count; h++) {
        const nm_air_module_t *m = h ? out->helpers+h-1 : out;
        for (unsigned i=0; ok && i<m->inst_count; i++) {
            const nm_bc_inst_t *in = m->insts+i;
            if (in->op0 >= m->value_count || in->op1 >= m->value_count ||
                in->op2 >= m->value_count || in->dst_type >= m->type_count) ok = false;
            if (in->kind == NM_OP_CALL || in->kind == NM_OP_PHI || in->kind == NM_OP_GEP)
                for (unsigned j=0; j<in->count; j += in->kind == NM_OP_PHI ? 2 : 1)
                    if (in->ids[j] >= m->value_count) ok = false;
            if (!ok) dec_err(&d,"unresolved AIR operand");
        }
    }
cleanup:
    free(d.fc_nodes);
    for (int i = 0; i < 32; ++i) free(d.blockinfo[i].items);
    free(d.md);
    free(d.md_refs);
    free(d.md_strbuf);
    free(d.ops);

    if (!ok) {
        nm_air_module_dispose(out);
        if (err && err_cap && err[0] == '\0') snprintf(err, err_cap, "AIR bitcode decode failed");
    }
    return ok;
}

bool nm_air_bc_decode(const uint8_t *bc, size_t len, const char *entry_name,
                      nm_air_module_t *out, char *err, size_t err_cap) {
    return decode(false,bc,len,entry_name,out,err,err_cap);
}

bool nm_air_bc_constants(const uint8_t *bc, size_t len, nm_air_module_t *out, char *err, size_t cap) {
    return decode(true,bc,len,NULL,out,err,cap);
}

void nm_air_module_dispose(nm_air_module_t *mod) {
    if (!mod) return;
    for (unsigned i = 0; i < mod->helper_count; i++) {
        free(mod->helpers[i].values);
        free(mod->helpers[i].insts);
    }
    free(mod->constants);
    free(mod->helpers);
    free(mod->types);
    free(mod->func_params);
    free(mod->args);
    for (unsigned i=0; i<mod->value_count; i++)
        if (mod->values[i].name[0]) free((void *)mod->values[i].name);
    free(mod->values);
    free(mod->insts);
    memset(mod, 0, sizeof(*mod));
}

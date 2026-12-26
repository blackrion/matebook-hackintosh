// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef NVMTL_AIR_BITCODE_H
#define NVMTL_AIR_BITCODE_H

// Read the module-level subset of LLVM bitcode used by AIR. No instruction
// decoding: the word count on FUNCTION_BLOCK lets us skip its entire body.
// Slices borrow the input until nvmtl_air_bc_dispose(). No partial results
// escape on malformed, unsupported or over-budget input.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    NVBC_MAX_BYTES = 64u << 20, NVBC_MAX_RECORDS = 1u << 19, NVBC_MAX_OPS = 1u << 16,
    NVBC_MAX_NODES = 1u << 17, NVBC_MAX_EDGES = 1u << 19, NVBC_MAX_FUNCTIONS = 1u << 15,
    NVBC_MAX_VALUES = 1u << 18, NVBC_MAX_ABBREVS = 64, NVBC_MAX_FIELDS = 64
};
enum { NVBC_TOP = -1, NVBC_INFO = 0, NVBC_MODULE = 8, NVBC_CONSTANTS = 11, NVBC_BODY = 12,
       NVBC_METADATA = 15, NVBC_TYPES = 17, NVBC_KINDS = 22, NVBC_STRTAB = 23 };
enum { NVBC_LITERAL, NVBC_FIXED, NVBC_VBR, NVBC_ARRAY, NVBC_CHAR6, NVBC_BLOB };
enum { NVBC_STRING = 1, NVBC_VALUE = 2, NVBC_NODE = 3, NVBC_NAME = 4, NVBC_DISTINCT = 5,
       NVBC_KIND = 6, NVBC_NAMED = 10, NVBC_STRINGS = 35 };

typedef struct { const uint8_t *data; uint32_t len; } nvbc_string;
typedef struct {
    nvbc_string name;
    uint32_t offset;
    bool declaration, exported, intrinsic;
} nvbc_function;
typedef struct {
    const char *stage;            // NVMTL stage, including "visible" for ci/intersection
    const char *metadata;         // exact suffix of the named !air.* node
    uint32_t function, node;
} nvbc_entry;
typedef struct {
    uint32_t kind;
    union {
        nvbc_string string;
        struct { uint32_t index, count; } refs;
        uint32_t value;
    };
} nvbc_md;
typedef struct {
    enum { NVBC_OTHER, NVBC_FUNCTION, NVBC_INT, NVBC_GLOBAL } kind;
    uint32_t index; // function ordinal, integer width or global address space
    union {
        int64_t integer;
        struct { uint32_t offset, len; } global;
    };
} nvbc_value;
typedef struct {
    nvbc_string strtab;
    nvbc_function *functions;
    nvbc_entry *entries;
    uint32_t function_count, entry_count;
    // NODE operands are one-based (0 is null). Named metadata uses zero-based IDs.
    nvbc_md *nodes;
    nvbc_value *values;
    uint32_t *edges;
    uint32_t node_count, value_count, edge_count;
} nvmtl_air_bc;

static inline void nvmtl_air_bc_dispose(nvmtl_air_bc *m) {
    free(m->functions); free(m->entries); free(m->nodes); free(m->values); free(m->edges);
    memset(m, 0, sizeof *m);
}

typedef struct { const uint8_t *data; size_t pos, end; bool error; } nvbc_bits;
typedef struct { uint64_t arg; unsigned encoding; } nvbc_field;
typedef struct { unsigned count; nvbc_field fields[]; } nvbc_abbrev;
typedef struct { nvbc_abbrev *defs[NVBC_MAX_ABBREVS]; unsigned count; } nvbc_table;
typedef struct {
    nvmtl_air_bc *m;
    nvbc_table *defaults[32];
    unsigned fn_cap, entry_cap, value_cap, node_cap, edge_cap, op_cap, type_cap;
    uint64_t *op;
    uint8_t *types;
    uint32_t type_count, type_expected, current_type;
    unsigned records, operands, bodies, definitions;
    bool module, version, named;
    const char *stage;
} nvbc_reader;

static inline uint32_t nvbc_u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// The input cap leaves ample room for bit positions, including on 32-bit hosts.
static inline uint32_t nvbc_take(nvbc_bits *b, unsigned width) {
    if (!width || width > 32 || width > b->end - b->pos) { b->error = true; return 0; }
    const uint8_t *p = b->data + (b->pos >> 3);
    unsigned shift = b->pos & 7;
    b->pos += width;
    uint64_t x = *p++;
    for (unsigned i = 8; i < shift + width; i += 8) x |= (uint64_t)*p++ << i;
    return (uint32_t)(x >> shift) & (UINT32_MAX >> (32 - width));
}

static inline uint64_t nvbc_vbr(nvbc_bits *b, unsigned width) {
    if (width < 2 || width > 32) { b->error = true; return 0; }
    uint32_t more = UINT32_C(1) << (width - 1);
    uint64_t v = 0;
    for (unsigned shift = 0; shift < 64; shift += width - 1) {
        uint32_t x = nvbc_take(b, width), val = x & (more - 1);
        if (val > (UINT64_MAX >> shift)) break;
        v |= (uint64_t)val << shift;
        if (!(x & more)) return v;
    }
    b->error = true;
    return 0;
}

static inline bool nvbc_align(nvbc_bits *b) {
    size_t pad = (32 - (b->pos & 31)) & 31;
    if (b->error || pad > b->end - b->pos) return false;
    b->pos += pad;
    return true;
}

// Caller checks count against its independent table limit before growing.
static inline void *nvbc_grow(void *p, unsigned *cap, unsigned count, size_t size) {
    if (count <= *cap) return p;
    unsigned c = *cap ? *cap * 2 : 16;
    if (c < count) c = count;
    void *next = realloc(p, c * size);
    if (next) *cap = c;
    return next;
}
#define NVBC_RESERVE(array, cap, count) do { \
    void *nvbc_new = nvbc_grow((array), &(cap), (count), sizeof *(array)); \
    if (!nvbc_new) return false; \
    (array) = nvbc_new; \
} while (0)

static inline void nvbc_clear(nvbc_table *t) {
    while (t->count) free(t->defs[--t->count]);
}

static inline bool nvbc_define(nvbc_bits *b, nvbc_table *t) {
    uint64_t count = nvbc_vbr(b, 5);
    if (!t || t->count == NVBC_MAX_ABBREVS || !count || count > NVBC_MAX_FIELDS) return false;
    nvbc_abbrev *a = malloc(sizeof *a + count * sizeof(nvbc_field));
    if (!a) return false;
    t->defs[t->count++] = a;   // freed on every exit, including bad definitions
    a->count = (unsigned)count;
    for (unsigned i = 0; i < count; i++) {
        nvbc_field *f = &a->fields[i];
        f->arg = 0;
        if (nvbc_take(b, 1)) {
            f->encoding = NVBC_LITERAL;
            f->arg = nvbc_vbr(b, 8);
        } else {
            f->encoding = nvbc_take(b, 3);
            switch (f->encoding) {
                case NVBC_FIXED: case NVBC_VBR:
                    f->arg = nvbc_vbr(b, 5);
                    if (!f->arg) f->encoding = NVBC_LITERAL;
                    else if (f->arg > 32 || (f->encoding == NVBC_VBR && f->arg < 2)) return false;
                    break;
                case NVBC_CHAR6: break;
                case NVBC_ARRAY: if (!i || i + 2 != count) return false; break;
                case NVBC_BLOB: if (!i || i + 1 != count) return false; break;
                default: return false;
            }
        }
        if (b->error || (i && a->fields[i-1].encoding == NVBC_ARRAY &&
            (f->encoding == NVBC_LITERAL || f->encoding == NVBC_BLOB))) return false;
    }
    return true;
}

static inline uint64_t nvbc_scalar(nvbc_bits *b, nvbc_field f) {
    switch (f.encoding) {
        case NVBC_LITERAL: return f.arg;
        case NVBC_FIXED: return nvbc_take(b, (unsigned)f.arg);
        case NVBC_VBR: return nvbc_vbr(b, (unsigned)f.arg);
        case NVBC_CHAR6: return (uint8_t)"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._"[nvbc_take(b, 6)];
        default: b->error = true; return 0;
    }
}

static inline bool nvbc_record(nvbc_reader *r, nvbc_bits *b, const nvbc_abbrev *a,
                               uint32_t *code, unsigned *n, nvbc_string *blob) {
    uint64_t c = a ? nvbc_scalar(b, a->fields[0]) : nvbc_vbr(b, 6);
    if (b->error || c > UINT32_MAX) return false;
    *code = (uint32_t)c;
    *n = 0;
    if (a && a->count > 1) NVBC_RESERVE(r->op, r->op_cap, a->count - 1);
    // An unabbreviated record has the same shape as an array of VBR6.
    for (unsigned i = 1; i < (a ? a->count : 2); i++) {
        nvbc_field f = a ? a->fields[i] : (nvbc_field){0, NVBC_ARRAY};
        if (f.encoding == NVBC_ARRAY) {
            uint64_t len = nvbc_vbr(b, 6);
            if (b->error || len > NVBC_MAX_OPS - *n || len > b->end - b->pos) return false;
            if (len) NVBC_RESERVE(r->op, r->op_cap, *n + (unsigned)len);
            nvbc_field elem = a ? a->fields[++i] : (nvbc_field){6, NVBC_VBR};
            for (unsigned j = 0; j < len; j++) {
                r->op[(*n)++] = nvbc_scalar(b, elem);
                if (b->error) return false;
            }
        } else if (f.encoding == NVBC_BLOB) {
            uint64_t len = nvbc_vbr(b, 6);
            if (!nvbc_align(b) || len > (b->end - b->pos) / 8) return false;
            *blob = (nvbc_string){b->data + b->pos / 8, (uint32_t)len};
            b->pos += (size_t)len * 8;
            if (!nvbc_align(b)) return false;
        } else {
            r->op[(*n)++] = nvbc_scalar(b, f);
            if (b->error) return false;
        }
    }
    r->operands += *n;
    return r->operands <= (1u << 23);
}

static inline const char *nvbc_stage(const uint64_t *op, unsigned n) {
    static const char *const names[] = {
        "vertex", "fragment", "kernel", "mesh", "object", "tile", "visible", "ci", "intersection"
    };
    if (n < 5 || n > 20 || op[0] != 'a' || op[1] != 'i' || op[2] != 'r' || op[3] != '.') return NULL;
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        if (strlen(names[i]) != n - 4) continue;
        unsigned j = 4;
        while (j < n && op[j] == (unsigned char)names[i][j-4]) j++;
        if (j == n) return names[i];
    }
    return NULL;
}

static inline bool nvbc_metadata(nvbc_reader *r, uint32_t code, unsigned n, nvbc_string blob) {
    nvmtl_air_bc *m = r->m;
    const uint64_t *op = r->op;
    if (r->named != (code == NVBC_NAMED) || (blob.data && code != NVBC_STRINGS)) return false;
    switch (code) {
        case NVBC_NAME:
            if (!n) return false;
            for (unsigned i = 0; i < n; i++) if (op[i] > UINT8_MAX) return false;
            r->named = true;
            r->stage = nvbc_stage(op, n);
            return true;
        case NVBC_NAMED: {
            r->named = false;
            for (unsigned i = 0; i < n; i++)
                if (op[i] >= m->node_count) return false;
            if (!r->stage || !n) return true;
            if (n > NVBC_MAX_FUNCTIONS - m->entry_count) return false;
            NVBC_RESERVE(m->entries, r->entry_cap, m->entry_count + n);
            const char *stage = (!strcmp(r->stage, "ci") || !strcmp(r->stage, "intersection"))
                ? "visible" : r->stage;
            for (unsigned i = 0; i < n; i++)
                m->entries[m->entry_count++] = (nvbc_entry){stage, r->stage, 0, (uint32_t)op[i]};
            return true;
        }
        case NVBC_STRINGS: {
            if (n != 2 || !op[0] || op[0] > NVBC_MAX_NODES - m->node_count ||
                !blob.data || op[1] > blob.len || op[0] > op[1] * 8 / 6) return false;
            nvbc_bits lengths = {blob.data, 0, (size_t)op[1] * 8, false};
            uint32_t pos = (uint32_t)op[1];
            NVBC_RESERVE(m->nodes, r->node_cap, m->node_count + (unsigned)op[0]);
            for (unsigned i = 0; i < op[0]; i++) {
                uint64_t len = nvbc_vbr(&lengths, 6);
                if (lengths.error || len > blob.len - pos) return false;
                m->nodes[m->node_count++] = (nvbc_md){.kind = NVBC_STRING,
                    .string = {blob.data + pos, (uint32_t)len}};
                pos += (uint32_t)len;
            }
            return pos == blob.len;
        }
        case NVBC_KIND: case 36: case 38: case 39: // attachments and bit offsets don't allocate IDs
            return true;
        case NVBC_NODE: case NVBC_DISTINCT: case NVBC_VALUE: break;
        default: return false; // never guess whether an unfamiliar record consumes a metadata ID
    }
    if (m->node_count == NVBC_MAX_NODES) return false;
    NVBC_RESERVE(m->nodes, r->node_cap, m->node_count + 1);
    nvbc_md *md = &m->nodes[m->node_count++];
    md->kind = code;
    if (code == NVBC_VALUE) {
        if (n != 2 || op[1] >= m->value_count || op[0] >= r->type_count) return false;
        md->value = (uint32_t)op[1];
    } else {
        if (n > NVBC_MAX_EDGES - m->edge_count) return false;
        md->refs.index = m->edge_count;
        md->refs.count = n;
        if (n) NVBC_RESERVE(m->edges, r->edge_cap, m->edge_count + n);
        for (unsigned i = 0; i < n; i++) {
            if (op[i] > NVBC_MAX_NODES) return false;
            m->edges[m->edge_count++] = (uint32_t)op[i];
        }
    }
    return true;
}

static inline bool nvbc_add_value(nvbc_reader *r, nvbc_value v) {
    nvmtl_air_bc *m = r->m;
    if (m->value_count == NVBC_MAX_VALUES) return false;
    NVBC_RESERVE(m->values, r->value_cap, m->value_count + 1);
    m->values[m->value_count++] = v;
    return true;
}

static inline bool nvbc_module_record(nvbc_reader *r, uint32_t code, unsigned n) {
    const uint64_t *op = r->op;
    nvmtl_air_bc *m = r->m;
    if (code == 1) { // VERSION 2: names live in the trailing STRTAB
        if (r->version || n != 1 || op[0] != 2) return false;
        r->version = true;
        return true;
    }
    if (!r->version) return false;
    switch (code) {
        case 7: { // GLOBALVAR, including predicates on conditional AIR arguments
            if (n < 8 || op[0] > UINT32_MAX || op[1] > UINT32_MAX ||
                op[2] >= r->type_count || op[3] > UINT32_MAX) return false;
            if (!(op[3] & 2)) return nvbc_add_value(r, (nvbc_value){0}); // implicit pointer type
            return nvbc_add_value(r, (nvbc_value){.kind = NVBC_GLOBAL, .index = (uint32_t)op[3] >> 2,
                .global = {(uint32_t)op[0], (uint32_t)op[1]}});
        }
        case 9: case 14: case 18: // old alias, alias, ifunc
            return nvbc_add_value(r, (nvbc_value){0});
        case 8: { // FUNCTION: strtab offset/length, type, cc, prototype, linkage, ..., visibility
            if (n < 10 || op[0] > UINT32_MAX || !op[1] || op[1] > NVBC_MAX_OPS ||
                op[2] >= r->type_count || op[4] > 1 || op[5] > 19 || op[9] > 2 ||
                m->function_count == NVBC_MAX_FUNCTIONS) return false;
            NVBC_RESERVE(m->functions, r->fn_cap, m->function_count + 1);
            uint32_t i = m->function_count++;
            nvbc_function *f = &m->functions[i];
            *f = (nvbc_function){.offset = (uint32_t)op[0], .name.len = (uint32_t)op[1],
                                  .declaration = op[4] != 0};
            // Match nvmtl_exported_defs: omit internal/private, hidden and available_externally.
            f->exported = !f->declaration && op[5] != 3 && op[5] != 9 && op[5] != 12 &&
                          op[5] != 13 && op[5] != 14 && op[9] != 1;
            if (!f->declaration) r->definitions++;
            return nvbc_add_value(r, (nvbc_value){.kind = NVBC_FUNCTION, .index = i});
        }
        case 2: case 3: case 4: case 5: case 6: case 11: case 12: case 13: case 15: case 16: case 17:
            return true;
        default: return false;
    }
}

static inline bool nvbc_visit(nvbc_reader *r, int id, uint32_t code, unsigned n, nvbc_string blob) {
    const uint64_t *op = r->op;
    switch (id) {
        case NVBC_MODULE: return !blob.data && nvbc_module_record(r, code, n);
        case NVBC_METADATA: return nvbc_metadata(r, code, n, blob);
        case NVBC_KINDS: return code == NVBC_KIND && n >= 2;
        case NVBC_STRTAB:
            if (r->m->strtab.data || code != 1 || n || !blob.data) return false;
            r->m->strtab = blob;
            return true;
        case NVBC_TYPES:
            if (code == 1) {
                if (n != 1 || !op[0] || op[0] > NVBC_MAX_VALUES || r->type_expected) return false;
                r->type_expected = (uint32_t)op[0];
                return true;
            }
            if (code == 19) return true; // STRUCT_NAME prefixes the following type
            if (!code || code > 26 || r->type_count >= r->type_expected) return false;
            NVBC_RESERVE(r->types, r->type_cap, r->type_count + 1);
            r->types[r->type_count++] = code == 7 && n == 1 && op[0] <= 64 ? (uint8_t)op[0] : 0;
            return true;
        case NVBC_CONSTANTS: {
            if (code == 1) {
                if (n != 1 || op[0] >= r->type_count) return false;
                r->current_type = (uint32_t)op[0];
                return true;
            }
            if (r->current_type >= r->type_count || code < 2 || code > 34) return false;
            nvbc_value v = {0};
            unsigned width = r->types[r->current_type];
            if (width && ((code == 2 && !n) || (code == 4 && n == 1))) {
                uint64_t raw = code == 2 ? 0 : op[0];
                v.kind = NVBC_INT;
                v.index = width;
                v.integer = raw == 1 ? INT64_MIN : (raw & 1) ? -(int64_t)(raw >> 1) : (int64_t)(raw >> 1);
            }
            return nvbc_add_value(r, v);
        }
        default: return false;
    }
}

static inline bool nvbc_walk(nvbc_reader *, nvbc_bits *, int, unsigned, unsigned);

static inline bool nvbc_subblock(nvbc_reader *r, nvbc_bits *b, int parent, unsigned depth) {
    uint64_t id = nvbc_vbr(b, 8);
    uint64_t width = nvbc_vbr(b, 4);
    if (!nvbc_align(b) || width < 2 || width > 32 || depth >= 3) return false;
    uint32_t words = nvbc_take(b, 32);
    if (b->error || !words || words > (b->end - b->pos) / 32) return false;
    nvbc_bits child = *b;
    b->pos += (size_t)words * 32;
    child.end = b->pos;
    // Only these two levels can contain the module records of interest. Do not
    // interpret function-local metadata/value numbers in the module namespace.
    if (parent == NVBC_TOP) {
        if (id == NVBC_MODULE) {
            if (r->module) return false;
            r->module = true;
        } else if (id == 13 || id == 25) return true; // identification, symbol table
        else if (id != NVBC_INFO && id != NVBC_STRTAB) return false;
    } else if (parent == NVBC_MODULE) {
        switch (id) {
            case NVBC_BODY: return ++r->bodies <= r->definitions;
            case NVBC_INFO: case NVBC_TYPES: case NVBC_METADATA: case NVBC_KINDS: break;
            case NVBC_CONSTANTS: r->current_type = UINT32_MAX; break;
            case 9: case 10: case 14: case 16: case 18: case 21: case 26: return true;
            default: return false;
        }
    } else return false;
    return nvbc_walk(r, &child, (int)id, (unsigned)width, depth + 1);
}

static inline bool nvbc_walk(nvbc_reader *r, nvbc_bits *b, int id, unsigned width, unsigned depth) {
    nvbc_table local;
    local.count = 0;
    nvbc_table *target = id == NVBC_INFO ? NULL : &local;
    const nvbc_table *shared = id > 0 ? r->defaults[id] : NULL;
    bool ok = false;
    while (b->pos < b->end) {
        if (++r->records > NVBC_MAX_RECORDS) goto done;
        uint32_t tag = nvbc_take(b, width);
        if (b->error) goto done;
        if (tag == 0) {
            ok = id != NVBC_TOP && nvbc_align(b) && b->pos == b->end && !r->named;
            goto done;
        }
        if (tag == 1) {
            if (!nvbc_subblock(r, b, id, depth)) goto done;
            continue;
        }
        if (id == NVBC_TOP) goto done;
        if (tag == 2) {
            if (!nvbc_define(b, target)) goto done;
            continue;
        }
        const nvbc_abbrev *a = NULL;
        if (tag >= 4) {
            uint32_t index = tag - 4, inherited = shared ? shared->count : 0;
            if (index < inherited) a = shared->defs[index];
            else if (index - inherited < local.count) a = local.defs[index - inherited];
            else goto done;
        }
        uint32_t code;
        unsigned n;
        nvbc_string blob = {0};
        if (!nvbc_record(r, b, a, &code, &n, &blob)) goto done;
        if (id == NVBC_INFO) {
            if (code == 1) { // SETBID selects the destination for subsequent definitions
                if (n != 1 || r->op[0] >= sizeof r->defaults / sizeof *r->defaults) goto done;
                nvbc_table **slot = &r->defaults[r->op[0]];
                if (!*slot) *slot = calloc(1, sizeof **slot);
                if (!(target = *slot)) goto done;
            } else if (code != 2 && code != 3) goto done;
        } else if (!nvbc_visit(r, id, code, n, blob)) goto done;
    }
    ok = id == NVBC_TOP;
done:
    nvbc_clear(&local);
    return ok;
}

static inline bool nvbc_resolve(nvbc_reader *r) {
    nvmtl_air_bc *m = r->m;
    if (!r->version || !m->strtab.data || !m->function_count ||
        r->type_count != r->type_expected || r->bodies != r->definitions) return false;
    for (unsigned i = 0; i < m->value_count; i++) {
        const nvbc_value *v = &m->values[i];
        if (v->kind == NVBC_GLOBAL && (v->global.offset > m->strtab.len ||
            v->global.len > m->strtab.len - v->global.offset)) return false;
    }
    size_t name_bytes = 0;
    for (unsigned i = 0; i < m->function_count; i++) {
        nvbc_function *f = &m->functions[i];
        uint32_t n = f->name.len;
        if (f->offset > m->strtab.len || n > m->strtab.len - f->offset ||
            (name_bytes += n) > (8u << 20)) return false;
        const uint8_t *p = f->name.data = m->strtab.data + f->offset;
        // Escapes and unquoted '-' differ between LLVM's printer and the
        // legacy symbol scanner. Delegate such symbols instead of guessing.
        for (unsigned j = 0; j < n; j++)
            if (p[j] < 32 || p[j] > 126 || p[j] == '"' || p[j] == '\\' || p[j] == '-') return false;
        f->intrinsic = (n >= 4 && !memcmp(p, "air.", 4)) || (n >= 5 && !memcmp(p, "llvm.", 5));
        if (f->intrinsic) f->exported = false;
    }
    for (unsigned i = 0; i < m->edge_count; i++)
        if (m->edges[i] > m->node_count) return false;
    unsigned root_edges = 0;
    for (unsigned i = 0; i < m->entry_count; i++) {
        nvbc_entry *e = &m->entries[i];
        const nvbc_md *root = &m->nodes[e->node];
        if (root->kind != NVBC_NODE || !root->refs.count ||
            (root_edges += root->refs.count) > NVBC_MAX_EDGES) return false;
        uint32_t ref = m->edges[root->refs.index];
        if (!ref || m->nodes[ref-1].kind != NVBC_VALUE) return false;
        const nvbc_value *v = &m->values[m->nodes[ref-1].value];
        if (v->kind != NVBC_FUNCTION || m->functions[v->index].declaration) return false;
        e->function = v->index;
        nvbc_string s = m->functions[v->index].name;
        if ((name_bytes += s.len) > (8u << 20)) return false;
        if (strcmp(e->stage, "visible")) {
            if (m->entry_count != 1 || memchr(s.data, ',', s.len) || memchr(s.data, '}', s.len)) return false;
        }
    }
    return true;
}

typedef enum { NVMTL_AIR_BC_FALLBACK, NVMTL_AIR_BC_OK } nvmtl_air_bc_status;

static inline nvmtl_air_bc_status nvmtl_air_bc_read(const void *bytes, size_t size, nvmtl_air_bc *out) {
    if (!out) return NVMTL_AIR_BC_FALLBACK;
    memset(out, 0, sizeof *out);
    if (!bytes || size < 4 || size > NVBC_MAX_BYTES) return NVMTL_AIR_BC_FALLBACK;
    const uint8_t *p = bytes;
    if (nvbc_u32(p) == 0x0b17c0deu) {
        if (size < 20 || nvbc_u32(p + 4)) return NVMTL_AIR_BC_FALLBACK;
        uint32_t off = nvbc_u32(p + 8), len = nvbc_u32(p + 12);
        if (off < 20 || off > size || len < 4 || len > size - off) return NVMTL_AIR_BC_FALLBACK;
        p += off;
        size = len;
    }
    if (nvbc_u32(p) != 0xdec04342u || (size & 3)) return NVMTL_AIR_BC_FALLBACK;
    nvbc_bits bits = {p, 32, size * 8, false};
    nvbc_reader r = {.m = out};
    bool ok = nvbc_walk(&r, &bits, NVBC_TOP, 2, 0) && nvbc_resolve(&r);
    for (unsigned i = 0; i < sizeof r.defaults / sizeof *r.defaults; i++) {
        if (r.defaults[i]) { nvbc_clear(r.defaults[i]); free(r.defaults[i]); }
    }
    free(r.types);
    free(r.op);
    if (!ok) nvmtl_air_bc_dispose(out);
    return ok ? NVMTL_AIR_BC_OK : NVMTL_AIR_BC_FALLBACK;
}
#undef NVBC_RESERVE
#endif

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "nvmtl_air_bitcode.h"
#include <assert.h>
#include <stdio.h>

// Construct small, portable bitstreams without a compiler, SDK or libLLVM.
typedef struct {
    uint8_t bytes[2048];
    unsigned pos, width;
} writer;
typedef struct { unsigned size_pos, width; } block;

static void put(writer *w, unsigned n, uint32_t v) {
    assert(n <= 32 && n + w->pos <= sizeof w->bytes * 8);
    for (unsigned i = 0; i < n; i++, w->pos++)
        w->bytes[w->pos / 8] |= ((v >> i) & 1) << (w->pos & 7);
}
static void vbr(writer *w, unsigned n, uint64_t v) {
    unsigned cont = 1u << (n - 1);
    do {
        unsigned chunk = (unsigned)v & (cont - 1);
        v >>= n - 1;
        put(w, n, v ? chunk | cont : chunk);
    } while (v);
}
static void align32(writer *w) { w->pos = (w->pos + 31) & ~31u; }
static void tag(writer *w, unsigned code) { put(w, w->width, code); }
static block enter(writer *w, unsigned id) {
    tag(w, 1); vbr(w, 8, id); vbr(w, 4, 4); align32(w);
    block b = {w->pos, w->width};
    put(w, 32, 0);
    w->width = 4;
    return b;
}
static void leave(writer *w, block b) {
    tag(w, 0); align32(w);
    unsigned pos = w->pos;
    w->pos = b.size_pos;
    put(w, 32, (pos - b.size_pos - 32) / 32);
    w->pos = pos;
    w->width = b.width;
}
static void record(writer *w, unsigned code, const unsigned *ops, unsigned n) {
    tag(w, 3); vbr(w, 6, code); vbr(w, 6, n);
    for (unsigned i = 0; i < n; i++) vbr(w, 6, ops[i]);
}
#define REC(w, code, ...) record(w, code, (unsigned[]){__VA_ARGS__}, sizeof((unsigned[]){__VA_ARGS__})/sizeof(unsigned))

static void literal(writer *w, unsigned code) { put(w, 1, 1); vbr(w, 8, code); }
static void encoding(writer *w, unsigned code, unsigned width) {
    put(w, 1, 0); put(w, 3, code);
    if (code == 1 || code == 2) vbr(w, 5, width);
}
static void blob(writer *w, const char *data, unsigned n) {
    vbr(w, 6, n); align32(w);
    for (unsigned i = 0; i < n; i++) put(w, 8, (uint8_t)data[i]);
    align32(w);
}
enum fault { GOOD, BAD_VALUE, BAD_REF, BAD_STRING, BAD_OFFSET, BAD_ABBREV, BAD_STAGE_ID,
             BAD_RECORD, BAD_VBR, BAD_BLOB, BAD_BODY, BAD_TYPE, BAD_BLOCK };
static unsigned make_bc(writer *w, const char *stage, enum fault fault) {
    memset(w, 0, sizeof *w);
    w->width = 2;
    put(w, 32, 0xdec04342);
    block module = enter(w, 8);
    REC(w, 1, 2);
    block info = enter(w, 0);
    REC(w, 1, 15);
    tag(w, 2); vbr(w, 5, 3); literal(w, 2);
    encoding(w, 1, 3); encoding(w, 2, fault == BAD_ABBREV ? 1 : 6);
    leave(w, info);
    block types = enter(w, 17);
    REC(w, 1, 3); REC(w, 21, 0, 1); REC(w, 7, 32); REC(w, 25, 0);
    leave(w, types);
    REC(w, 7, 28, 4, 1, 10, 0, 0, 0, 0);  // addrspace(2) global, value #0
    REC(w, 8, fault == BAD_OFFSET ? UINT32_MAX : 0, 4, 0, 0, 0, 0, 0, 0, 0, 0);
    REC(w, 8, 4, 6, 0, 0, 1, 0, 0, 0, 0, 0);
    REC(w, 8, 10, 4, 0, 0, 0, 3, 0, 0, 0, 0);
    REC(w, 8, 14, 7, 0, 0, 1, 0, 0, 0, 0, 0);
    REC(w, 8, 21, 7, 0, 0, 1, 0, 0, 0, 0, 0);
    block constants = enter(w, 11);
    REC(w, 1, 1); REC(w, 4, 84);
    leave(w, constants);
    block kinds = enter(w, 22);
    REC(w, 6, 0, 'd', 'b', 'g');
    leave(w, kinds);
    block metadata = enter(w, 15);
    // Local abbrev #5 follows the inherited #4. Two VBR6 string lengths (3,2).
    tag(w, 2); vbr(w, 5, 4); literal(w, 35); literal(w, 2); literal(w, 4); encoding(w, 5, 0);
    tag(w, 5); blob(w, fault == BAD_STRING ? "\207\0\0\0abcde" : "\203\0\0\0abcde", 9);
    tag(w, 4); put(w, 3, fault == BAD_TYPE ? 7 : 2); vbr(w, 6, fault == BAD_VALUE ? 99 : 1);
    tag(w, 4); put(w, 3, 1); vbr(w, 6, 6);
    REC(w, 3, 3, 6, fault == BAD_REF ? UINT32_MAX : 7); // root, forward references
    record(w, 3, NULL, 0);
    REC(w, 3, 4, 1, 2);
    REC(w, 5, 8); // unrelated self-referencing distinct node
    tag(w, 2); vbr(w, 5, 3); literal(w, 4); encoding(w, 3, 0); encoding(w, 4, 0);
    const char *alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";
    tag(w, 6); vbr(w, 6, strlen(stage));
    for (const char *p = stage; *p; ++p) put(w, 6, (unsigned)(strchr(alphabet, *p) - alphabet));
    REC(w, 10, fault == BAD_STAGE_ID ? 200 : 4);
    if (fault == BAD_RECORD) REC(w, 255, 1);
    if (fault == BAD_VBR) { tag(w, 3); for (int i = 0; i < 20; i++) put(w, 6, 63); }
    if (fault == BAD_BLOCK) { block nested = enter(w, 8); leave(w, nested); }
    leave(w, metadata);
    for (int i = 0; i < (fault == BAD_BODY ? 1 : 2); i++) {
        block body = enter(w, 12); REC(w, 1, 1); leave(w, body);
    }
    leave(w, module);
    block strings = enter(w, 23);
    tag(w, 2); vbr(w, 5, 2); literal(w, 1); encoding(w, 5, 0);
    tag(w, 4);
    if (fault == BAD_BLOB) vbr(w, 6, UINT64_MAX);
    else blob(w, "testhelperprivair.addllvm.xxpred", 32);
    leave(w, strings);
    return w->pos / 8;
}

static void check(const void *data, size_t len, const char *stage, const char *metadata) {
    nvmtl_air_bc m;
    assert(nvmtl_air_bc_read(data, len, &m) == NVMTL_AIR_BC_OK);
    assert(m.entry_count == 1 && m.function_count == 5 && !strcmp(m.entries[0].stage, stage));
    assert(!strcmp(m.entries[0].metadata, metadata));
    assert(m.entries[0].function == 0 && m.entries[0].node == 4);
    assert(m.values[0].kind == NVBC_GLOBAL && m.values[0].index == 2 && m.values[0].global.len == 4);
    assert(!memcmp(m.strtab.data + m.values[0].global.offset, "pred", 4));
    assert(m.functions[0].exported && m.functions[0].name.len == 4 && !memcmp(m.functions[0].name.data, "test", 4));
    assert(m.functions[1].declaration && !m.functions[1].intrinsic && !memcmp(m.functions[1].name.data, "helper", 6));
    assert(!m.functions[2].declaration && !m.functions[2].exported);
    assert(m.functions[3].intrinsic && m.functions[4].intrinsic);
    assert(m.node_count == 8 && m.nodes[7].kind == NVBC_DISTINCT && m.nodes[0].string.len == 3);
    assert(m.nodes[1].string.len == 2 && !memcmp(m.nodes[1].string.data, "de", 2));
    assert(m.values[m.nodes[3].value].kind == NVBC_INT && m.values[m.nodes[3].value].integer == 42);
    nvmtl_air_bc_dispose(&m);
}
static void reject(const void *data, size_t len) {
    nvmtl_air_bc m;
    assert(nvmtl_air_bc_read(data, len, &m) == NVMTL_AIR_BC_FALLBACK);
    assert(!m.nodes && !m.functions && !m.entries && !m.values && !m.edges);
    nvmtl_air_bc_dispose(&m);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t len) {
    nvmtl_air_bc m;
    if (nvmtl_air_bc_read(data, len, &m) == NVMTL_AIR_BC_OK) {
        for (unsigned i = 0; i < m.entry_count; i++) {
            assert(m.entries[i].function < m.function_count && m.entries[i].node < m.node_count);
            assert(m.functions[m.entries[i].function].name.len);
        }
    }
    nvmtl_air_bc_dispose(&m);
    return 0;
}

#ifndef NVMTL_BC_FUZZ
int main(void) {
    writer w;
    const char *stages[] = {"air.vertex", "air.fragment", "air.kernel", "air.mesh", "air.object",
                            "air.tile", "air.visible", "air.ci", "air.intersection"};
    for (unsigned i = 0; i < sizeof stages / sizeof *stages; i++) {
        unsigned len = make_bc(&w, stages[i], GOOD);
        check(w.bytes, len, i >= 6 ? "visible" : stages[i] + 4, stages[i] + 4);
    }
    for (int fault = BAD_VALUE; fault <= BAD_BLOCK; fault++) {
        unsigned len = make_bc(&w, "air.vertex", (enum fault)fault);
        reject(w.bytes, len);
    }
    unsigned len = make_bc(&w, "air.kernel", GOOD);
    uint8_t storage[sizeof w.bytes + 32] = {0}, *wrapper = storage + 1;
    uint32_t header[] = {0x0b17c0de, 0, 24, len, UINT32_MAX};
    memcpy(wrapper, header, sizeof header);
    memcpy(wrapper + 24, w.bytes, len);
    check(wrapper, len + 24, "kernel", "kernel");
    for (unsigned i = 0; i < len + 24; i++) reject(wrapper, i);
    for (unsigned i = 0; i < len; i++) reject(w.bytes, i);
    memset(wrapper + 8, 0xff, 8);
    reject(wrapper, len + 24);
    reject(NULL, 0);
    reject(w.bytes, SIZE_MAX);
    for (unsigned i = 0; i < len * 8; i++) {
        w.bytes[i/8] ^= 1u << (i & 7);
        LLVMFuzzerTestOneInput(w.bytes, len);
        w.bytes[i/8] ^= 1u << (i & 7);
    }
    puts("air_bitcode_test: raw, wrapped, BLOCKINFO, stages, symbols, graph and malformed inputs passed");
    return 0;
}
#endif

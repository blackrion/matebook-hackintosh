// SPDX-License-Identifier: MIT
#include "metallib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) {
        snprintf(err, cap, "%s", msg);
    }
}

static bool unwrap_llvm_bitcode(const uint8_t *slice, size_t slice_len,
                                const uint8_t **raw_out, size_t *raw_len_out,
                                char *err, size_t err_cap) {
    if (slice_len < 4) {
        set_err(err, err_cap, "bitcode slice too small");
        return false;
    }
    // Raw LLVM bitcode stream: 'B', 'C', 0xC0, 0xDE
    if (slice[0] == 'B' && slice[1] == 'C' && slice[2] == 0xC0 && slice[3] == 0xDE) {
        *raw_out = slice;
        *raw_len_out = slice_len;
        return true;
    }
    // Darwin/LLVM Bitcode Wrapper: magic 0x0B17C0DE, version, offset, size, cputype
    if (slice_len >= 20 && rd32(slice) == 0x0B17C0DEu) {
        uint32_t off = rd32(slice + 8);
        uint32_t sz = rd32(slice + 12);
        if ((uint64_t)off + (uint64_t)sz > slice_len || sz < 4) {
            set_err(err, err_cap, "bitcode wrapper bounds invalid");
            return false;
        }
        const uint8_t *inner = slice + off;
        if (inner[0] != 'B' || inner[1] != 'C' || inner[2] != 0xC0 || inner[3] != 0xDE) {
            set_err(err, err_cap, "bitcode wrapper does not contain BC\\xC0\\xDE");
            return false;
        }
        *raw_out = inner;
        *raw_len_out = sz;
        return true;
    }
    set_err(err, err_cap, "unrecognized bitcode magic");
    return false;
}

bool nm_metallib_parse(const uint8_t *buf, size_t len, nm_metallib_t *out, char *err, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    if (!buf || len < 88) {
        set_err(err, err_cap, "buffer too small for MTLB header");
        return false;
    }
    if (memcmp(buf, "MTLB", 4) != 0) {
        set_err(err, err_cap, "missing MTLB magic");
        return false;
    }

    uint64_t fn_off = rd64(buf + 24);
    uint64_t fn_sz  = rd64(buf + 32);
    uint64_t bc_off = rd64(buf + 72);
    uint64_t bc_sz  = rd64(buf + 80);

    if (fn_off > len || fn_sz > len - fn_off || fn_sz < 4) {
        set_err(err, err_cap, "function list out of bounds");
        return false;
    }
    if (bc_off > len || bc_sz > len - bc_off) {
        set_err(err, err_cap, "bitcode section out of bounds");
        return false;
    }

    // Function list starts with uint32_t entry_count, followed by fn_sz bytes of entries.
    if (fn_off + 4 > len || fn_sz > len - (fn_off + 4)) {
        set_err(err, err_cap, "function list payload out of bounds");
        return false;
    }
    size_t pos = (size_t)fn_off + 4;
    size_t end = (size_t)(fn_off + 4 + fn_sz);
    size_t cap = 4;
    out->functions = (nm_metallib_fn_t *)calloc(cap, sizeof(nm_metallib_fn_t));
    if (!out->functions) {
        set_err(err, err_cap, "out of memory");
        return false;
    }

    while (pos + 4 <= end) {
        uint32_t ent_sz = rd32(buf + pos);
        if (ent_sz < 8 || ent_sz > end - pos) {
            break;
        }
        size_t p = pos + 4;
        size_t e_end = pos + ent_sz;

        nm_metallib_fn_t fn;
        memset(&fn, 0, sizeof(fn));
        fn.stage = NM_AIR_STAGE_UNKNOWN;
        bool has_name = false, has_offt = false, has_mdsz = false;
        uint64_t rel_bc_off = 0, rel_bc_sz = 0;

        while (p + 4 <= e_end) {
            if (memcmp(buf + p, "ENDT", 4) == 0) {
                p += 4;
                break;
            }
            if (p + 6 > e_end) {
                nm_metallib_dispose(out);
                set_err(err, err_cap, "truncated TLV tag in function entry");
                return false;
            }
            const uint8_t *tag = buf + p;
            uint16_t tlen = rd16(buf + p + 4);
            p += 6;
            if (tlen > e_end - p) {
                nm_metallib_dispose(out);
                set_err(err, err_cap, "TLV payload exceeds entry bounds");
                return false;
            }
            if (memcmp(tag, "NAME", 4) == 0 && tlen > 0 && buf[p + tlen - 1] == '\0') {
                fn.name = (const char *)(buf + p);
                has_name = true;
            } else if (memcmp(tag, "TYPE", 4) == 0 && tlen >= 1) {
                uint8_t t = buf[p];
                fn.stage = (t <= 2) ? (nm_air_stage_t)t : NM_AIR_STAGE_UNKNOWN;
            } else if (memcmp(tag, "HASH", 4) == 0 && tlen == 32) {
                memcpy(fn.hash, buf + p, 32);
            } else if (memcmp(tag, "MDSZ", 4) == 0 && tlen == 8) {
                rel_bc_sz = rd64(buf + p);
                has_mdsz = true;
            } else if (memcmp(tag, "OFFT", 4) == 0 && tlen == 24) {
                rel_bc_off = rd64(buf + p + 16);
                has_offt = true;
            }
            p += tlen;
        }

        if (has_name && has_offt) {
            uint64_t slice_sz = has_mdsz ? rel_bc_sz : (bc_sz - rel_bc_off);
            if (rel_bc_off > bc_sz || slice_sz > bc_sz - rel_bc_off) {
                nm_metallib_dispose(out);
                set_err(err, err_cap, "function bitcode slice out of bounds");
                return false;
            }
            const uint8_t *raw = NULL;
            size_t raw_len = 0;
            if (!unwrap_llvm_bitcode(buf + bc_off + rel_bc_off, (size_t)slice_sz,
                                     &raw, &raw_len, err, err_cap)) {
                nm_metallib_dispose(out);
                return false;
            }
            fn.bitcode = raw;
            fn.bitcode_size = raw_len;

            if (out->function_count == cap) {
                cap *= 2;
                nm_metallib_fn_t *grown = (nm_metallib_fn_t *)realloc(out->functions, cap * sizeof(*grown));
                if (!grown) {
                    nm_metallib_dispose(out);
                    set_err(err, err_cap, "out of memory");
                    return false;
                }
                out->functions = grown;
            }
            out->functions[out->function_count++] = fn;
        }
        pos = e_end;
    }

    if (out->function_count == 0) {
        nm_metallib_dispose(out);
        set_err(err, err_cap, "no functions found in metallib");
        return false;
    }
    return true;
}

const nm_metallib_fn_t *nm_metallib_find(const nm_metallib_t *lib, const char *name) {
    if (!lib || !name) return NULL;
    for (size_t i = 0; i < lib->function_count; ++i) {
        if (lib->functions[i].name && strcmp(lib->functions[i].name, name) == 0) {
            return &lib->functions[i];
        }
    }
    return NULL;
}

void nm_metallib_dispose(nm_metallib_t *lib) {
    if (!lib) return;
    free(lib->functions);
    lib->functions = NULL;
    lib->function_count = 0;
}

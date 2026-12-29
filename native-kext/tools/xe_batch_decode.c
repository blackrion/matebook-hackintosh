// SPDX-License-Identifier: MIT
// Host-only offline Xe-LPG (8086:7D55, Gen12.5) batch & EU ISA disassembler/verifier
// backed directly by Mesa's official gen125.xml spec (libintel_decoder).
// Never linked into XeGraphics.kext, XeFramebuffer.kext, or XeMTLDriver.bundle.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../XeMTLDriver/Segment.h"
#include "decoder/intel_decoder.h"
#include "dev/intel_device_info.h"

enum { XE_DECODE_ARENA_BASE = 0x10000000ull, XE_DECODE_ARENA_BYTES = 0x7000u };

struct xe_arena_view {
    const uint8_t *bytes;
    uint32_t size;
    uint64_t base;
};

static struct intel_batch_decode_bo xe_get_bo(void *user_data, bool ppgtt, uint64_t addr) {
    (void)ppgtt;
    const struct xe_arena_view *a = (const struct xe_arena_view *)user_data;
    if (addr >= a->base && addr < a->base + a->size) {
        return (struct intel_batch_decode_bo){
            .addr = a->base,
            .map = a->bytes,
            .size = a->size,
        };
    }
    return (struct intel_batch_decode_bo){0};
}

static enum intel_engine_class xe_engine_class(uint32_t engine) {
    switch (engine) {
    case XeMIRender:
        return INTEL_ENGINE_CLASS_RENDER;
    case XeMICompute:
        return INTEL_ENGINE_CLASS_COMPUTE;
    default:
        return INTEL_ENGINE_CLASS_COPY;
    }
}

static int verify_instruction_walk(struct intel_spec *spec, enum intel_engine_class eng,
                                   const uint32_t *dw, uint32_t dwords, unsigned batch_index) {
    if (!dwords || dw[dwords - 1] != XeMIEnd) {
        fprintf(stderr, "batch #%u missing MI_BATCH_BUFFER_END\n", batch_index);
        return 1;
    }
    bool saw_work = false;
    uint32_t pos = 0;
    while (pos < dwords) {
        uint32_t word = dw[pos];
        if (word == 0) {
            pos++;
            continue;
        }
        struct intel_group *inst = intel_spec_find_instruction(spec, eng, dw + pos);
        if (!inst) {
            fprintf(stderr, "batch #%u engine=%d unknown gen125 opcode 0x%08x at dword %u\n",
                    batch_index, (int)eng, word, pos);
            return 1;
        }
        const char *name = intel_group_get_name(inst);
        int len = intel_group_get_length(inst, dw + pos);
        if (len <= 0 || (uint32_t)len > dwords - pos) {
            fprintf(stderr, "batch #%u instruction %s invalid length %d at dword %u/%u\n",
                    batch_index, name ? name : "?", len, pos, dwords);
            return 1;
        }
        if (name) {
            if (eng == INTEL_ENGINE_CLASS_COPY &&
                (!strcmp(name, "XY_BLOCK_COPY_BLT") || !strcmp(name, "XY_FAST_COLOR_BLT"))) {
                saw_work = true;
            } else if (eng == INTEL_ENGINE_CLASS_COMPUTE && !strcmp(name, "COMPUTE_WALKER")) {
                saw_work = true;
            } else if (eng == INTEL_ENGINE_CLASS_RENDER &&
                       (!strcmp(name, "3DPRIMITIVE") || !strcmp(name, "3DPRIMITIVE_EXTENDED"))) {
                saw_work = true;
            }
            if (!strcmp(name, "MI_BATCH_BUFFER_END")) {
                if (!saw_work) {
                    fprintf(stderr, "batch #%u engine=%d reached MI_BATCH_BUFFER_END without engine work packet\n",
                            batch_index, (int)eng);
                    return 1;
                }
                return 0;
            }
        }
        pos += (uint32_t)len;
    }
    fprintf(stderr, "batch #%u unterminated stream\n", batch_index);
    return 1;
}

int main(int argc, char **argv) {
    bool dump = false;
    if (argc == 4 && !strcmp(argv[1], "--dump")) {
        dump = true;
    } else if (!(argc == 4 && !strcmp(argv[1], "--verify"))) {
        fprintf(stderr, "usage: %s <--verify|--dump> <metal.exec> <mesa-genxml-dir>\n", argv[0]);
        return 2;
    }
    const char *exec_path = argv[2];
    const char *xml_dir = argv[3];

    struct intel_device_info devinfo;
    memset(&devinfo, 0, sizeof(devinfo));
    if (!intel_get_device_info_from_pci_id(0x7d55, &devinfo)) {
        fputs("xe_batch_decode: failed to load 8086:7d55 device info\n", stderr);
        return 3;
    }
    struct intel_spec *spec = intel_spec_load_filename(xml_dir, "gen125.xml");
    if (!spec) {
        fprintf(stderr, "xe_batch_decode: failed to load %s/gen125.xml\n", xml_dir);
        return 3;
    }

    FILE *f = fopen(exec_path, "rb");
    if (!f) {
        intel_spec_destroy(spec);
        perror(exec_path);
        return 4;
    }

    unsigned count = 0;
    unsigned total_dwords = 0;
    XeBatchExec cmd;
    int rc = 0;
    while (fread(&cmd, sizeof(cmd), 1, f) == 1) {
        if (cmd.opcode != XeBatchExecOpcode || cmd.bytes != sizeof(cmd) || cmd.engine > XeMICopy ||
            !cmd.batchBytes || (cmd.batchBytes & 3u) || cmd.batchBytes > 65536u) {
            fprintf(stderr, "xe_batch_decode: malformed XeBatchExec header at #%u\n", count);
            rc = 5;
            break;
        }
        uint32_t alloc_bytes = cmd.batchBytes < XE_DECODE_ARENA_BYTES ? XE_DECODE_ARENA_BYTES : cmd.batchBytes;
        uint8_t *buf = (uint8_t *)calloc(1, alloc_bytes);
        if (!buf || fread(buf, cmd.batchBytes, 1, f) != 1) {
            free(buf);
            fprintf(stderr, "xe_batch_decode: truncated payload at #%u\n", count);
            rc = 5;
            break;
        }
        enum intel_engine_class eng = xe_engine_class(cmd.engine);
        if (verify_instruction_walk(spec, eng, (const uint32_t *)buf, cmd.batchBytes / 4u, count) != 0) {
            free(buf);
            rc = 6;
            break;
        }
        FILE *sink = dump ? stdout : fopen("/dev/null", "w");
        if (!sink) {
            free(buf);
            rc = 7;
            break;
        }
        struct xe_arena_view view = {
            .bytes = buf,
            .size = alloc_bytes,
            .base = (uint64_t)XE_DECODE_ARENA_BASE + (uint64_t)cmd.batchResourceID * 0x100000ull,
        };
        struct intel_batch_decode_ctx ctx;
        enum intel_batch_decode_flags flags =
            (enum intel_batch_decode_flags)(INTEL_BATCH_DECODE_DEFAULT_FLAGS | INTEL_BATCH_DECODE_OFFSETS);
        intel_batch_decode_ctx_init_gen(&ctx, &devinfo, sink, flags, xml_dir, xe_get_bo, NULL, &view);
        ctx.engine = eng;
        if (dump) {
            fprintf(sink, "=== XeBatchExec #%u engine=%u bytes=%u ===\n", count, cmd.engine, cmd.batchBytes);
        }
        intel_print_batch(&ctx, (const uint32_t *)buf, cmd.batchBytes, view.base, false);
        intel_batch_decode_ctx_finish(&ctx);
        if (!dump) {
            fclose(sink);
        }
        total_dwords += cmd.batchBytes / 4u;
        count++;
        free(buf);
    }
    fclose(f);
    intel_spec_destroy(spec);
    if (rc != 0) return rc;
    if (count == 0) {
        fputs("xe_batch_decode: empty batch capture\n", stderr);
        return 8;
    }
    if (!dump) {
        printf("gen125.xml batch decoder: %u batches (%u DWORDs) across RCS0/CCS0/BCS0 verified\n",
               count, total_dwords);
    }
    return 0;
}

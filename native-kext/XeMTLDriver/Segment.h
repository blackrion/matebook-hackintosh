// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Family2 25G342 0x33a68: 24-byte header, 88-byte groups, up to six
// resource IDs per group. 0x45b1a walks 4-byte aligned commands.
// This subset pairs one group with a type-2 timestamp (0x45847).
// The concatenation is a fixture, not the outer QueueSubmitArgs ABI.
typedef struct {
    uint64_t tag;
    uint32_t begin, end, resources, groups;
    uint32_t ids[6];
    uint8_t opaque[62];
    uint16_t used;
} XeSegmentResourceList;
typedef struct {
    uint32_t opcode, bytes;
    uint64_t timestamp;
} XeKernelCommand;
typedef struct {
    XeSegmentResourceList list;
    XeKernelCommand command;
} XeSegment;

static inline uint32_t xeParseSegment(const void *data, size_t length) {
    if (!data || length != sizeof(XeSegment)) return 0;
    XeSegment s;
    __builtin_memcpy(&s, data, sizeof(s));
    if (s.list.resources != 1 || s.list.groups != 1 || s.list.used != 1 ||
        s.command.opcode != 2 || s.command.bytes != sizeof(s.command) || s.command.timestamp)
        return 0;
    if (s.list.tag || s.list.begin || s.list.end != sizeof(s.command)) return 0;
    for (unsigned i = 1; i < 6; ++i) if (s.list.ids[i]) return 0;
    for (unsigned i = 0; i < sizeof(s.list.opaque); ++i) if (s.list.opaque[i]) return 0;
    return s.list.ids[0];
}

// 25G342 DSC and Family2 44210/44292/451a5..451bb/46fb1/46fc3.
// Single-entry subset. Leave opaque words zero until their contract is known.
typedef struct {
    uint32_t first, second;
    uint64_t opaque[2];
} XeSubmitItem;
typedef struct {
    uint32_t reserved, count;
    XeSubmitItem item;
} XeSubmitArgs;
static inline int xeValidSubmit(const void *ptr, size_t len, uint32_t a, uint32_t b) {
    XeSubmitArgs args;
    if (!ptr || len != sizeof(args)) return 0;
    __builtin_memcpy(&args, ptr, sizeof(args));
    return !args.reserved && args.count == 1 && args.item.first && args.item.second &&
        args.item.first != args.item.second && !args.item.opaque[0] && !args.item.opaque[1] &&
        (!a || a == args.item.first) && (!b || b == args.item.second);
}


// Second shmem: 0x45fe2/45ffd, 0x460c9..4610d. Zero at +12 selects
// the single-block form (0x472dd). Command offsets index the first shmem.
typedef struct {
    uint64_t tag;
    uint32_t count, block;
    XeSegmentResourceList list;
} XeSegmentBlock;

static inline int xeSnapshotSubmit(const void *args, size_t bytes, uint32_t a, uint32_t b,
                                   const void *first, size_t n, const void *second, size_t m,
                                   XeSegment *out) {
    if (!first || !second || !out || !a || !b || n < sizeof(out->command) ||
        m < sizeof(XeSegmentBlock) || !xeValidSubmit(args, bytes, a, b)) return 0;
    XeSegmentBlock header;
    __builtin_memcpy(&header, second, sizeof(header));
    if (header.tag || header.count != 1 || header.block) return 0;
    out->list = header.list;
    __builtin_memcpy(&out->command, first, sizeof(out->command));
    return xeParseSegment(out, sizeof(*out)) != 0;
}

// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Family2 25G342 0x33a68: 24-byte header, 88-byte groups, up to six
// resource IDs per group. 0x45b1a walks 4-byte aligned commands.
// This subset pairs one group with a type-2 timestamp (0x45847).
// The concatenation is a fixture, not the outer QueueSubmitArgs ABI.
typedef struct {
    uint32_t reserved[4], resources, groups;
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
    for (unsigned i = 0; i < 4; ++i) if (s.list.reserved[i]) return 0;
    for (unsigned i = 1; i < 6; ++i) if (s.list.ids[i]) return 0;
    for (unsigned i = 0; i < sizeof(s.list.opaque); ++i) if (s.list.opaque[i]) return 0;
    return s.list.ids[0];
}

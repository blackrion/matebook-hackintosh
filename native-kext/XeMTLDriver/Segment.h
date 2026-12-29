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
// 4533f/453e6: scheduled and completed block-fence cookies respectively.
enum { XeScheduled=0x584501, XeCompleted=0x584502 };
typedef struct {
    uint32_t first, second;
    uint64_t opaque[2];
} XeSubmitItem;
typedef struct {
    uint32_t reserved, count;
    XeSubmitItem item;
} XeSubmitArgs;
// Live 25G342 submit framing. The parent owns all block cookies and shmem IDs.
static inline int xeSubmitFrame(const void *ptr,size_t bytes) {
    uint32_t count;
    if (!ptr || bytes<sizeof(XeSubmitArgs) || bytes>UINT32_MAX) return 0;
    __builtin_memcpy(&count,(const uint8_t *)ptr+4,4);
    return (bytes-8)%sizeof(XeSubmitItem)==0 && count==(bytes-8)/sizeof(XeSubmitItem);
}
// Single-item M1 fixture only.
static inline int xeValidSubmit(const void *ptr, size_t len, uint32_t a, uint32_t b) {
    XeSubmitArgs args;
    if (!ptr || len != sizeof(args)) return 0;
    __builtin_memcpy(&args, ptr, sizeof(args));
    return !args.reserved && args.count == 1 && args.item.first && args.item.second &&
        args.item.first != args.item.second && ((!args.item.opaque[0] && !args.item.opaque[1]) ||
        (args.item.opaque[0]==XeScheduled && args.item.opaque[1]==XeCompleted)) &&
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

// The two shmem objects remain a single SubmitItem. The second page
// carries one list header followed by ceil(resources/6) groups.
enum { XeMaxResources=32, XeMaxGroups=(XeMaxResources+5)/6 };
typedef struct {
    uint32_t ids[6];
    uint8_t opaque[62];
    uint16_t used;
} XeResourceGroup;
typedef struct {
    uint64_t tag;
    uint32_t count, block;
    uint64_t listTag;
    uint32_t begin, end, resources, groups;
    XeResourceGroup group[XeMaxGroups];
} XeBatchBlock;
typedef struct {
    XeKernelCommand command;
    uint32_t count, ids[XeMaxResources];
} XeBatch;
static inline int xeSnapshotBatch(const void *args,size_t bytes,uint32_t a,uint32_t b,
                                  const void *first,size_t n,const void *second,size_t m,
                                  XeBatch *out) {
    if (!a || !b || !xeValidSubmit(args,bytes,a,b) || !first || !second || !out ||
        n<sizeof(XeKernelCommand) || m<sizeof(XeSegmentBlock)) return 0;
    XeBatchBlock block={};
    __builtin_memcpy(&block,second,m<sizeof(block) ? m : sizeof(block));
    if (block.tag || block.count!=1 || block.block || block.listTag || block.begin ||
        block.end!=sizeof(XeKernelCommand) || !block.resources || block.resources>XeMaxResources ||
        block.groups!=(block.resources+5)/6 ||
        m<offsetof(XeBatchBlock,group)+block.groups*sizeof(XeResourceGroup)) return 0;
    XeBatch batch={};
    __builtin_memcpy(&batch.command,first,sizeof(batch.command));
    if (batch.command.opcode!=2 || batch.command.bytes!=sizeof(batch.command) || batch.command.timestamp) return 0;
    for (unsigned i=0;i<block.groups;i++) {
        const XeResourceGroup *g=block.group+i;
        unsigned remaining=block.resources-batch.count;
        if (g->used!=(remaining>6 ? 6 : remaining)) return 0;
        for (unsigned j=0;j<sizeof(g->opaque);j++) if (g->opaque[j]) return 0;
        for (unsigned j=0;j<6;j++) {
            uint32_t id=g->ids[j];
            if (j>=g->used) { if (id) return 0; continue; }
            if (!id) return 0;
            for (unsigned k=0;k<batch.count;k++) if (batch.ids[k]==id) return 0;
            batch.ids[batch.count++]=id;
        }
    }
    *out=batch;
    return 1;
}

// Xe-specific inline segment, decoded only by the Xe queue override.
// No caller-provided physical addresses, context IDs or semaphore values.
enum { XeInlineMI=0x58454d49, XeMIRender=0, XeMICompute=1, XeMICopy=2,
       XeMIEnd=0x05000000, XeMIStore=0x10000002, XeMIMove=0x17000003, XeMaxMIWords=128, XeMaxWords=384 };
typedef struct {
    uint32_t opcode, bytes, engine, reserved;
    uint32_t words[XeMaxWords];
} XeInlineBatch;

// V1, little endian. IDs are Family2 NewResource IDs in this segment's
// shared namespace. Offset and length are bytes, including the final BBE.
enum { XeBatchExecOpcode=0x58454201 };
typedef struct {
    uint32_t opcode, bytes, engine, batchResourceID, batchOffset, batchBytes;
} XeBatchExec;
typedef struct { uint32_t opcode, bytes; } XeCommandHeader;
static inline int xeBatchRange(const XeBatchExec *cmd,uint64_t va,uint64_t size) {
    return cmd && cmd->opcode==XeBatchExecOpcode && cmd->bytes==sizeof(*cmd) &&
        cmd->engine<=XeMICopy && cmd->batchResourceID && !(cmd->batchOffset&7) &&
        cmd->batchBytes>=4 && !(cmd->batchBytes&3) && cmd->batchOffset<=size &&
        cmd->batchBytes<=size-cmd->batchOffset && va && !(va&7) &&
        va<(1ull<<48) && size<=(1ull<<48)-va;
}

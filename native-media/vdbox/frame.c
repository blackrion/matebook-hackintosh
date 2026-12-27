// SPDX-License-Identifier: MIT
// Fixed Baseline level 1.0, 4:2:0, one progressive I_PCM macroblock.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct bits { uint8_t bytes[512]; unsigned n; };

static void put(struct bits *b, unsigned count, unsigned v) {
    assert(count <= 24 && v < (1u << count));
    while (count--) {
        assert(b->n < sizeof b->bytes * 8);
        b->bytes[b->n / 8] |= ((v >> count) & 1) << (7 - b->n % 8);
        b->n++;
    }
}

static void ue(struct bits *b, unsigned v) {
    unsigned zeros = 0;
    for (unsigned x = v + 1; x > 1; x >>= 1) zeros++;
    put(b, zeros, 0);
    put(b, zeros + 1, v + 1);
}

static void trailing(struct bits *b) {
    put(b, 1, 1);
    while (b->n % 8) put(b, 1, 0);
}

int main(void) {
    struct bits b = {0};
    put(&b, 8, 0); put(&b, 24, 1); put(&b, 8, 0x67);
    put(&b, 24, 0x42c00a);
    for (int i = 0; i < 4; i++) ue(&b, 0); // SPS id, frame_num, POC type and LSB
    ue(&b, 1); put(&b, 1, 0); // one reference, no gaps
    ue(&b, 0); ue(&b, 0);
    put(&b, 4, 12); // frame only, direct inference, no crop/VUI
    trailing(&b);

    put(&b, 8, 0); put(&b, 24, 1); put(&b, 8, 0x68);
    ue(&b, 0); ue(&b, 0); put(&b, 2, 0); // ids, CAVLC, no bottom POC
    for (int i = 0; i < 3; i++) ue(&b, 0); // groups and L0/L1 counts minus one
    put(&b, 3, 0); // no weights
    for (int i = 0; i < 3; i++) ue(&b, 0); // signed zero QP/QS/chroma offsets
    put(&b, 3, 4); // deblocking control present
    trailing(&b);

    put(&b, 24, 1); put(&b, 8, 0x65);
    ue(&b, 0); ue(&b, 2); ue(&b, 0); // first MB, I, PPS
    put(&b, 4, 0); ue(&b, 0); put(&b, 4, 0); // frame, IDR id, POC
    put(&b, 2, 0); ue(&b, 0); ue(&b, 1); // marking, QP delta, disable deblocking
    ue(&b, 25);
    while (b.n % 8) put(&b, 1, 0);
    for (int i = 0; i < 384; i++) put(&b, 8, i < 256 ? 81 : i < 320 ? 90 : 240);
    trailing(&b);
    // Fixed RBSPs contain no byte sequence requiring emulation prevention.
    return fwrite(b.bytes, 1, b.n / 8, stdout) != b.n / 8;
}

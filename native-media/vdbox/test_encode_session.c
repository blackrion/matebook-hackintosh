// SPDX-License-Identifier: MIT
#include "encode_session.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static pak_config fixture(pak_codec codec) {
    unsigned side = codec ? 64 : 16;
    return (pak_config){
        .codec=codec, .format=codec == PAK_MAIN10 ? PAK_P010 : PAK_NV12,
        .width=side, .height=side, .pitch=128, .uv_row=codec ? 64 : 32,
        .input={0x100001000, 16384}, .recon={{0x100005000, 16384}, {0x100009000, 16384}},
        .output={0x10000d000, 65536}, .rate=PAK_CBR, .target_bps=1000000,
        .peak_bps=1000000, .min_qp=0, .max_qp=51, .gop=4
    };
}

static void vectors(pak_codec codec) {
    pak_config c = fixture(codec);
    uint32_t w[SESSION_WORDS], first[SESSION_WORDS];
    size_t idr = pak_frame(first, SESSION_WORDS, &c, 0, 26);
    for (unsigned frame = 0; frame <= c.gop; ++frame) {
        size_t n = pak_frame(w, SESSION_WORDS, &c, frame, 26);
        assert(n && pak_verify(w, n, &c, frame, 26));
        assert(!pak_verify(w, n-1, &c, frame, 26));
        assert(!pak_frame(w, n-1, &c, frame, 26));
        if (frame == c.gop) assert(n == idr && !memcmp(first, w, n*4));
        if (frame < 2) {
            assert(fwrite(w, 4, n, stdout) == n);
            fprintf(stderr, "codec=%u %s %zu DWORD\n", codec, frame ? "P" : "IDR", n);
        }
        for (size_t j = 0; j < n; ++j) {
            w[j] ^= 1u<<(j%32);
            assert(!pak_verify(w, n, &c, frame, 26));
            w[j] ^= 1u<<(j%32);
        }
    }
    c.input.bytes = 12288;
    assert(!!pak_frame(w, SESSION_WORDS, &c, 0, 26) == (codec == PAK_AVC));
    c.input.bytes = 16384;
    c.rate = PAK_VBR;
    c.peak_bps *= 2;
    c.gop = 16;
    for (unsigned i = 0; i < 52; ++i) {
        c.min_qp = c.max_qp = i;
        assert(pak_frame(w, SESSION_WORDS, &c, i%16, i));
        assert(!pak_frame(w, SESSION_WORDS, &c, i%16, i+1));
        assert(!pak_frame(w, SESSION_WORDS, &c, i%16, i-1));
    }
}

int main(void) {
    for (pak_codec k = PAK_AVC; k <= PAK_MAIN10; ++k) vectors(k);
    unsigned seed = 0x7d55;
    uint32_t w[SESSION_WORDS] = {0};
    for (unsigned i = 0; i < 4096; ++i) {
        seed = seed*1664525u+1013904223u;
        pak_config c = fixture((pak_codec)(seed%3));
        switch (i%16) {
        case 0: c.width = seed|1; break;
        case 1: c.height = (seed%4320)|1; break;
        case 2: c.pitch = seed|1; break;
        case 3: c.uv_row = seed%16; break;
        case 4: c.input.base |= 1+(seed%4095); break;
        case 5: c.recon[seed%2].bytes = 4096; break;
        case 6: c.output.bytes = UINT64_MAX-seed; break;
        case 7: c.output.base = c.input.base+(seed%3)*4096; break;
        case 8: c.format = !c.format; break;
        case 9: c.min_qp = 27+seed%25; break;
        case 10: c.max_qp = 52+seed%200; break;
        case 11: c.peak_bps += 1+seed%1000; break;
        case 12: c.rate = PAK_VBR; c.peak_bps = seed%c.target_bps; break;
        case 13: c.gop = i%32 == 13 ? 0 : 17+seed%256; break;
        case 14: c.output.bytes = seed%4096; break;
        case 15: c.recon[1].base = c.recon[0].base; break;
        }
        assert(!pak_frame(w, SESSION_WORDS, &c, seed, 26));
        assert(!pak_verify(w, SESSION_WORDS, &c, seed, 26));
    }
    uint32_t zero[SESSION_WORDS] = {0};
    assert(!memcmp(w, zero, sizeof w));
    fprintf(stderr, "4096 invalid configs rejected\n");
    return fflush(stdout) != 0;
}

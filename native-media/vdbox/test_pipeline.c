// SPDX-License-Identifier: MIT
// CPU command replay only. Each thread owns a synthetic address space.
#include "c1_fixture.h"
#include "hevc_hcp.h"
#include "av1_avp.h"
#include "vecs.h"
#include "encode_session.h"
#include <pthread.h>
#include <stdio.h>

enum { CSC = 1, ENCODE = 2, DISPLAY = 4 };
typedef struct {
    unsigned generation, owners;
    uint64_t va;
} surface;

static unsigned acquire(surface *s, uint64_t va, unsigned owners) {
    if (s->owners) return 0;
    s->va = va;
    s->owners = owners;
    return ++s->generation;
}

static bool release(surface *s, unsigned ticket, unsigned owner) {
    if (ticket != s->generation || !(s->owners & owner)) return false;
    s->owners &= ~owner;
    return true;
}

typedef struct {
    unsigned route, ordinal, completed, rejected;
    surface yuv, rgb;
} session;

static uint64_t decode(unsigned route) {
    const uint64_t base = 1ull << 32;
    uint32_t w[AVP_WORDS];
    _Static_assert(AVP_WORDS >= MFX_LONG_WORDS && AVP_WORDS >= HCP_WORDS, "capacity");
    unsigned offset;
    if (!route) {
        assert(mfx_picture(w, AVP_WORDS, 1, 0) == MFX_LONG_WORDS);
        tile4_idr(w);
        offset = 7+6+1;
        assert(w[10] == 0x480003fb && w[11] == 32);
    } else {
        if (route == 1) {
            hcp_picture p = {base, 10, MAIN10_BYTES};
            assert(hevc_hcp(w, AVP_WORDS, p) == HCP_WORDS);
            offset = 7+5+1;
        } else {
            assert(av1_avp(w, AVP_WORDS, base, route == 2 ? 8 : 10) == AVP_WORDS);
            offset = 7+5+18;
        }
        assert(w[8] == 127 && w[9] == ((route == 2 ? 4u : 13u)<<27 | 64));
        assert((w[offset+2] & (3u<<13)) == (3u<<13));
    }
    uint64_t va = (uint64_t)w[offset+1]<<32 | w[offset];
    assert(va == base + (route ? 0 : 9*4096));
    return va;
}

static void cancel(session *s, unsigned ticket) {
    if (s->yuv.owners & CSC) assert(release(&s->yuv, ticket, CSC));
    assert(release(&s->yuv, ticket, ENCODE));
    s->ordinal = 0;
    ++s->rejected;
}

// Force overlapping lifetimes even if the scheduler runs one worker at a time.
static void rendezvous(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
    static unsigned arrived;
    assert(!pthread_mutex_lock(&lock));
    if (++arrived == 4) assert(!pthread_cond_broadcast(&ready));
    while (arrived < 4) assert(!pthread_cond_wait(&ready, &lock));
    assert(!pthread_mutex_unlock(&lock));
}

static void replay(session *s, unsigned step) {
    unsigned side = s->route ? 64 : 16;
    bool ten = s->route & 1;
    unsigned ticket = acquire(&s->yuv, decode(s->route), CSC | ENCODE);
    assert(ticket && !acquire(&s->yuv, 1, CSC));
    assert(!release(&s->yuv, ticket-1, ENCODE));
    if (!step) rendezvous();
    if (step == 13) { // flush after decode
        cancel(s, ticket);
        return;
    }
    // Decode scratch is retired at this fence. Reuse the page after the
    // decoded planes as extra last-plane padding for the PAK allocation.
    uint64_t base = s->yuv.va + 0x10000;
    unsigned bytes = s->route ? 16384 : 12288;
    ve_job j = {ten ? VE_P010 : VE_NV12, ten ? VE_RGB10A2 : VE_BGRA8,
                ten ? VE_BT2020 : VE_BT709, side, side, 128, 256,
                s->yuv.va, base, base+0x4000, bytes, 16384};
    ve_packet p;
    assert(vecs_pack(&p, &j));
    if (step == 29) p.indirect[1] ^= 1;
    if (!vecs_verify(&p, &j)) {
        assert(step == 29);
        cancel(s, ticket);
        return;
    }
    assert(release(&s->yuv, ticket, CSC) && !release(&s->yuv, ticket, CSC));
    assert(!acquire(&s->yuv, 1, CSC));
    unsigned rgb = acquire(&s->rgb, j.dst, DISPLAY);
    assert(rgb && s->rgb.va != s->yuv.va);
    if (step == 47) { // reset with both output and encoder outstanding
        assert(release(&s->rgb, rgb, DISPLAY));
        cancel(s, ticket);
        return;
    }
    pak_config c = {
        .codec=ten ? PAK_MAIN10 : s->route ? PAK_MAIN : PAK_AVC,
        .format=ten ? PAK_P010 : PAK_NV12, .width=side, .height=side,
        .pitch=j.src_pitch, .uv_row=s->route ? 64 : 32, .input={j.src, j.src_bytes},
        .recon={{base+0x5000,16384},{base+0x9000,16384}}, .output={base+0xd000,65536},
        .rate=PAK_CBR, .target_bps=1000000, .peak_bps=1000000, .max_qp=51, .gop=4
    };
    uint32_t w[SESSION_WORDS];
    size_t n = pak_frame(w, SESSION_WORDS, &c, s->ordinal, 26);
    assert(n);
    if (step == 73) w[n-1] ^= 1;
    bool ok = pak_verify(w,n,&c,s->ordinal,26);
    assert(ok == (step != 73));
    assert(release(&s->rgb, rgb, DISPLAY));
    if (!ok) {
        cancel(s, ticket);
        return;
    }
    assert(release(&s->yuv, ticket, ENCODE));
    ++s->ordinal;
    ++s->completed;
}

static void *worker(void *arg) {
    session *s = arg;
    for (unsigned i = 0; i < 200; ++i) {
        replay(s, i);
        assert(!s->yuv.owners && !s->rgb.owners);
        if (i == 14 || i == 30 || i == 48 || i == 74) assert(s->ordinal == 1);
    }
    return NULL;
}

int main(void) {
    pthread_t threads[4];
    session sessions[4] = {0};
    for (unsigned i = 0; i < 4; ++i) {
        sessions[i].route = i;
        assert(!pthread_create(&threads[i], NULL, worker, &sessions[i]));
    }
    for (unsigned i = 0; i < 4; ++i) {
        assert(!pthread_join(threads[i], NULL));
        assert(sessions[i].completed == 196 && sessions[i].rejected == 4);
    }
    puts("Tile4 pipeline 4x200 completed=784 flush=4 reset=4 corrupt=8 outstanding=0 PASS");
}

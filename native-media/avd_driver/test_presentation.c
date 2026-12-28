// SPDX-License-Identifier: MIT
#include "presentation.h"
#include <assert.h>
#include <stdio.h>

static void check_caps(const xe_presentation *api) {
    const xe_route expected[] = {
        {XE_DECODE, XE_AVC_HIGH, 52, 0, XE_NV12, 0, 0},
        {XE_DECODE, XE_HEVC_MAIN, 51, 0, XE_NV12, 0, 0},
        {XE_DECODE, XE_HEVC_MAIN10, 51, 0, XE_P010, 0, 0},
        {XE_DECODE, XE_AV1_MAIN, 51, 0, XE_NV12, 0, 0},
        {XE_DECODE, XE_AV1_MAIN, 51, 0, XE_P010, 0, 0},
        {XE_ENCODE, XE_AVC_HIGH, 0, XE_NV12, 0, 0, 0},
        {XE_ENCODE, XE_HEVC_MAIN, 0, XE_NV12, 0, 0, 0},
        {XE_ENCODE, XE_HEVC_MAIN10, 0, XE_P010, 0, 0, 0},
        {XE_VECS, 0, 0, XE_NV12, XE_BGRA8, XE_BT709, XE_TILE4},
        {XE_VECS, 0, 0, XE_NV12, XE_BGRA8, XE_BT2020, XE_TILE4},
        {XE_VECS, 0, 0, XE_P010, XE_RGB10A2, XE_BT709, XE_TILE4},
        {XE_VECS, 0, 0, XE_P010, XE_RGB10A2, XE_BT2020, XE_TILE4},
    };
    assert(api->count == sizeof expected / sizeof expected[0]);
    assert(!api->query(NULL, 2880, 1920));
    for (size_t i = 0; i < api->count; ++i) {
        xe_route r = expected[i];
        const xe_cap *cap = api->query(&r, 2880, 1920);
        assert(cap == &api->caps[i] && cap->max_width == 4096 && cap->max_height == 2160);
        assert(api->query(&r, 4096, 2160) == cap);
        assert(!api->query(&r, 4098, 2160) && !api->query(&r, 4096, 2162));
        assert(!api->query(&r, 0, 2) && !api->query(&r, 2, 0) && !api->query(&r, 3, 2));
        assert(!api->query(&r, UINT32_MAX-1, 2));
        uint32_t *fields[] = {&r.operation,&r.profile,&r.level,&r.input,&r.output,&r.matrix,&r.tiling};
        for (size_t j = 0; j < sizeof fields / sizeof fields[0]; ++j) {
            r = expected[i];
            *fields[j] = UINT32_MAX;
            assert(!api->query(&r, 1920, 1080));
        }
    }
    xe_route wrong = expected[2];
    wrong.output = XE_NV12;
    assert(!api->query(&wrong, 1920, 1080));
}

void test_stream(const xe_presentation *api, unsigned fps, unsigned frames) {
    // Decode endpoints first, then recursively bisect the display interval.
    static const unsigned order[] = {0,7,4,2,1,3,6,5};
    const int64_t tick = XE_TIMEBASE / fps;
    xe_reorder q = {0};
    unsigned sent = 0, received = 0;
    int64_t previous = -tick;
    for (unsigned base = 0; base < frames || q.count; base += 8) {
        if (base < frames) {
            for (unsigned i = 0; i < 8; ++i) {
                unsigned pts = base + order[i];
                xe_picture p = {pts * tick, ((int64_t)sent - 3) * tick, sent};
                assert(api->push(&q, p, sent == 0) == XE_OK);
                ++sent;
            }
        }
        if (q.count < 16 && sent < frames) continue;
        for (unsigned i = 0; i < 8; ++i) {
            xe_picture p;
            assert(api->pop(&q, &p) == XE_OK);
            assert(p.pts == received * tick && api->cadence(previous, p.pts, fps));
            assert(p.token < sent && p.dts == ((int64_t)p.token - 3) * tick);
            assert(p.token / 8 * 8 + order[p.token % 8] == received);
            previous = p.pts;
            ++received;
        }
    }
    assert(sent == frames && received == frames && !q.count);
}

void test_presentation(const xe_presentation *api) {
    check_caps(api);
    xe_reorder q = {0};
    xe_picture p = {0};
    assert(api->push(NULL, p, false) == XE_INVALID && api->pop(NULL, &p) == XE_INVALID);
    assert(api->pop(&q, NULL) == XE_INVALID && api->pop(&q, &p) == XE_EMPTY);
    for (int i = 0; i < 16; ++i)
        assert(api->push(&q, (xe_picture){15-i,i,0}, false) == XE_OK);
    assert(api->push(&q, (xe_picture){16,16,0}, false) == XE_DRAIN);
    assert(api->push(&q, (xe_picture){16,16,0}, true) == XE_DRAIN);
    assert(api->push(&q, (xe_picture){8,16,0}, false) == XE_INVALID);
    for (int i = 0; i < 16; ++i)
        assert(api->pop(&q, &p) == XE_OK && p.pts == i);
    assert(api->push(&q, (xe_picture){16,16,0}, true) == XE_OK);
    assert(api->push(&q, (xe_picture){17,16,0}, false) == XE_INVALID);
    assert(api->push(&q, (xe_picture){17,15,0}, false) == XE_INVALID);
    assert(api->push(&q, (xe_picture){15,17,0}, false) == XE_INVALID);
    assert(api->push(&q, (xe_picture){14,17,0}, false) == XE_INVALID);
    api->seek(&q);
    assert(api->pop(&q, &p) == XE_EMPTY);
    assert(api->push(&q, (xe_picture){0,0,0}, true) == XE_OK);
    assert(api->push(&q, (xe_picture){-1,1,0}, false) == XE_INVALID);
    api->seek(&q);
    assert(api->push(&q, (xe_picture){INT64_MIN,INT64_MIN,0}, true) == XE_OK);
    assert(!api->cadence(INT64_MIN, INT64_MAX, 24) && !api->cadence(0, 0, 0));
    assert(!api->cadence(0, 2001, 60) && !api->cadence(2000, 0, 60));
    const unsigned rates[] = {24,30,60,120};
    for (unsigned i = 0; i < 4; ++i) {
        test_stream(api, rates[i], 10000);
        printf("B-pyramid %u fps 10000/10000 reordered errors=0 drops=0 PASS\n", rates[i]);
    }
    puts("Xe_LPM+ 12 routes + invalid requests + IDR/seek PASS");
}

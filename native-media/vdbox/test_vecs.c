// SPDX-License-Identifier: MIT
#include "vecs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void reject(ve_job j) {
    ve_packet p = {0}, before = p;
    assert(!vecs_pack(&p,&j) && !memcmp(&p,&before,sizeof p));
    assert(!vecs_verify(&p,&j));
}

#define BAD(field,value) do { ve_job bad = j; bad.field = (value); reject(bad); } while (0)

static void invalid(ve_playback job) {
    ve_scale plan;
    memset(&plan,0xa5,sizeof plan);
    unsigned char before[sizeof plan];
    memcpy(before,&plan,sizeof plan);
    assert(!vecs_plan(&plan,&job) && !memcmp(before,&plan,sizeof plan));
}

#define INVALID(field,value) do { ve_playback bad = job; bad.field = (value); invalid(bad); } while (0)

static void playback(void) {
    const uint64_t rgb = 11520*1920;
    ve_playback job = {
        {VE_NV12,VE_BGRA8,VE_BT709,1920,1080,1920,11520,
         1ull<<32,2ull<<32,3ull<<32,1920*1632,rgb},
        VE_AVC,1088,0,0,1920,1080,2880,1920,60,1920*1632+rgb+4096
    };
    ve_scale plan;
    assert(!vecs_plan(NULL,&job) && !vecs_plan(&plan,NULL));
    assert(vecs_plan(&plan,&job) && plan.uv_row == 1088);
    assert(plan.step_x_q16 == 43690 && plan.step_y_q16 == 36864);
    assert(plan.indirect[75] == 117489);
    INVALID(codec,VE_AV1_MAIN10);
    INVALID(decoded_uv_row,1080);
    INVALID(decoded_uv_row,UINT32_MAX);
    INVALID(frame.dst_pitch,11392);
    INVALID(fps,61);
    INVALID(dst_width,0);
    INVALID(dst_height,UINT32_MAX);
    for (unsigned codec = VE_HEVC_MAIN10; codec <= VE_AV1_MAIN10; ++codec) {
        job.codec = (ve_codec)codec;
        job.frame.input = VE_P010;
        job.frame.output = VE_RGB10A2;
        job.frame.matrix = VE_BT2020;
        job.width = job.frame.width = 2880;
        job.height = job.frame.height = 1920;
        job.decoded_uv_row = 1920;
        job.frame.src_pitch = 5760;
        job.frame.src_bytes = 5760*2880;
        job.budget = job.frame.src_bytes+rgb+4096;
        assert(vecs_plan(&plan,&job) && plan.uv_row == 1920);
        assert(plan.step_x_q16 == 65536 && plan.step_y_q16 == 65536);
        job.width = job.frame.width = 3840;
        job.height = job.frame.height = 2160;
        job.decoded_uv_row = 2176;
        job.frame.src_pitch = 7680;
        job.frame.src_bytes = 7680*(2176+1088);
        job.budget = job.frame.src_bytes+rgb+4096;
        assert(vecs_plan(&plan,&job) && plan.uv_row == 2176);
        assert(plan.y_base == job.frame.src && plan.rgb_base == job.frame.dst);
        assert(plan.uv_base == job.frame.src+2176*7680 && !(plan.uv_base&4095));
        assert(plan.step_x_q16 == 87381 && plan.step_y_q16 == 73728);
        assert(plan.allocation == job.budget && plan.bytes_per_second == 2831155200ull);
        const int32_t bt2020[] = {76607,0,110443,76607,-12325,-42793,76607,140911,0};
        for (unsigned i = 0; i < 9; ++i)
            assert(plan.indirect[73+i] == (((uint32_t)bt2020[i]&0x7ffff) | (i ? 0 : 1u<<31)));
        INVALID(budget,job.budget-1);
        INVALID(frame.src_bytes,job.frame.src_bytes-4096);
        INVALID(frame.dst_bytes,rgb-4096);
        INVALID(frame.dst,job.frame.src+job.frame.src_bytes-4096);
        INVALID(frame.iecp,job.frame.dst);
        INVALID(frame.src_bytes,UINT64_MAX);
    }
    job.x = 6;
    job.y = 10;
    job.width = 3826;
    job.height = 2146;
    assert(vecs_plan(&plan,&job) && plan.x == 6 && plan.y == 10 && plan.uv_row == 2176);
    INVALID(width,3836);
    INVALID(height,2152);
    uint32_t seed = 17;
    for (unsigned i = 0; i < 4096; ++i) {
        seed = seed*1664525u+1013904223u;
        job.frame.width = 2+2*(seed%1919);
        job.frame.height = 2+2*((seed>>16)%1079);
        job.x = 2*((seed>>8)%(job.frame.width/2));
        job.y = 2*((seed>>4)%(job.frame.height/2));
        job.width = job.frame.width-job.x;
        job.height = job.frame.height-job.y;
        job.frame.src_pitch = ((job.frame.width+63)/64)*128;
        job.decoded_uv_row = ((job.frame.height+31)/32)*32;
        unsigned tiles = (job.frame.height+31)/32+(job.frame.height+63)/64;
        job.frame.src_bytes = job.frame.src_pitch*32*tiles;
        job.budget = job.frame.src_bytes+rgb+4096;
        assert(vecs_plan(&plan,&job) && plan.allocation == job.budget);
        assert(plan.step_x_q16 == (job.width<<16)/2880);
        switch (i%8) {
        case 0: INVALID(x,UINT32_MAX-1); break;
        case 1: INVALID(height,job.height+2); break;
        case 2: INVALID(y,job.y+1); break;
        case 3: INVALID(frame.src_pitch,job.frame.src_pitch-128); break;
        case 4: INVALID(frame.dst_pitch,11521+seed%127); break;
        case 5: INVALID(frame.src,(1ull<<48)-job.frame.src_bytes+4096); break;
        case 6: INVALID(frame.src_bytes,job.frame.src_bytes-4096); break;
        case 7: INVALID(frame.width,seed|1u); break;
        }
    }
}

int main(void) {
    playback();
    ve_job j = {VE_NV12,VE_BGRA8,VE_BT709,1920,1080,1920,7680,
                0x100001000ull,0x200002000ull,0x300003000ull,1920*1632,7680*1088};
    ve_packet p;
    assert(!vecs_pack(NULL,&j) && !vecs_pack(&p,NULL) && !vecs_verify(NULL,&j));
    for (unsigned f = 0; f < 2; f++) {
        j.input = vecs_caps[f].input;
        j.output = vecs_caps[f].output;
        j.src_pitch = 1920*(1+f);
        j.src_bytes = j.src_pitch*1632;
        for (unsigned m = 0; m < 2; m++) {
            j.matrix = (ve_matrix)m;
            assert(vecs_pack(&p,&j) && vecs_verify(&p,&j));
            assert(fwrite(&p,sizeof p,1,stdout) == 1);
            for (unsigned k = 0; k < VE_COMMANDS+VE_IECP; k++) {
                uint32_t *w = k < VE_COMMANDS ? p.commands+k : p.indirect+(k-VE_COMMANDS);
                for (unsigned b = 0; b < 32; b++) {
                    *w ^= 1u<<b;
                    assert(!vecs_verify(&p,&j));
                    *w ^= 1u<<b;
                }
            }
        }
        BAD(width,0); BAD(height,0); BAD(width,1919); BAD(height,1079);
        BAD(width,16386); BAD(height,16386); BAD(src_pitch,j.src_pitch-128);
        BAD(dst_pitch,7679); BAD(src_pitch,131200); BAD(dst_pitch,UINT32_MAX);
        BAD(src_bytes,j.src_bytes-1); BAD(dst_bytes,j.dst_bytes-1);
        BAD(src,0); BAD(src,j.src+1); BAD(iecp,j.dst); BAD(dst,j.src+4096);
        BAD(dst,(1ull<<48)-4096); BAD(iecp,1ull<<48); BAD(src_bytes,UINT64_MAX);
        BAD(matrix,(ve_matrix)-1); BAD(input,VE_BGRA8); BAD(output,f ? VE_BGRA8 : VE_RGB10A2);
        uint32_t seed = 7;
        for (unsigned k = 0; k < 4096; k++) {
            seed = seed*1664525u+1013904223u;
            switch (k%4) {
            case 0: BAD(width,seed|1u); break;
            case 1: BAD(src_pitch,seed|1u); break;
            case 2: BAD(matrix,(ve_matrix)(seed|2u)); break;
            case 3: BAD(dst,(uint64_t)seed<<32 | 1u); break;
            }
        }
    }
    return fflush(stdout) != 0;
}

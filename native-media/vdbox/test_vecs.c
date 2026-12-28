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

int main(void) {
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

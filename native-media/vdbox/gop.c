// SPDX-License-Identifier: MIT
// Offline, multi-slice 64x64 GOP fixture. No transport, no executable batch.
#include "dpb.h"
#include "av1_frame.h"
#include "av1_avp.h"
#include <pthread.h>
#include <stdlib.h>
#include "xe_lpm.h"
#include "hevc_hcp.h"
#include <VideoToolbox/VideoToolbox.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { FRAMES = 8, LIMIT = 8192, NV12 = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange };
typedef struct { size_t offset, bytes; bool idr, low_delay; } slice;

static int ue(uint32_t prefix, unsigned *bit) {
    unsigned zeros = 0;
    while (*bit < 32 && !(prefix & (0x80000000u >> *bit))) {
        ++*bit;
        ++zeros;
    }
    if (zeros > 8 || *bit + 1 + zeros > 32) return -1;
    *bit += 1 + zeros;
    return (int)((prefix >> (32-*bit)) & ((2u << zeros)-1)) - 1;
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (unsigned)p[2]<<8 | p[3];
}

// VT four-byte lengths, PPS 0, no extra HEVC slice header bits.
static bool inspect(const uint8_t *p, size_t size, bool hevc, slice *out, unsigned *count) {
    *count = 0;
    for (size_t i = 0; i < size;) {
        if (size-i < 4) return false;
        size_t n = be32(p+i);
        i += 4;
        unsigned header = hevc ? 2 : 1;
        if (n < header || n > size-i || (p[i]&128)) return false;
        unsigned type = hevc ? (p[i]>>1)&63 : p[i]&31;
        if (hevc ? type < 32 : type >= 1 && type <= 5) {
            if (*count == 16 || n < header+4) return false;
            bool idr = hevc ? type == 19 || type == 20 : type == 5;
            if (!idr && type != 1) return false;
            uint32_t prefix = be32(p+i+header);
            unsigned bit = 0;
            bool low_delay = false;
            if (hevc) {
                if (!(prefix >> 31) || !(p[i+1]&7)) return false;
                bit = 1 + idr;
                if (ue(prefix, &bit) != 0) return false;
                int st = ue(prefix, &bit);
                if (idr ? st != 2 : (st != 0 && st != 1)) return false;
                low_delay = st == 0;
            } else {
                int first = ue(prefix, &bit);
                if (first < 0 || first >= 16 || (!first != !*count)) return false;
                int st = ue(prefix, &bit);
                if (st < 0 || st > 9 || st%5 != (idr ? 2 : 0) || ue(prefix, &bit)) return false;
            }
            out[(*count)++] = (slice){i,n,idr,low_delay};
        }
        i += n;
    }
    return *count != 0;
}

static uint64_t arena(unsigned slot) { return 0x100000000ull + slot*0x10000; }

// Bind synthetic DPB arenas and the real VCL extent. Other syntax/scratch
// fields remain template values. Only the closest past reference is active.
static size_t pack(uint32_t *w, size_t capacity, bool hevc, slice v, const dpb *d,
                   dpb_lists r, unsigned frame) {
    unsigned lists = v.idr ? 0 : 1 + v.low_delay;
    size_t count = hevc ? HCP_WORDS + 18*lists : MFX_SHORT_WORDS;
    if (!w || !d || capacity < count || v.offset > LIMIT || v.bytes > LIMIT-v.offset ||
        !v.bytes || r.slot >= DPB_SLOTS || !(d->used & (1u<<r.slot)) || d->poc[r.slot] != (int)frame ||
        r.n0 != frame || r.n1 != (v.low_delay ? frame : 0) || frame >= FRAMES || v.idr != !frame) return 0;
    for (unsigned k = 0; k < frame; k++) {
        unsigned slot = r.l0[k];
        if ((v.low_delay && r.l1[k] != slot) || slot >= DPB_SLOTS || !(d->used & (1u<<slot)) || d->poc[slot] != (int)(frame-1-k))
            return 0;
    }
    uint64_t base = arena(r.slot);
    if (hevc) {
        if (!hevc_hcp(w, capacity, (hcp_picture){base,8,MAIN_BYTES})) return 0;
        if (frame) {
            w[12+37] = (uint32_t)arena(r.l0[0]);
            w[203+3] = (w[203+3]&~3u) | !v.low_delay;
            memmove(w+count-5, w+216, 5*sizeof(*w));
            for (unsigned l = 0; l < lists; l++) {
                uint32_t *idx = w+216+18*l;
                memset(idx, 0, 18*sizeof(*w));
                idx[0] = 0x73920010; // HCP_REF_IDX_STATE, RefAddr[0]
                idx[1] = l;
                idx[2] = frame - d->poc[r.l0[0]];
            }
        }
        w[count-4] = (uint32_t)v.bytes;
        w[count-3] = (uint32_t)v.offset;
    } else {
        if (!mfx_picture(w, capacity, 0, 0)) return 0;
        w[7+2] = (63u<<18)|(63u<<4);
        w[7+4] = w[7+5] = 64;
        w[13+4] = (uint32_t)base;
        w[81+1] = (uint32_t)base + 0x9000;
        w[81+4] = w[81+1] + LIMIT;
        w[154+1] = 16;
        w[154+2] = 3 | (3u<<16);
        for (unsigned k = 0; k < DPB_SLOTS; k++) {
            bool active = k < frame;
            unsigned slot = active ? r.l0[k] : r.slot;
            w[13+19+2*k] = (uint32_t)arena(slot);
            if (active) {
                w[117+2] |= 3u << (2*k);
                w[117+3+k/2] |= (unsigned)d->poc[slot] << (16*(k%2));
            }
        }
        w[319] = (uint32_t)v.bytes;
        w[320] = (uint32_t)v.offset;
    }
    return count;
}

// Replay real AVC VCL extents and fixed Main10/AV1 key pictures in private
// host sessions. A flush drains pending packets but keeps references.
typedef struct {
    uint8_t avc[FRAMES][LIMIT], main10[MAIN10_BYTES];
    size_t size[FRAMES];
} corpus;

typedef struct {
    dpb refs;
    unsigned pending;
    uint32_t words[16][MFX_SHORT_WORDS];
} session;

static bool decode_avc(session *s, const uint8_t *bytes, size_t size, unsigned poc) {
    slice slices[16];
    unsigned count;
    dpb next = s->refs;
    dpb_lists r;
    if (s->pending || !inspect(bytes,size,false,slices,&count) || count < 2 ||
        !dpb_insert(&next,poc ? DPB_P : DPB_IDR,poc,true,&r)) return false;
    for (unsigned j = 0; j < count; ++j) {
        uint32_t *w = s->words[j];
        if (!pack(w,MFX_SHORT_WORDS,false,slices[j],&next,r,poc)) return false;
        assert(w[318] == 0x71280005 && w[319] == slices[j].bytes && w[320] == slices[j].offset);
    }
    s->pending = count;
    s->refs = next;
    return true;
}

static void flush(session *s) {
    assert(s->pending);
    s->pending = 0;
}

static void *stress(void *arg) {
    const corpus *data = arg;
    for (unsigned round = 0; round < 200; ++round) {
        session *s = calloc(1,sizeof(*s));
        assert(s);
        for (unsigned i = 0; i < FRAMES; ++i) {
            dpb saved = s->refs;
            assert(!decode_avc(s,data->avc[i],data->size[i]-1,i));
            if (i > 1) assert(!decode_avc(s,data->avc[i],data->size[i],i-1));
            assert(!s->pending && !memcmp(&saved,&s->refs,sizeof saved));
            assert(decode_avc(s,data->avc[i],data->size[i],i));
            flush(s);
        }
        for (unsigned av1 = 0; av1 < 2; ++av1) {
            s->refs = (dpb){0};
            dpb_lists r;
            assert(!dpb_insert(&s->refs,DPB_P,1,true,&r));
            uint32_t *w = s->words[0];
            size_t n;
            if (av1) {
                uint8_t damaged[sizeof av1_ten_obu];
                memcpy(damaged,av1_ten_obu,sizeof damaged);
                damaged[14]++;
                assert(!av1_ten_picture(w,MFX_SHORT_WORDS,arena(0),damaged,sizeof damaged));
                assert(!av1_ten_picture(w,MFX_SHORT_WORDS,arena(0),av1_ten_obu,sizeof damaged-1));
                n = av1_ten_picture(w,MFX_SHORT_WORDS,arena(0),av1_ten_obu,sizeof damaged);
                assert(n == AVP_WORDS && w[n-5] == 0x71a00001 && w[n-3] == 18 &&
                       w[n-4] == sizeof damaged-18 && (w[235] & 8));
            } else {
                assert(data->main10[0] == 0x26 && data->main10[1] == 1);
                hcp_picture pic = {arena(0),10,sizeof data->main10-1};
                assert(!hevc_hcp(w,MFX_SHORT_WORDS,pic));
                ++pic.nal_bytes;
                n = hevc_hcp(w,MFX_SHORT_WORDS,pic);
                assert(n == HCP_WORDS && w[n-5] == 0x73a00001 && w[n-4] == sizeof data->main10 && !w[n-3]);
            }
            assert(w[8] == 127 && w[9] == ((13u<<27)|64) && w[n-2] == 0x77800000);
            assert(dpb_insert(&s->refs,DPB_IDR,0,true,&r) && !r.slot && !r.n0);
            s->pending = 1;
            flush(s);
        }
        free(s);
    }
    return NULL;
}

static void encoded(void *ctx, void *ref, OSStatus rc, VTEncodeInfoFlags flags, CMSampleBufferRef sb) {
    (void)ctx;
    CMSampleBufferRef *dst = ref;
    if (rc) fprintf(stderr,"rc=%d\n",rc);
    assert(!rc && !(flags & kVTEncodeInfo_FrameDropped) && sb && !*dst);
    *dst = (CMSampleBufferRef)CFRetain(sb);
}

static void decoded(void *ctx, void *ref, OSStatus rc, VTDecodeInfoFlags flags,
                    CVImageBufferRef image, CMTime pts, CMTime duration) {
    (void)ctx; (void)duration;
    unsigned *index = ref;
    assert(!rc && image && !(flags & kVTDecodeInfo_FrameDropped));
    assert(*index < FRAMES && !CMTimeCompare(pts, CMTimeMake(*index, 30)));
    assert(CVPixelBufferGetPixelFormatType(image) == NV12 && CVPixelBufferGetPlaneCount(image) == 2);
    assert(!CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    for (unsigned p = 0; p < 2; p++) {
        uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(image,p);
        size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(image,p);
        assert(base && pitch >= 64 && CVPixelBufferGetHeightOfPlane(image,p) == (64u>>p));
        for (unsigned y = 0; y < (64u>>p); y++)
            for (unsigned x = 0; x < 64; x++)
                assert(base[y*pitch+x] == (p ? 128 : 65+4*(*index)));
    }
    assert(!CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    *index = FRAMES;
}

static CFDictionaryRef dict(const void **keys, const void **values, unsigned count) {
    CFDictionaryRef result = CFDictionaryCreate(NULL, keys, values, count,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    assert(result);
    return result;
}

static void run(bool hevc, corpus *data) {
    const void *keys[] = {kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,
                          kVTVideoEncoderSpecification_EncoderID};
    const void *values[] = {kCFBooleanFalse, hevc ?
        CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp") :
        CFSTR("com.apple.videotoolbox.videoencoder.h264")};
    CFDictionaryRef spec = dict(keys, values, 2);
    VTCompressionSessionRef enc;
    assert(!VTCompressionSessionCreate(NULL,64,64,hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264,
                                       spec,NULL,NULL,encoded,NULL,&enc));
    CFRelease(spec);
    assert(!VTSessionSetProperty(enc,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse));
    CFNumberRef q;
    if (hevc) {
        q = CFNumberCreate(NULL,kCFNumberIntType,&(int){30});
        assert(!VTSessionSetProperty(enc,kVTCompressionPropertyKey_ExpectedFrameRate,q));
        CFRelease(q);
        q = CFNumberCreate(NULL,kCFNumberIntType,&(int){1000000});
        assert(!VTSessionSetProperty(enc,kVTCompressionPropertyKey_AverageBitRate,q));
        CFRelease(q);
    }
    CMSampleBufferRef samples[FRAMES] = {0};
    for (unsigned i = 0; i < FRAMES; i++) {
        CVPixelBufferRef image;
        assert(!CVPixelBufferCreate(NULL,64,64,NV12,NULL,&image));
        assert(!CVPixelBufferLockBaseAddress(image,0));
        for (unsigned p = 0; p < 2; p++)
            memset(CVPixelBufferGetBaseAddressOfPlane(image,p),p ? 128 : 65+4*i,
                   CVPixelBufferGetBytesPerRowOfPlane(image,p)*(64>>p));
        assert(!CVPixelBufferUnlockBaseAddress(image,0));
        assert(!VTCompressionSessionEncodeFrame(enc,image,CMTimeMake(i,30),CMTimeMake(1,30),
                                                NULL,&samples[i],NULL));
        CFRelease(image);
    }
    assert(!VTCompressionSessionCompleteFrames(enc,kCMTimeInvalid));
    VTCompressionSessionInvalidate(enc);
    CFRelease(enc);
    assert(samples[0]);
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(samples[0]);
    if (hevc) {
        const uint8_t *pps;
        size_t n;
        int length;
        assert(!CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt,2,&pps,&n,NULL,&length));
        assert(n >= 3 && length == 4 && (pps[0]>>1) == 34 && (pps[2]&0xfe) == 0xc0);
    }
    keys[0] = kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder;
    spec = dict(keys,values,1);
    keys[0] = kCVPixelBufferPixelFormatTypeKey;
    q = CFNumberCreate(NULL,kCFNumberIntType,&(int){NV12});
    values[0] = q;
    CFDictionaryRef attrs = dict(keys,values,1);
    VTDecompressionOutputCallbackRecord cb = {decoded,NULL};
    VTDecompressionSessionRef dec;
    assert(!VTDecompressionSessionCreate(NULL,fmt,spec,attrs,&cb,&dec));
    CFRelease(attrs); CFRelease(q); CFRelease(spec);
    dpb d = {0};
    unsigned index[FRAMES];
    for (unsigned i = 0; i < FRAMES; i++) {
        CMSampleBufferRef sb = samples[i];
        assert(sb && CMSampleBufferGetNumSamples(sb) == 1);
        size_t size = CMSampleBufferGetTotalSampleSize(sb);
        uint8_t bytes[LIMIT];
        assert(size && size <= LIMIT && !CMBlockBufferCopyDataBytes(CMSampleBufferGetDataBuffer(sb),0,size,bytes));
        slice slices[16], bad[16];
        unsigned count, ignored;
        assert(inspect(bytes,size,hevc,slices,&count));
        if (!hevc) {
            assert(count >= 2);
            memcpy(data->avc[i],bytes,size);
            data->size[i] = size;
        }
        slice last = slices[count-1];
        assert(!inspect(bytes,last.offset+last.bytes-1,hevc,bad,&ignored));
        CMBlockBufferRef block;
        assert(!CMBlockBufferCreateWithMemoryBlock(NULL,NULL,size,NULL,NULL,0,size,0,&block));
        size_t cursor = 0;
        dpb_lists r;
        dpb_kind kind = !i ? DPB_IDR : last.low_delay ? DPB_LOW_DELAY_B : DPB_P;
        dpb next = d;
        assert(dpb_insert(&next,kind,i,true,&r));
        for (unsigned j = 0; j < count; j++) {
            slice v = slices[j];
            assert(v.idr == !i && v.low_delay == last.low_delay);
            uint32_t w[MFX_SHORT_WORDS];
            size_t n = pack(w,MFX_SHORT_WORDS,hevc,v,&next,r,i);
            assert(n && !pack(w,n-1,hevc,v,&next,r,i));
            assert(next.used == (1u<<(i+1))-1 && r.slot == i);
            assert(w[hevc ? 13 : 17] == (uint32_t)arena(i));
            if (hevc) {
                assert(w[n-5] == 0x73a00001 && w[n-2] == 0x77800000);
                if (v.low_delay) assert(w[234] == 0x73920010 && w[235] == 1 && w[236] == 1);
                if (i) assert(w[49] == (uint32_t)arena(i-1) && w[216] == 0x73920010 && w[218] == 1);
            } else {
                assert(w[117] == 0x71260019 && w[119] == (1u<<(2*i))-1 && w[318] == 0x71280005);
                if (i) assert(w[32] == (uint32_t)arena(i-1));
            }
            size_t length = w[hevc ? n-4 : 319];
            assert(length == v.bytes);
            // Preserve non-VCL NALs and regenerate each big-endian length.
            // Only the packed BSD range supplies that slice to the decoder.
            size_t start = w[hevc ? n-3 : 320];
            assert(start == v.offset && start >= cursor+4 && length <= size-start);
            if (start > cursor+4)
                assert(!CMBlockBufferReplaceDataBytes(bytes+cursor,block,cursor,start-cursor-4));
            uint8_t prefix[] = {0,0,length>>8,length};
            assert(!CMBlockBufferReplaceDataBytes(prefix,block,start-4,4));
            assert(!CMBlockBufferReplaceDataBytes(bytes+start,block,start,length));
            cursor = start+length;
            if (i) {
                dpb broken = next;
                assert(dpb_release(&broken,r.l0[0]));
                assert(!pack(w,MFX_SHORT_WORDS,hevc,v,&broken,r,i));
                dpb_lists invalid = r;
                invalid.l0[0] = DPB_SLOTS;
                assert(!pack(w,MFX_SHORT_WORDS,hevc,v,&next,invalid,i));
            }
            slice invalid = v;
            invalid.offset = SIZE_MAX;
            assert(!pack(w,MFX_SHORT_WORDS,hevc,invalid,&next,r,i));
            if (v.low_delay) {
                // Separate structural P probe. Never feed these words to VT.
                dpb_lists p = r;
                p.n1 = 0;
                v.low_delay = false;
                assert(pack(w,MFX_SHORT_WORDS,true,v,&next,p,i) == HCP_WORDS+18);
                assert((w[206]&3) == 1 && w[234] == 0x73a00001);
            }
        }
        if (cursor < size) assert(!CMBlockBufferReplaceDataBytes(bytes+cursor,block,cursor,size-cursor));
        uint8_t copy[LIMIT];
        assert(!CMBlockBufferCopyDataBytes(block,0,size,copy) && !memcmp(bytes,copy,size));
        CMSampleTimingInfo timing;
        CMSampleBufferRef rebuilt;
        assert(!CMSampleBufferGetSampleTimingInfo(sb,0,&timing));
        assert(!CMTimeCompare(timing.presentationTimeStamp, CMTimeMake(i,30)));
        assert(!CMSampleBufferCreateReady(NULL,block,CMSampleBufferGetFormatDescription(sb),
                                         1,1,&timing,1,&size,&rebuilt));
        index[i] = i;
        assert(!VTDecompressionSessionDecodeFrame(dec,rebuilt,0,&index[i],NULL));
        d = next;
        CFRelease(rebuilt);
        CFRelease(block);
        printf("%s frame=%u %c slices=%u refs=%u\n", hevc?"HEVC":"AVC",i,i?(last.low_delay?'B':'P'):'I',count,r.n0);
        CFRelease(sb);
    }
    assert(!VTDecompressionSessionFinishDelayedFrames(dec));
    assert(!VTDecompressionSessionWaitForAsynchronousFrames(dec));
    for (unsigned i = 0; i < FRAMES; i++) assert(index[i] == FRAMES);
    VTDecompressionSessionInvalidate(dec);
    CFRelease(dec);
}
int main(void) {
    setbuf(stdout, NULL);
    corpus data;
    uint8_t headers[74];
    assert(fread(headers,1,sizeof headers,stdin) == sizeof headers);
    assert(fread(data.main10,1,sizeof data.main10,stdin) == sizeof data.main10);
    assert(getchar() == EOF && !ferror(stdin));
    run(false,&data);
    run(true,&data);
    pthread_t threads[8];
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_create(&threads[i],NULL,stress,&data));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_join(threads[i],NULL));
    puts("8x200 host sessions: AVC multi-slice GOP + HEVC P010 + AV1 10-bit flush/reset PASS");
    puts("AVC+HEVC 2x8 98304 active bytes PASS");
}

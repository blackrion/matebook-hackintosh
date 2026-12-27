// SPDX-License-Identifier: MIT
#include <CoreVideo/CVPixelBuffer.h>
#include "render_scene.h"
#include <math.h>

static bool ten;

static bool number(CFMutableDictionaryRef d, CFStringRef key, int value) {
    CFNumberRef n=CFNumberCreate(NULL,kCFNumberIntType,&value);
    if (!n) return false;
    CFDictionarySetValue(d,key,n);
    CFRelease(n);
    return true;
}

static CFMutableDictionaryRef properties(void) {
    return CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
}

static IOSurfaceRef create_video(void) {
    CFMutableDictionaryRef d=properties();
    CFMutableArrayRef planes=CFArrayCreateMutable(NULL,2,&kCFTypeArrayCallBacks);
    OSType format=ten ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange :
                        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    bool ok=d && planes && number(d,kIOSurfaceWidth,SIDE) && number(d,kIOSurfaceHeight,SIDE) &&
            number(d,kIOSurfacePixelFormat,format) && number(d,kIOSurfaceAllocSize,RT_BYTES);
    for (unsigned i=0; ok && i<2; i++) {
        unsigned side=SIDE>>i, pitch=yuv_pitch(ten,i);
        CFMutableDictionaryRef p=properties();
        ok=p && number(p,kIOSurfacePlaneWidth,side) && number(p,kIOSurfacePlaneHeight,side) &&
           number(p,kIOSurfacePlaneBytesPerElement,(ten ? 2 : 1)<<i) &&
           number(p,kIOSurfacePlaneBytesPerRow,pitch) && number(p,kIOSurfacePlaneSize,side*pitch) &&
           number(p,kIOSurfacePlaneOffset,i ? chroma_offset(ten) : 0);
        if (ok) CFArrayAppendValue(planes,p);
        if (p) CFRelease(p);
    }
    if (ok) CFDictionarySetValue(d,kIOSurfacePlaneInfo,planes);
    IOSurfaceRef io=ok ? IOSurfaceCreate(d) : NULL;
    if (planes) CFRelease(planes);
    if (d) CFRelease(d);
    if (io && (IOSurfaceGetPixelFormat(io)!=format || IOSurfaceGetPlaneCount(io)!=2 ||
               IOSurfaceGetAllocSize(io)<RT_BYTES)) { CFRelease(io); return NULL; }
    return io;
}

static unsigned code(unsigned x, unsigned y, unsigned channel) {
    unsigned scale=ten ? 4 : 1;
    unsigned seed=channel==0 ? x*37+y*53+(x^y)*6 :
                  channel==1 ? x*17+y*73+(x*y)%97 : x*89+y*13+(x^y)*4;
    return 16*scale + seed%((channel ? 224 : 219)*scale+1);
}

static bool populate(IOSurfaceRef io) {
    if (IOSurfaceLock(io,0,NULL)) return false;
    uint8_t *base=IOSurfaceGetBaseAddress(io);
    bool ok=base && !((uintptr_t)base&4095);
    if (ok) memset(base,0xcd,RT_BYTES);
    for (unsigned i=0; ok && i<2; i++) {
        uint8_t *plane=IOSurfaceGetBaseAddressOfPlane(io,i);
        unsigned side=SIDE>>i, pitch=yuv_pitch(ten,i);
        ok=plane==base+(i ? chroma_offset(ten) : 0) && IOSurfaceGetWidthOfPlane(io,i)==side &&
           IOSurfaceGetHeightOfPlane(io,i)==side && IOSurfaceGetBytesPerRowOfPlane(io,i)==pitch &&
           IOSurfaceGetBytesPerElementOfPlane(io,i)==((ten ? 2u : 1u)<<i);
        if (!ok) break;
        printf("input IOSurface %u plane=%u offset=%td pitch=%u\n",IOSurfaceGetID(io),i,plane-base,pitch);
        for (unsigned y=0;y<side;y++) for (unsigned x=0;x<side;x++)
            for (unsigned c=0;c<=i;c++) {
                unsigned val=code(x,y,i+c), index=(x<<i)+c;
                if (ten) ((uint16_t *)(plane+y*pitch))[index]=val<<6;
                else plane[y*pitch+index]=val;
            }
    }
    if (ok) cpu_clflush_range(base,RT_BYTES);
    return !IOSurfaceUnlock(io,0,NULL) && ok;
}

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    const double kr=ten ? .2627 : .2126, kb=ten ? .0593 : .0722, scale=ten ? 4 : 1;
    int max=tiled ? 1023 : 255, worst=0, exact=0, passed=0;
    for (unsigned y=0;y<SIDE;y++) for (unsigned x=0;x<SIDE;x++) {
        double l=(code(x,y,0)/scale-16)/219, u=(code(x/2,y/2,1)/scale-128)/224;
        double v=(code(x/2,y/2,2)/scale-128)/224;
        double r=l+2*(1-kr)*v, b=l+2*(1-kb)*u, g=(l-kr*r-kb*b)/(1-kr-kb);
        double rgb[]={r,g,b};
        uint32_t pixel=pixels[tiled ? tile4_index(x,y) : y*SIDE+x];
        int error=0;
        for (int c=0;c<3;c++) {
            int got=(pixel>>(tiled ? 10*c : 8*(2-c)))&max;
            int want=lround(fmax(0,fmin(1,rgb[c]))*max);
            int diff=abs(got-want);
            if (diff>error) error=diff;
        }
        if (error>worst) worst=error;
        bool alpha=(pixel>>(tiled ? 30 : 24))==(tiled ? 3u : 255u);
        exact+=alpha && !error;
        passed+=alpha && error<=1;
    }
    printf("%s -> %s within_1=%d/65536 exact=%d max_err=%d\n",ten ? "P010" : "NV12",
           tiled ? "RGB10A2 Tile4" : "BGRA8 linear",passed,exact,worst);
    return surface && passed==SIDE*SIDE;
}

int main(int argc,char **argv) {
    if (argc!=3 || (strcmp(argv[1],"nv12") && strcmp(argv[1],"p010"))) return 1;
    ten=!strcmp(argv[1],"p010");
    IOSurfaceRef io=create_video();
    if (!io) return 1;
    const scene test={.draws=1,.background=background,.verify=verify,.yuv=io};
    int status=!populate(io) || run_render_scene(argv[2],true,false,&test,ten ? YUV10 : YUV8);
    CFRelease(io);
    return status;
}

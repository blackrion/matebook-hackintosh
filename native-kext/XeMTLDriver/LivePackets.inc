// SPDX-License-Identifier: MIT
// Use the compiler's pinned Gen12.5 XML packer, with plain PPGTT addresses.
#define __gen_user_data void
#define __gen_address_type uint64_t
#define __gen_combine_address(data,loc,addr,delta) ((addr)+(delta))
#include "intel/genxml/gen125_pack.h"
#define XE_EMIT(cmd,...) do { GFX125_##cmd##_pack(NULL,dw,&(struct GFX125_##cmd){GFX125_##cmd##_header, __VA_ARGS__}); dw+=GFX125_##cmd##_length; } while (0)
// First 24 KiB are owned by nm_encode (including its post-sync writes).
// Keep an independent GPU dependency word outside that range for engine switches.
enum { XeSignal=0x6000, XeArenaSize=0x7000 };
static size_t xeFinishBatch(uint32_t *words,size_t bytes,unsigned engine,uint64_t va,uint64_t wait) {
    xeRequire(bytes>=4 && !(bytes%4) && bytes<=4096-64 && words[bytes/4-1]==XeMIEnd);
    uint32_t *dw=words;
    if (wait) {
        memmove(words+GFX125_MI_SEMAPHORE_WAIT_length,words,bytes-4);
        XE_EMIT(MI_SEMAPHORE_WAIT,.CompareOperation=COMPARE_SAD_EQUAL_SDD,.WaitMode=PollingMode,
            .SemaphoreDataDword=1,.SemaphoreAddress=wait+XeSignal);
    }
    dw+=bytes/4-1;
    words[XeSignal/4]=0;
    if (engine==XeMICopy) {
        XE_EMIT(MI_FLUSH_DW,.PostSyncOperation=WriteImmediateData,.DestinationAddressType=DAT_PPGTT,
            .Address=va+XeSignal,.ImmediateData=1);
    } else {
        XE_EMIT(PIPE_CONTROL,.CommandStreamerStallEnable=true,.DCFlushEnable=true,
            .PostSyncOperation=WriteImmediateData,.Address=va+XeSignal,.ImmediateData=1);
    }
    XE_EMIT(MI_BATCH_BUFFER_END);
    return (dw-words)*4;
}
static size_t xeBlitPacket(uint32_t *words,nm_image dst,MTLOrigin to,nm_image src,MTLOrigin from,
                           MTLSize size,unsigned bpp,uint64_t color) {
    uint32_t *dw=words;
    xeRequire(xeFits(dst,to,size) && (!src.memory.va || xeFits(src,from,size)) &&
        dst.pitch && dst.pitch<=262144 && src.pitch<=262144 && size.width<=16384 && size.height<=16384);
#define XE_DEST .ColorDepth=(unsigned)__builtin_ctz(bpp),.DestinationX1=(int)to.x,.DestinationY1=(int)to.y, \
    .DestinationX2=(int)(to.x+size.width),.DestinationY2=(int)(to.y+size.height), \
    .DestinationBaseAddress=dst.memory.va,.DestinationTargetMemory=XY_MEM_SYSTEM,.DestinationMOCS=9<<1, \
    .DestinationPitch=(dst.tile4 ? dst.pitch/4:dst.pitch)-1,.DestinationTiling=dst.tile4 ? XY_TILE_4:XY_TILE_LINEAR, \
    .DestinationSurfaceType=XY_SURFTYPE_2D,.DestinationSurfaceWidth=dst.width-1,.DestinationSurfaceHeight=dst.height-1, \
    .DestinationHorizontalAlign=HALIGN_128,.DestinationVerticalAlign=VALIGN_4
    if (!src.memory.va) {
        XE_EMIT(XY_FAST_COLOR_BLT,XE_DEST,.FillColor={(uint32_t)color,(uint32_t)(color>>32)});
    } else {
        XE_EMIT(XY_BLOCK_COPY_BLT,XE_DEST,.SourceX1=(int)from.x,.SourceY1=(int)from.y,
            .SourceBaseAddress=src.memory.va,.SourceTargetMemory=XY_MEM_SYSTEM,.SourceMOCS=9<<1,
            .SourcePitch=(src.tile4 ? src.pitch/4:src.pitch)-1,.SourceTiling=src.tile4 ? XY_TILE_4:XY_TILE_LINEAR,
            .SourceSurfaceType=XY_SURFTYPE_2D,.SourceSurfaceWidth=src.width-1,.SourceSurfaceHeight=src.height-1,
            .SourceHorizontalAlign=HALIGN_128,.SourceVerticalAlign=VALIGN_4);
    }
#undef XE_DEST
    XE_EMIT(MI_BATCH_BUFFER_END);
    return (dw-words)*4;
}
#undef XE_EMIT
static uint64_t xeClearColor(nm_format fmt,MTLClearColor c) {
    double v[]={c.red,c.green,c.blue,c.alpha};
    uint64_t color=0;
    for (unsigned i=0;i<4;i++) {
        double x=v[i];
        if (fmt==NM_RGBA16F) {
            _Float16 h=(_Float16)x; uint16_t u; memcpy(&u,&h,2); color|=(uint64_t)u<<(16*i);
        } else if (fmt==NM_R32F || fmt==NM_RG32F) {
            if (i<2) { float f=(float)x; uint32_t u; memcpy(&u,&f,4); color|=(uint64_t)u<<(32*i); }
        } else {
            x=fmax(0,fmin(1,x));
            if (fmt==NM_BGRA8_SRGB && i<3) x=x<=.0031308 ? 12.92*x : 1.055*pow(x,1/2.4)-.055;
            if (fmt==NM_RGB10A2) color|=(uint64_t)lrint(x*(i==3 ? 3:1023))<<(10*i);
            else if (fmt==NM_R16 || fmt==NM_RG16) {
                if (i<(fmt==NM_R16 ? 1u:2u)) color|=(uint64_t)lrint(x*65535)<<(16*i);
            } else {
                unsigned channel=((fmt==NM_BGRA8 || fmt==NM_BGRA8_SRGB) && i<3) ? 2-i:i;
                color|=(uint64_t)lrint(x*255)<<(8*channel);
            }
        }
    }
    return color;
}

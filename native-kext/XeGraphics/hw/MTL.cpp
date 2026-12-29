// SPDX-License-Identifier: MIT
#include "MTL.hpp"
#include "MTLOffsets.inc"
namespace xe::mtl {
// xe_probe.cpp checks PCI memory decoding and bus mastering before DMA.
bool pciReady(uint32_t id, uint16_t command, uint64_t bar2Bytes) {
    return id==0x7d558086 && command!=0xffff && (command&6)==6 && bar2Bytes>=(8u<<20);
}
// xe_ggtt.c xelpg_ggtt_pte_flags, IntelXeFB/IntelXeUma.h.
// System pages only. No local memory bit. The display DMA limit is 46 bits.
uint64_t pte(uint64_t pa, unsigned pat) {
    if (!pa || (pa&4095) || pa >= (1ull<<48) || pat>3) return 0;
    return pa | (uint64_t(pat)<<52) | 1;
}
bool Window::valid() const {
    return gsm && !(uintptr_t(gsm)&7) && base >= 4*1024*1024 && !(base&65535) &&
        bytes >= offset[Count] && uint64_t(base)+bytes <= ggttTop;
}
bool Window::change(Slot s, Block b, bool install) const {
    if (!valid() || s>=Count || !b.length || (b.length&4095) ||
        b.length>offset[s+1]-offset[s] || !pte(b.pa,3) ||
        b.pa+b.length > (1ull<<48)) return false;
    auto entries = gsm+offset[s]/page;
    const unsigned pat=uncached(s)?2:3;
    auto entry=[&](unsigned i) { return pte(pageOf?pageOf(b,i):b.pa+i*page,pat); };
    // Preflight the entire span before changing a single PTE.
    for (unsigned i=0; i<b.length/page; ++i) {
        auto expected=entry(i);
        if (!expected || (s==Linear && (expected&0xc00000000000ull)) || entries[i] != (install ? 0 : expected)) return false;
    }
    for (unsigned i=0; i<b.length/page; ++i)
        entries[i] = install ? entry(i) : 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return true;
}
bool tile4(Block table, Block pixels, unsigned pitch, Window::Page pageOf) {
    if (!table.cpu || (uintptr_t(table.cpu)&7) || table.length<dptBytes ||
        !pte(pixels.pa,2) || pitch<11520 || (pitch&127) ||
        uint64_t(pitch)*1920>pixels.length || (!pageOf && pixels.pa+uint64_t(pitch)*1920>(1ull<<46))) return false;
    auto out = static_cast<uint64_t *>(table.cpu);
    for (unsigned row=0; row<60; ++row)
        for (unsigned x=0; x<128; ++x) {
            if (x>=90) { *out++=0; continue; }
            unsigned i=row*(pitch/128)+x;
            auto pa=pageOf?pageOf(pixels,i):pixels.pa+uint64_t(i)*page;
            if (pa>=(1ull<<46) || !pte(pa,2)) return false;
            *out++=pte(pa,2);
        }
    return true;
}
// xe_probe.cpp setOffsets, lrc.h xeLrcRoot, xe_regs.h. PPHWSP precedes the register image.
bool lrc(Block b, uint32_t ring, uint64_t root, unsigned engine,
         uint32_t head, uint32_t tail, uint32_t &descriptor) {
    unsigned bytes=engine==3 ? copyBytes : ringBytes+contextBytes;
    if (!b.cpu || (uintptr_t(b.cpu)&3) || b.length<bytes ||
        !ring || (ring&4095) || uint64_t(ring)+bytes>(1ull<<32) ||
        !pte(root,0) || (engine!=0 && engine!=4 && engine!=3) || head>=ringBytes || tail>=ringBytes ||
        (head&3) || (tail&7)) return false;
    __builtin_memset(b.cpu,0,bytes);
    auto regs = static_cast<uint32_t *>(b.cpu)+(ringBytes+page)/4;
    auto list = engine==3 ? xp_gen12_xcs_offsets : engine ? xp_dg2_xcs_offsets : xp_mtl_rcs_offsets;
    unsigned i=0;
    while (*list) {
        unsigned op=*list++;
        if (op&128) { i+=op&127; continue; }
        unsigned n=op&63;
        regs[i++]=0x11080000 | ((op&64)?4096:0) | (2*n-1);
        while (n--) {
            unsigned reg=0, v;
            do { v=*list++; reg=(reg<<7)|(v&127); } while (v&128);
            regs[i]=(engine==3?0x22000:engine?0x1a000:0x2000)+4*reg;
            i+=2;
        }
    }
    regs[i]=0x05000001;
    regs[3]=0x90009;
    regs[5]=head;
    regs[7]=tail;
    regs[9]=ring;
    regs[11]=(ringBytes-page)|1;
    regs[0x31]=root>>32;
    // xe_m1a.h xePde and lrc.h xeLrcRoot: present, RW, WB PAT 3.
    regs[0x33]=uint32_t(root)|0x1b;
    descriptor=(ring+ringBytes)|0x119;
    return true;
}
// IntelXe::adsRegsets, GT0 only. Called on a validated ADS under GT/render
// forcewake after reset. The first RC engine owns the shared MCR entries.
void adsRegsets(Block b,uint32_t addr,uint32_t dssMask) {
    auto &header=static_cast<AdsBlob *>(b.cpu)->header;
    auto regs=reinterpret_cast<GuCRegister *>(static_cast<uint8_t *>(b.cpu)+regsetOffset);
    unsigned dss=dssMask ? unsigned(__builtin_ctz(dssMask)):0;
    uint32_t steer=2u | (dss/4)<<12 | (dss%4)<<20;
    unsigned n=0;
    auto engine=[&](unsigned cls,uint32_t base) {
        auto &list=header.state[cls][0];
        list.address=addr+regsetOffset+n*sizeof(GuCRegister);
        unsigned start=n;
        regs[n++]={base+0xc4,0,1,0};
        regs[n++]={base+0x98,0,0,0};
        regs[n++]={base+0x29c,0,1,0};
        regs[n++]={base+0x80,0,0,0};
        regs[n++]={base+0xa8,0,0,0};
        if (!cls) {
            regs[n++]={0x14800,0,1,0};
            constexpr uint32_t wa[]={0xe49c,0xe5f0,0xe4f4,0xe18c};
            for (auto reg:wa) regs[n++]={reg,0,steer|1u,0};
        }
        list.count=uint16_t(n-start);
    };
    engine(0,0x2000);
    engine(3,0x22000);
    engine(4,0x1a000);
}
bool ads(Block b, uint32_t addr, unsigned priv, uint32_t golden) {
    if (!b.cpu || (uintptr_t(b.cpu)&3) || !addr || !golden || ((addr|golden)&4095) ||
        b.length<privateOffset+uint64_t(priv) || uint64_t(addr)+privateOffset+priv>UINT32_MAX ||
        golden<uint64_t(addr)+privateOffset+priv || uint64_t(golden)+goldenBytes>(1ull<<32) ||
        uint64_t(golden)+goldenBytes>uint64_t(addr)+b.length) return false;
    __builtin_memset(b.cpu,0,b.length);
    auto &a=*static_cast<AdsBlob *>(b.cpu);
    a.policy.promote=500000;
    a.policy.valid=1;
    a.policy.maxWork=15;
    __builtin_memset(a.info.map,32,sizeof(a.info.map));
    for (unsigned c=0; c<=4; ++c) {
        if (c==1 || c==2) continue;
        a.info.map[c][0]=0;
        a.info.masks[c]=1;
        a.header.golden[c]=golden+(c==3 ? 0:2*page+(c==4 ? contextBytes:0));
        a.header.engineSize[c]=(c==3 ? 2*page : contextBytes)-page-96*4;
    }
    a.header.policies=addr+__builtin_offsetof(AdsBlob,policy);
    a.header.system=addr+__builtin_offsetof(AdsBlob,info);
    a.header.priv=addr+privateOffset;
    // xe_m4.h xeGucWa: MTL GT0 and media 13.00 use the same two KLVs.
    constexpr unsigned waOffset=(sizeof(AdsBlob)+63)&~63u;
    constexpr uint32_t wa[]={0x90020000,0x900b0000};
    static_assert(waOffset+sizeof(wa)<=regsetOffset);
    __builtin_memcpy(static_cast<uint8_t *>(b.cpu)+waOffset,wa,sizeof(wa));
    a.header.wa[0]=addr+waOffset;
    a.header.wa[2]=sizeof(wa);
    return true;
}
// IntelXe.cpp do_gt_reset and xe_probe.cpp stages 3/4. Caller holds GT/render wake.
bool reset(XeMMIO io) {
    io.write(0x941c,1);
    if (!io.poll(0x941c,1,0,5000000)) return false;
    if (!(io.read(0xc000)&1)) io.write(0x941c,8);
    return io.poll(0x941c,8,0,5000) && io.poll(0xc000,1,1,5000);
}
bool parameters(XeMMIO io, unsigned upload, uint32_t addr, uint8_t rev, uint32_t hwsp, bool media) {
    Partition p{};
    auto size=io.read(0xc050), base=io.read(0xc340);
    // Do not lock a GuC-only layout over GT1's HuC region. 8.5.4 GSC
    // image (561152 bytes), rounded to 16 KiB. No HuC DMA in this driver.
    constexpr unsigned mediaReserve=0x8c000;
    unsigned huc=media && !(size&1) ? mediaReserve : 0;
    if (!addr || !hwsp || ((addr|hwsp)&4095) || hwsp>0xffffd000 ||
        !partition(upload,huc,size,base,p)) return false;
    // IntelXe::programPatMocs, xe_m1a.h. A GT reset invalidates the
    // cache policy assumed by the GGTT. Media uses the relocated GSI.
    constexpr uint32_t pat[]={0,4,12,2,3};
    constexpr uint32_t global[]={0,0x100,0x100,0x10c,0x100,0x10c,0x100,0x10c,
                                 0x100,0x10c,0x100,0x100,0x100,0x100,0x104,0x100};
    constexpr uint32_t l3[]={0xb000b0,0x900090,0xd000d0,0x100010,0x500050,0xb000b0,0xb000b0,0x5000b0};
    for (unsigned i=0;i<5;++i) io.write(0x4800+4*i,pat[i]);
    for (unsigned i=0;i<16;++i) io.write(0x4000+4*i,global[i]);
    for (unsigned i=0;i<8;++i) io.write(0xb020+4*i,l3[i]);
    if (!(size&1)) {
        io.write(0xc050,p.size);
        if ((io.read(0xc050)&0xfffff001)!=(p.size|1)) return false;
        const unsigned agent=media ? 2u : 0u;
        io.write(0xc340,p.base|agent);
        if ((io.read(0xc340)&(0xffffc001|agent))!=(p.base|agent|1)) return false;
    }
    // MTL 12.74 / media 13.00, IntelXe/xe_m1b.h and mediaBringUp.
    // Run under the matching forcewake after reset, before either upload.
    auto setBits=[&](unsigned reg,uint32_t bits) {
        auto before=io.read(reg);
        if (before==~0u) return false;
        io.write(reg,before|bits);
        auto after=io.read(reg);
        return after!=~0u && (after&bits)==bits;
    };
    if (!setBits(0x8718,1u<<23)) return false; // Wa_22016670082 ENFORCE_RAR
    if (!media) for (unsigned i=0;i<3;++i) {
        unsigned engine=i==2?0x22000:i?0x1a000:0x2000;
        io.write(engine+0xc4,0x3f7e0912); // RING_CMD_CCTL, MTL UC MOCS index 9
        io.write(engine+0x98,~0u);
        io.write(engine+0x80,hwsp+i*page);
        io.write(engine+0x29c,0x80008);
    }
    if (!media) {
        io.write(0x14800,0x10001);
        if (!setBits(0xcf30,1u<<3)) return false; // Wa_14018575942
        io.write(0xe49c,0x02000200); // Wa_14017856879
        io.write(0xe5f0,0x00080008); // Wa_14015150844
        io.write(0xe4f4,0x00020002); // Wa_14020495402
        io.write(0xe18c,0x00010001); // sampler indirect state base
    }
    io.write(0xcee8,1);
    // SCRATCH0 precedes the 14 control dwords. Dual queue is GT0-only.
    const uint32_t wa=(1u<<22)|(media ? 0 : 1u<<11);
    uint32_t params[15]={0,0,wa,20,64,addr>>11,0x7d550000u|rev};
    for (unsigned i=0;i<15;++i) io.write(0xc180+4*i,params[i]);
    io.write(0xc064,0x8602);
    io.write(0x13816c,1);
    io.write(0xa168,io.read(0xa168)&~512u);
    return true;
}
}

// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Mt2Report.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mach-o/loader.h>

using namespace flmh;

// Local parser only. No device creation, callbacks, IOService or frame injection.
static uint8_t *imageBase(void *anchor,unsigned offset,const uint8_t (&uuid)[16]) {
    Dl_info info{};
    assert(anchor && dladdr(anchor,&info));
    auto *base=static_cast<uint8_t *>(info.dli_fbase);
    const auto *header=reinterpret_cast<const mach_header_64 *>(base);
    assert(header->magic==MH_MAGIC_64 && anchor==base+offset);
    auto *p=base+sizeof(*header);
    for (unsigned i=0;i<header->ncmds;i++) {
        const auto *cmd=reinterpret_cast<const load_command *>(p);
        if (cmd->cmd==LC_UUID) {
            assert(!memcmp(p+sizeof(*cmd),uuid,sizeof uuid));
            return base;
        }
        p+=cmd->cmdsize;
    }
    assert(false);
}

static uint8_t *framework() {
    void *lib=dlopen("/System/Library/PrivateFrameworks/MultitouchSupport.framework/MultitouchSupport",
                     RTLD_LOCAL|RTLD_NOW);
    assert(lib);
    const uint8_t uuid[]={0x08,0x88,0xd0,0xf6,0x4d,0x57,0x3d,0x4a,
                          0x90,0xbf,0x32,0x76,0x62,0xe6,0x32,0xea};
    return imageBase(dlsym(lib,"MTGetPathStageName"),0x13433,uuid);
}

static uint32_t read32(const uint8_t *p) {
    return le16(p)|(uint32_t(le16(p+2))<<16);
}

static void parseMouse(const uint8_t *wire) {
    static auto *base=framework();
    using Parser=bool (*)(const uint8_t *,int,void *,void *);
    auto mouse=reinterpret_cast<Parser>(base+0x11a3e);
    alignas(16) uint8_t device[8192]{};
    device[0x64]=1;
    uint8_t parsed[6]{};
    assert(mouse(wire,8,parsed,device));
    assert(!memcmp(wire,parsed,6) && parsed[0]==2 && parsed[1]<=1);
}

struct Capture {
    Mt2Report last{};
    bool accept=true;
    // Keep the main report visible to per-sample assertions. Parse and
    // validate every extra wire report independently, including sequence.
    unsigned frames=0, tails=0;
    bool needsTail=false;
    void (*checkContact)(const uint8_t *)=nullptr;
    static bool emit(void *ctx,const Mt2Report &r) {
        auto &self=*static_cast<Capture *>(ctx);
        if (!self.accept) return false;
        static auto *base=framework();
        using Parser=bool (*)(const uint8_t *,int,void *,void *);
        auto parse=reinterpret_cast<Parser>(base+0x1122f);
        alignas(16) uint8_t device[8192]{}, rep[4096]{};
        device[0x64]=1;
        const auto *h=r.bytes;
        assert(h[0]==0x44 && h[1]==uint8_t(self.frames+self.tails) && h[2]==22 && h[3]==2);
        assert(h[16]<=10 && h[17]==22 && r.size==22+22u*h[16]);
        assert(parse(h,r.size,rep,device));
        assert(rep[8]==0x44 && rep[0x10]==h[1] && rep[0x48]==h[16]);
        assert(read32(rep)==read32(h+4) && rep[0x34]==0);
        assert(!memcmp(rep+0x50,h,22));
        for (unsigned i=0;i<h[16];i++) {
            const auto *wire=h+22+22*i;
            auto *record=rep+0x74+30*i;
            assert(!memcmp(record,wire,22));
            using Convert=void (*)(const int16_t *,void *,const void *,uint64_t,unsigned,double);
            auto convert=reinterpret_cast<Convert>(base+0x16ed0);
            const int16_t edges[]={7869,-7356,9956,-174};
            alignas(16) uint8_t contact[96]{};
            convert(edges,contact,record,123,0,0.5);
            assert(read32(contact+16)==wire[0] && read32(contact+20)==wire[1]);
            assert(read32(contact+24)==wire[2] && wire[2]>=1 && wire[2]<=5);
            float density,velocity[2];
            memcpy(&density,contact+0x5c,4);
            memcpy(velocity,contact+0x4c,8);
            assert(density==(wire[1]==5 ? 0.f : 192.f/256));
            assert(velocity[0]==int16_t(le16(wire+8))/8.f);
            assert(velocity[1]==int16_t(le16(wire+10))/8.f);
            if (self.checkContact) self.checkContact(contact);
            float xy[2];
            memcpy(xy,contact+32,sizeof xy);
            assert(xy[0]==(int16_t(le16(wire+4))+7356)/15225.f);
            assert(xy[1]==(int16_t(le16(wire+6))+174)/10130.f);
        }
        if (r.buttonChanged) parseMouse(r.mouse);
        if (self.needsTail) {
            assert(!h[16] && !r.buttonChanged && r.mouse[1]==self.last.mouse[1]);
            assert(read32(h+4)==uint32_t(read32(self.last.bytes+4)+1));
            self.needsTail=false;
            ++self.tails;
            return true;
        }
        self.needsTail=h[16] && h[23]==5;
        self.last=r;
        ++self.frames;
        return true;
    }
};

// SPDX-License-Identifier: MIT
#include "../core/Mt2Report.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mach-o/loader.h>

using namespace flmh;

// Local parser only. No device creation, callbacks, IOService or frame injection.
static uint8_t *framework() {
    void *lib=dlopen("/System/Library/PrivateFrameworks/MultitouchSupport.framework/MultitouchSupport",
                     RTLD_LOCAL|RTLD_NOW);
    assert(lib);
    Dl_info info{};
    auto *anchor=dlsym(lib,"MTGetPathStageName");
    assert(anchor && dladdr(anchor,&info));
    auto *base=static_cast<uint8_t *>(info.dli_fbase);
    const auto *header=reinterpret_cast<const mach_header_64 *>(base);
    assert(header->magic==MH_MAGIC_64 && anchor==base+0x13433);
    const uint8_t uuid[]={0x08,0x88,0xd0,0xf6,0x4d,0x57,0x3d,0x4a,
                          0x90,0xbf,0x32,0x76,0x62,0xe6,0x32,0xea};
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

static uint32_t read32(const uint8_t *p) {
    return le16(p)|(uint32_t(le16(p+2))<<16);
}

struct Capture {
    Mt2Report last{};
    bool accept=true;
    unsigned frames=0;
    static bool emit(void *ctx,const Mt2Report &r) {
        auto &self=*static_cast<Capture *>(ctx);
        if (!self.accept) return false;
        static auto *base=framework();
        using Parser=bool (*)(const uint8_t *,int,void *,void *);
        auto parse=reinterpret_cast<Parser>(base+0x1122f);
        alignas(16) uint8_t device[8192]{}, rep[4096]{};
        device[0x64]=1;
        const auto *h=r.bytes;
        assert(h[0]==0x44 && h[1]==uint8_t(self.frames) && h[2]==22 && h[3]==2);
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
            float xy[2];
            memcpy(xy,contact+32,sizeof xy);
            assert(xy[0]==(int16_t(le16(wire+4))+7356)/15225.f);
            assert(xy[1]==(int16_t(le16(wire+6))+174)/10130.f);
        }
        auto mouse=reinterpret_cast<Parser>(base+0x11a3e);
        uint8_t parsed[6]{};
        assert(mouse(r.mouse,sizeof r.mouse,parsed,device));
        assert(!memcmp(r.mouse,parsed,6) && parsed[0]==2 && parsed[1]<=1);
        self.last=r;
        ++self.frames;
        return true;
    }
};

int main() {
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    Gxtp7863Report r{};
    r.scan=65530;
    assert(adapter.update(r,1));
    auto &frame=log.last;
    auto *h=frame.bytes;
    assert(frame.size==22 && read32(h+4)==6553);
    uint64_t now=1;
    auto next=[&] {
        r.scan+=10;
        now+=1000;
        assert(adapter.update(r,now));
    };
    for (unsigned n=1;n<=5;n++) {
        r.count=n;
        for (unsigned i=0;i<n;i++) r.contacts[i]={uint8_t(15-i),true,true,uint16_t(i*100),0};
        next();
        if (n==1) assert(read32(h+4)==6554);
        assert(h[16]==n && int16_t(le16(h+26))==-7356 && le16(h+28)==9956);
        for (unsigned i=0;i<n;i++) assert(h[22+22*i]==16-i && h[23+22*i]==3);
        for (unsigned i=0;i<n;i++) {
            r.contacts[i].x+=n==2 ? 0 : 100;
            r.contacts[i].y=n==4 ? 0 : 100;
        }
        next();
        for (unsigned i=0;i<n;i++) {
            const auto *p=h+22+22*i;
            assert(p[1]==4 && (le16(p+6)==9956)==(n==4));
            assert(int16_t(le16(p+4))==-7356+int((r.contacts[i].x*15225u+1842)/3684));
        }
        r.click=true;
        r.contacts[0].confident=false;
        next();
        assert(frame.buttonChanged && frame.mouse[0]==2 && frame.mouse[1]==1);
        assert(h[16]==n && h[22*n]==16 && h[22*n+1]==5);
        r.click=false;
        r.count=0;
        next();
        assert(frame.buttonChanged && !frame.mouse[1] && h[16]==n-1);
        for (unsigned i=0;i<n-1;i++) assert(h[23+22*i]==5);
        next();
        assert(frame.size==22 && !frame.buttonChanged);
    }
    r.count=5;
    for (unsigned i=0;i<5;i++) r.contacts[i]={uint8_t(i),true,true,65535,65535};
    next();
    assert(le16(h+26)==7869 && int16_t(le16(h+28))==-174);
    for (auto &c:r.contacts) c.id+=5;
    log.accept=false;
    assert(!adapter.update(r,now));
    log.accept=true;
    next();
    assert(h[16]==10 && frame.size==242);
    for (unsigned i=0;i<10;i++) assert(h[23+22*i]==(i<5 ? 3 : 5));
    assert(adapter.release() && h[16]==5);
    r={};
    next();
    assert(!h[16]);
    const auto time=read32(h+4);
    now+=uint64_t(0x100000000ULL-time+3)*1000;
    assert(adapter.update(r,now) && read32(h+4)==3);
    for (unsigned i=0;i<256;i++) next();
    uint8_t raw[30]={4,0x13,0x32,0x07,0x40,0x04};
    raw[28]=raw[29]=1;
    assert(r.decode(raw,sizeof raw));
    next();
    assert(h[16]==1 && h[22]==2 && h[23]==3 && frame.mouse[1]);
    assert(le16(h+26)==257 && le16(h+28)==4891);
    raw[1]=0x11;
    raw[29]=0;
    assert(r.decode(raw,sizeof raw));
    next();
    assert(h[23]==5 && frame.buttonChanged && !frame.mouse[1]);
    std::puts("PASS MT2 0-5 paths, click, palm, lifts, retry, scan/time/sequence wrap, 25G342 parser + MTContact");
}

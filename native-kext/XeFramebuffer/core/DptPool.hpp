// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeMTLDriver/Surface.h"

namespace xe {
// One device gate. The GGTT window is exclusive, 64 KiB per DPT.
// A pending or live plane holds a reference separate from every client.
class DptPool {
public:
    static constexpr unsigned capacity=3, bytes=65536;
    struct Pages {
        void *descriptor;
        bool (*pin)(void *,unsigned);
        uint64_t (*page)(void *,unsigned);
        void (*drop)(void *);
    };
    struct Key { uint32_t id; uint64_t fence; };
private:
    struct Slot {
        Key key;
        Pages pages;
        unsigned length,refs;
        bool panel;
    } slots[capacity]{};
    uint64_t *tables=nullptr;
    uint32_t base=0;
    Slot *pending=nullptr,*live=nullptr;
    uint64_t flip=0,last=0;
    uint64_t *table(Slot &s) { return tables+(static_cast<unsigned>(&s-slots)*bytes/8); }
    uint32_t address(Slot &s) const { return base+static_cast<unsigned>(&s-slots)*bytes; }
    Slot *find(Key k) {
        for (auto &s:slots) if (k.id && s.key.id==k.id && s.key.fence==k.fence) return &s;
        return nullptr;
    }
    void reap(Slot &s) {
        if (s.refs || &s==pending || &s==live) return;
        __builtin_memset(table(s),0,bytes);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        auto p=s.pages;
        s={};
        p.drop(p.descriptor);
    }
    static bool fill(uint64_t *out,const XeSurfaceLayout &layout,Pages p) {
        unsigned used=0;
        for (unsigned i=0;i<layout.planes;++i) {
            auto &v=layout.plane[i];
            unsigned tiles=unsigned((v.width*v.element+127)/128),stride=1;
            while (stride<tiles) stride*=2;
            unsigned rows=unsigned((v.height+31)/32);
            if (stride*rows>bytes/8-used) return false;
            for (unsigned y=0;y<rows;++y) {
                for (unsigned x=0;x<tiles;++x) {
                    auto pa=p.page(p.descriptor,unsigned(v.offset+y*32*v.pitch+x*4096));
                    if (!pa || (pa&4095) || pa>=(1ull<<46)) return false;
                    out[used+x]=pa|(2ull<<52)|1;
                }
                used+=stride;
            }
        }
        return true;
    }
public:
    DptPool()=default;
    DptPool(const DptPool &)=delete;
    bool attach(void *cpu,unsigned length,uint32_t ggtt) {
        if (tables || !cpu || (uintptr_t(cpu)&7) || length<capacity*bytes || !ggtt ||
            ggtt%bytes || uint64_t(ggtt)+capacity*bytes>(1ull<<32)) return false;
        tables=static_cast<uint64_t *>(cpu);
        base=ggtt;
        __builtin_memset(tables,0,capacity*bytes);
        return true;
    }
    bool detach() {
        if (count()) return false;
        tables=nullptr;
        base=0;
        last=flip=0;
        return true;
    }
    unsigned count() const {
        unsigned n=0;
        for (auto &s:slots) n+=s.key.id!=0;
        return n;
    }
    uint32_t insert(Key k,const XeSurfaceLayout &layout,Pages p) {
        if (!tables || !k.id || !k.fence || !p.descriptor || !p.pin || !p.page || !p.drop ||
            !layout.tile4 || layout.width>2880 || layout.height>1920 || !xeValidSurface(&layout)) return 0;
        Slot *free=nullptr;
        for (auto &s:slots) {
            if (s.key.id==k.id || s.pages.descriptor==p.descriptor) return 0;
            if (!s.key.id && !free) free=&s;
        }
        if (!free || !p.pin(p.descriptor,unsigned(layout.bytes))) return 0;
        if (!fill(table(*free),layout,p)) {
            __builtin_memset(table(*free),0,bytes);
            p.drop(p.descriptor);
            return 0;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *free={k,p,unsigned(layout.bytes),1,layout.width==2880 && layout.height==1920 &&
            layout.format==XeRGB10A2 && !layout.plane[0].offset};
        return address(*free);
    }
    bool owns(Key k,const void *descriptor) {
        auto s=find(k);
        return s && s->refs && s->pages.descriptor==descriptor;
    }
    bool retain(Key k,void *authorized,Pages &p,unsigned &length) {
        auto s=find(k);
        if (!s || !s->refs || s->refs==~0u || s->pages.descriptor!=authorized) return false;
        ++s->refs;
        p=s->pages;
        length=s->length;
        return true;
    }
    bool release(Key k) {
        auto s=find(k);
        if (!s || !s->refs) return false;
        --s->refs;
        reap(*s);
        return true;
    }
    uint32_t queue(Key k,uint64_t fence) {
        auto s=find(k);
        if (!s || !s->panel || !s->refs || pending || live==s || fence<=last || fence<=k.fence) return 0;
        pending=s;
        flip=fence;
        return address(*s);
    }
    bool retire(uint64_t fence,uint32_t latched) {
        if (!pending || flip!=fence || address(*pending)!=latched) return false;
        auto old=live;
        live=pending;
        pending=nullptr;
        last=fence;
        if (old) reap(*old);
        return true;
    }
    // Only after failed enqueue or confirmed restoration of the old plane.
    bool cancel(uint64_t fence) {
        if (!pending || flip!=fence) return false;
        auto s=pending;
        pending=nullptr;
        reap(*s);
        return true;
    }
    bool handBack(uint32_t target,uint32_t observed) {
        if (pending || !observed || observed==~0u || observed!=target ||
            (target>=base && target-base<capacity*bytes)) return false;
        auto old=live;
        live=nullptr;
        if (old) reap(*old);
        return true;
    }
};
}

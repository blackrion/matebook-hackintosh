// SPDX-License-Identifier: MIT
static void poolLimits() {
    DptPool pool;
    std::vector<uint64_t> tables(3*8192);
    assert(pool.attach(tables.data(),3*65536,0x10000));
    struct Backing {
        unsigned refs=0;
        bool invalid=false;
        DptPool::Pages pages() {
            return {this,[](void *p,unsigned) { ++static_cast<Backing *>(p)->refs; return true; },
                [](void *p,unsigned off)->uint64_t {
                    return static_cast<Backing *>(p)->invalid && off==4096 ? 7:0x20000000+off*2;
                },[](void *p) { auto &n=static_cast<Backing *>(p)->refs; assert(n); --n; }};
        }
    } blocks[4];
    for (unsigned f:{XeBGRA8,XeRGB10A2,XeNV12,XeP010}) {
        unsigned planes=f>=XeNV12 ? 2:1;
        unsigned bpp=planes==1 ? 4:f==XeNV12 ? 1:2;
        unsigned pitch=(2880*bpp+127)&~127u;
        XeSurfaceLayout l{f,planes,1,2880,1920,pitch*(planes==1 ? 1920u:2880u),
            {{2880,1920,bpp,pitch,0},{1440,960,2*bpp,pitch,pitch*1920}}};
        auto bad=l;
        bad.plane[0].pitch-=64;
        assert(!pool.insert({1,1},bad,blocks[0].pages()));
        bad=l; bad.height+=2;
        assert(!pool.insert({1,1},bad,blocks[0].pages()));
        blocks[0].invalid=true;
        assert(!pool.insert({1,1},l,blocks[0].pages()) && !blocks[0].refs && !tables[0]);
        blocks[0].invalid=false;
        for (unsigned i=0;i<3;++i)
            assert(pool.insert({i+1,1},l,blocks[i].pages())==(i+1)*65536);
        assert(!pool.insert({4,1},l,blocks[3].pages()) && !blocks[3].refs);
        assert(!pool.detach() && pool.count()==3 && (tables[1]&0xffffffff)==0x20002001);
        if (planes==2) {
            unsigned stride=f==XeNV12 ? 32:64;
            assert((tables[stride*60]&0xffffffff)==0x20000001+pitch*1920*2);
            assert(!pool.queue({1,1},2));
        } else if (f==XeRGB10A2) {
            assert(pool.queue({1,1},2)==65536 && !pool.cancel(1) && pool.cancel(2));
        } else assert(!pool.queue({1,1},2));
        for (unsigned i=0;i<3;++i) assert(pool.release({i+1,1}) && !blocks[i].refs);
        for (auto e:tables) assert(!e);
    }
    assert(pool.detach());
}

#include "../XeGraphics/core/SurfaceGrant.hpp"
static void providerHandoff(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    auto &display=*owner.clientSpace(0);
    display.display=true;
    Continuous d(b,gpu,display);
    for (unsigned i=0;i<3;i++) assert(display.remove(d.block.group[0].ids[i]));
    auto pool=b.boot.leaseSurfaces();
    assert(pool && !b.boot.leaseSurfaces() && !b.boot.scanout());
    XeSurfaceLayout layout{XeRGB10A2,1,1,2880,1920,pixelBytes,{{2880,1920,4,11520,0}}};
    SharedTile tiles[2]{};
    unsigned refs=0;
    for (unsigned i=0;i<2;i++) {
        auto &tile=tiles[i];
        tile.pa=0x300000000ull+i*0x2000000;
        auto lookup=[&](unsigned id,unsigned task)->SharedTile * {
            if (task!=1 || id!=i+1) return nullptr;
            ++refs;
            return &tile;
        };
        auto drop=[&](SharedTile *t){ assert(t==&tile && refs); --refs; };
        assert(!authorizedSurface(2,i+1,&tile,lookup,drop));
        assert(!authorizedSurface(1,i+1,tiles+(1-i),lookup,drop));
        assert(authorizedSurface(1,i+1,&tile,lookup,drop) && !refs);
        auto pages=tile.pages();
        DptPool::Pages pin{pages.descriptor,pages.pin,pages.page,pages.drop};
        uint64_t token=2*i+2;
        DptPool::Key k{i+1,token-1};
        assert(!d.pipe.importSurface(*pool,k,layout,pin,k.fence,500) && !tile.refs);
        assert(d.pipe.importSurface(*pool,k,layout,pin,token,500) && tile.refs==1);
        assert(d.pipe.produced(token,d.time+100));
        b.regs[0x701ac]=b.regs[0x7019c];
        d.blank();
        assert(d.done==token && pool->count()==1 && tile.refs==1 && !tiles[1-i].refs);
    }
    assert(b.boot.handBack() && !pool->count() && !tiles[1].refs && display.close(gpu));
    puts("task-scoped surface lookup: foreign/recycled denied, 2 provider flips, 0 pins");
}

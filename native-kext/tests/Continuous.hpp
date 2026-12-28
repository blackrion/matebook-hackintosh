// SPDX-License-Identifier: MIT
#pragma once
#include "Board.hpp"
#include "../XeGraphics/core/Stamp.hpp"

// Keep one transaction, one set of imports and one hardware frame counter
// alive for the entire run. Only an actual sleep cycle rebases FRMCOUNT.
struct Continuous {
    Board &board;
    Graphics &gpu;
    AddressSpace &space;
    VBlank vbl;
    uint64_t time=0,done=0,retired=0;
    Transaction pipe;
    XeBatchBlock block{};
    XeSubmitArgs args{0,1,{7,8,{}}};
    XeKernelCommand cmd{2,sizeof(cmd),0};
    Events events;
    StampBank bank;
    unsigned *words;
    unsigned sequence[3]{};
    Continuous(Board &b,Graphics &g,AddressSpace &s):board(b),gpu(g),space(s),
        pipe(b.mmio(),this,[](void *p,uint64_t n){static_cast<Continuous *>(p)->done=n;}),
        events{this,[](void *p)->uint64_t{return static_cast<Continuous *>(p)->token();},
          [](void *p,uint64_t n){static_cast<Continuous *>(p)->retired=n;},
          [](void *p,uint32_t master) {
              auto &f=*static_cast<Continuous *>(p);
              f.vbl.handle(f.board.mmio(),f.pipe,master,f.time);
          },this,[](void *p,uint64_t n) {
              auto &f=*static_cast<Continuous *>(p);
              assert(f.pipe.produced(n,f.time+100));
          }},words(static_cast<unsigned *>(b.boot.stamps().cpu)) {
        assert(bank.start(words,3));
        bind();
        blank();
    }
    unsigned token() const {
        return words[space.lane<0 ? 16:Contexts::stamp(unsigned(space.lane))/4];
    }
    void bind() {
        assert(space.open(5) && space.open(6) && space.createShmem(page) && space.createShmem(page));
        assert(space.open(8) && space.notify());
        block.count=1; block.end=sizeof(cmd); block.resources=16; block.groups=3;
        block.group[0].used=block.group[1].used=6; block.group[2].used=4;
        // Three DPT-backed panel surfaces and thirteen noncontiguous buffers.
        for (unsigned i=0;i<16;i++) {
            auto &id=block.group[i/6].ids[i%6];
            if (i<3) {
                auto dpt=static_cast<uint64_t *>(board.allocs[3].cpu)+i*8192;
                auto va=0x2000000ull*(i+1);
                assert(space.importPages(va,pixelBytes,dpt,[](void *p,unsigned off)->uint64_t {
                    unsigned tile=off/page;
                    return static_cast<uint64_t *>(p)[tile/90*128+tile%90]&((1ull<<46)-page);
                },id));
                for (unsigned off=0;off<pixelBytes;off+=page)
                    assert(space.entry(va+off)==((0x200000000ull+i*0x2000000+off)|0x1b));
            } else {
                uint64_t pa=0x400000000ull+i*8192;
                assert(space.importPages(0x400000+(i-3)*page,page,&pa,[](void *p,unsigned)->uint64_t {
                    return *static_cast<uint64_t *>(p);
                },id));
            }
        }
        uint32_t invalid=0;
        assert(!space.bind(0x400000,0x800000,65536,invalid));
        unsigned last=block.group[2].ids[3];
        block.group[2].ids[3]=block.group[0].ids[0];
        assert(!submit(sizeof(block)));
        block.group[2].ids[3]=UINT32_MAX;
        assert(!submit(sizeof(block)));
        block.group[2].ids[3]=last;
        assert(!submit(offsetof(XeBatchBlock,group)+3*sizeof(XeResourceGroup)-1));
    }
    bool submit(unsigned bytes) {
        return space.submitPages(gpu,&args,sizeof(args),{7,&cmd,sizeof(cmd)},{8,&block,bytes},0,
            this,[](void *p,uint64_t root,uint64_t token) {
                auto &d=*static_cast<Continuous *>(p);
                return d.space.lane<0 ? d.board.boot.stage(root,token):uint64_t(1);
            });
    }
    void signal(unsigned lane) {
        assert(lane<3);
        auto &word=words[StampBank::offset(lane)/4];
        word=++sequence[lane];
        assert(bank.advance(lane,word) && !bank.advance(lane,word) && !bank.advance(lane,word-1));
    }
    uint64_t period=PanelMode::frameNs;
    void blank() {
        auto &r=board.regs;
        ++r[0x70040]; time+=period;
        r[0x190008]|=1; r[0x190010]=0x10000;
        r[0x44200]=0x80010000; r[0x44408]=1;
        assert(interrupt(board.mmio(),gpu,space,events));
    }
    uint64_t frame(unsigned n,unsigned prior=0) {
        unsigned index=(n-1)%3;
        auto target=board.boot.scanout(index);
        auto &r=board.regs;
        uint32_t old=r[0x701ac];
        auto &ids=block.group[0].ids;
        std::swap(ids[0],ids[index]);
        assert(target && target!=old && pipe.idle() && submit(sizeof(block)));
        std::swap(ids[0],ids[index]);
        assert(!space.remove(block.group[2].ids[3]));
        assert(token()==n && pipe.submitTransaction(n,target,500,true));
        r[0x190008]|=1; r[0x190010]=r[0x190018]=1; r[0x190060]=0x80000001;
        assert(interrupt(board.mmio(),gpu,space,events) && retired==n);
        signal(0);
        assert(done==(n==prior+1 ? 0:n-1) && r[0x701ac]==old && r[0x7019c]==target && r[0x70188]==90);
        r[0x701ac]=target;
        blank();
        auto stats=pipe.stats();
        assert(done==n && stats.latched==n-prior && !stats.missed && !stats.skipped && !stats.lateFence && !stats.phaseErrorNs);
        return done;
    }
};

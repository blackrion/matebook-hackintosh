// SPDX-License-Identifier: MIT
#include "Board.hpp"
int main(int argc,char **argv) {
    assert(pte((1ull<<48)-4096,3)==0x30fffffffff001ull);
    assert(!pte(1ull<<48,0) && !pte(1,1) && !pte(4096,4));
    uint32_t desc=0;
    std::vector<uint32_t> image((ringBytes+contextBytes)/4);
    Block storage{&image,image.data(),page,image.size()*4};
    assert(!lrc(storage,page,0,0,0,0,desc));
    assert(!lrc(storage,page,page,4,0,4,desc));
    assert(!lrc(storage,page,page,0,ringBytes,0,desc));
    assert(!lrc(storage,page,page,1,0,0,desc));
    assert(lrc(storage,page,page,4,4,16,desc) && desc==0x5119);
    auto regs=image.data()+(ringBytes+page)/4;
    assert(regs[5]==4 && regs[7]==16 && regs[9]==page);
    Block pix{&image,nullptr,0x200000,pixelBytes};
    assert(!tile4(storage,pix,11519));
    pix.length-=page;
    assert(!tile4(storage,pix,11520));
    pix.length+=page;
    pix.pa=1ull<<46;
    assert(!tile4(storage,pix,11520));
    Board b;
    Block block{&b,nullptr,4096,8192};
    b.w.gsm[1]=1;
    assert(!b.w.change(CSS,block,true) && !b.w.gsm[0]);
    b.w.gsm[1]=0;
    assert(b.w.change(CSS,block,true) && !b.w.change(CSS,block,true));
    block.pa+=page;
    assert(!b.w.change(CSS,block,false));
    block.pa-=page;
    assert(b.w.change(CSS,block,false));
    for (unsigned i=1;i<=4;++i) { Board s; s.barFault=i; s.run(); }
    for (unsigned i=1;i<=9;++i) { Board s; s.fail=i; s.run(); }
    for (auto f:{Board::wake,Board::gt,Board::size,Board::base,Board::dma,
                 Board::ready,Board::klv,Board::enable}) { Board s; s.fault=f; s.run(); }
    for (unsigned i=1;i<=2;++i) { Board s; s.shutdownFault=i; s.run(); }
    b.run(argc>1?argv[1]:nullptr);
    puts("7D55 simulated GT0/GGTT/ADS/DMA/CCS0+RCS0/CT/stamp/Tile4 DPT latch/stop, 30 reboots of GuC, 23 faults, 0 live blocks");
}

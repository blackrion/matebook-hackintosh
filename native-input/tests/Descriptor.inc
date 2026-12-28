// SPDX-License-Identifier: MIT
// Walk the actual ID 4 short items. Bit offsets include the report ID.
static void descriptorLayout() {
    struct Field { unsigned usage,bit,width,max; };
    Field fields[34]{};
    unsigned page=0,id=0,width=0,count=0,max=0,bit=8,used=0;
    unsigned usages[8]{},local=0;
    for (size_t i=0;i<sizeof descriptor;) {
        unsigned tag=descriptor[i++],n=tag&3,value=0;
        if (n==3) n=4;
        assert(tag!=0xfe && i+n<=sizeof descriptor);
        for (unsigned j=0;j<n;++j) value|=unsigned(descriptor[i++])<<(8*j);
        switch (tag&0xfc) {
            case 0x04: page=value; break;
            case 0x08: assert(local<8); usages[local++]=(page<<16)|value; break;
            case 0x24: max=value; break;
            case 0x74: width=value; break;
            case 0x84: id=value; break;
            case 0x94: count=value; break;
            case 0x80:
                if (id!=4) break;
                assert(value==2 || value==3);
                if (value==3) {
                    assert(used<34);
                    fields[used++]={0,bit,width*count,0};
                    bit+=width*count;
                } else {
                    assert(count==local);
                    for (unsigned j=0;j<count;++j) {
                        assert(used<34);
                        fields[used++]={usages[j],bit,width,max};
                        bit+=width;
                    }
                }
                break;
        }
        if (!(tag&12)) local=0;
    }
    assert(used==34 && bit==240);
    auto check=[&](unsigned i,unsigned u,unsigned pos,unsigned size,unsigned limit) {
        auto f=fields[i];
        assert(f.usage==u && f.bit==pos && f.width==size && f.max==limit);
    };
    for (unsigned i=0;i<5;++i) {
        unsigned j=6*i,b=8+40*i;
        check(j,0xd0047,b,1,1);
        check(j+1,0xd0042,b+1,1,1);
        check(j+2,0,b+2,2,0);
        check(j+3,0xd0051,b+4,4,15);
        check(j+4,0x10030,b+8,16,3684);
        check(j+5,0x10031,b+24,16,2176);
    }
    check(30,0xd0056,208,16,65535);
    check(31,0xd0054,224,8,127);
    check(32,0x90001,232,1,1);
    check(33,0,233,7,0);
    for (unsigned flags=0;flags<4;++flags) {
        uint8_t raw[30]={4};
        auto put=[&](unsigned index,unsigned v) {
            auto f=fields[index];
            for (unsigned i=0;i<f.width;++i)
                raw[(f.bit+i)/8]|=((v>>i)&1)<<((f.bit+i)%8);
        };
        for (unsigned i=0;i<5;++i) {
            put(i*6,flags&1); put(i*6+1,flags>>1); put(i*6+3,15-i);
            put(i*6+4,3684-i); put(i*6+5,2176-i);
        }
        put(30,0xa55a); put(31,5); put(32,flags&1);
        Gxtp7863Report r{};
        assert(r.decode(raw,sizeof raw) && r.scan==0xa55a && r.count==5 && r.click==(flags&1));
        assert(r.active==(flags==3 ? 0xf800 : 0));
        for (unsigned i=0;i<5;++i) {
            const auto &c=r.contacts[i];
            assert(c.confident==bool(flags&1) && c.tip==bool(flags&2));
            assert(c.id==15-i && c.x==3684-i && c.y==2176-i);
        }
    }
    std::puts("PASS GXTP7863 ID 4 descriptor 240 bits, five slots, all confidence/tip combinations");
}

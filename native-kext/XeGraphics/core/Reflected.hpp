// SPDX-License-Identifier: MIT
// Included inside xe::profile. The reflected arena reserves ISA at +1/+2,
// state at +3/+5 and the writable post-sync page at +4 (all in 4 KiB pages).
// The provider must seal the binding tables and pointer arrays with the ISA.
constexpr uint64_t code=0xfe1000, heap=0xfe6000, syncVA=0xfe4008;
inline uint64_t address(const uint32_t *p) { return p[0] | (uint64_t(p[1])<<32); }
struct Cursor {
    const uint32_t *p;
    unsigned left;
    bool is(unsigned h) const { return left && *p==h; }
    const uint32_t *take(unsigned h) {
        unsigned n=h>>16==0x6904 ? 1:2+(h&255);
        if (left<n || !is(h)) return nullptr;
        auto q=p;
        p+=n;
        left-=n;
        return q;
    }
};

template<class Resolve>
bool reflected(Cursor c,bool compute,Resolve resolve) {
    auto type=compute ? ComputeISA:RenderISA;
    // Conservative full reservation through the fourth 256 KiB MRT.
    if (!resolve(code,8192,false,type) || !resolve(code+8192,4096,false,State) ||
        !resolve(code+16384,4096,false,State) || !resolve(syncVA,8,true,Data) ||
        !resolve(heap,0x1da000,true,Data)) return false;
    auto kernel=[&](uint64_t off,unsigned page) {
        return !(off&63) && off>=page && off-page<(compute ? 8192u:4096u) &&
               resolve(code+off,64,false,type);
    };
    if (compute) {
        if (!c.take(0x69040302)) return false;
        auto base=c.take(0x61010014);
        if (!base) return false;
        for (unsigned i=1;i<22;++i) {
            if (i==4 || i==6) {
                if (base[i]!=0xfe3021 && !(i==6 && base[i]==0x21)) return false;
            } else if (base[i]!=vector[1+i]) return false;
        }
        auto pool=c.take(0x79190002);
        auto front=c.take(0x72000004);
        auto w=c.take(0x72080025);
        if (!pool || address(pool+1)!=0xfe3002 || pool[3]!=4096 || !front ||
            __builtin_memcmp(front,vector+23,24) || !w || c.left || !kernel(w[18],0)) return false;
        uint64_t threads=1;
        for (unsigned i=0;i<39;++i) {
            if (i>=7 && i<=9) {
                if (!w[i] || w[i]>65535) return false;
                threads*=w[i];
            } else if (i==6) {
                if (w[i]>1023) return false;
                threads*=w[i]+1;
            } else if (i==18) continue;
            else if (i==22) { if (w[i]<64 || w[i]>84) return false; }
            else if (i==23) {
                if (!(w[i]&0x3ff) || (w[i]&~0x102703ffu) || ((w[i]>>16)&7)>6) return false;
            } else if (i==24) { if (w[i]>15) return false; }
            else if (w[i]!=(i>=31 ? 0:vector[29+i])) return false;
        }
        return threads<=UINT32_MAX;
    }
    // Use the reviewed reset packets for invariant fields only. Variable
    // packets consume their own lengths and may change the following offsets.
    unsigned streams=0,topology=0,indexBytes=0,indexWidth=0,maxVertices=65536;
    bool depth=false,ms=false;
    for (unsigned i=0;i<sizeof(triangle)/4;) {
        auto ref=triangle+i;
        unsigned h=*ref, n=h>>16==0x6904 ? 1:2+(h&255);
        i+=n;
        if (h==0x79000002) {
            if (auto s=c.take(0x782f0000)) if (s[1]!=512) return false;
            auto scissor=c.take(0x780f0000);
            if (!scissor || scissor[1]!=768) return false;
        }
        if (h==0x784e0002 && depth) {
            auto clear=c.take(0x78040001);
            if (!clear || clear[1] || clear[2]) return false;
        }
        if (h==0x78090001 && c.left && (*c.p>>16)==0x7808) {
            streams=((*c.p&255)+1)/4;
            if (!streams || streams>16) return false;
            auto vb=c.take(0x78080000+4*streams-1);
            auto ve=c.take(0x78090000+2*streams-1);
            if (!vb || !ve) return false;
            for (unsigned j=0;j<streams;j++) {
                auto v=vb+1+4*j;
                auto e=ve+1+2*j;
                unsigned stride=v[0]&4095;
                uint64_t va=address(v+1);
                unsigned offset=e[0]&4095,width=0,controls=0x11110000,align=4;
                // ISL float, half, normalized byte and signed/unsigned int4.
                switch ((e[0]>>16)&511) {
                case 216: width=4; controls=0x12230000; break;
                case 133: width=8; controls=0x11230000; break;
                case 64: width=12; controls=0x11130000; break;
                case 0: case 1: case 2: width=16; break;
                case 132: width=8; align=2; break;
                case 208: width=4; align=2; controls=0x11230000; break;
                case 199: width=4; align=1; break;
                default: return false;
                }
                if (!stride || (v[0]&~4095u)!=((j<<26)|0x24000) || va<heap ||
                    va%align || v[3]<offset+width || !resolve(va,v[3],false,Data) ||
                    (e[0]>>25)!=2*j+1 || (e[0]&0xf000) || e[1]!=controls) return false;
                unsigned available=(v[3]-offset-width)/stride+1;
                if (available<maxVertices) maxVertices=available;
            }
            continue;
        }
        if (h==0x78490001 && streams) {
            for (unsigned j=0;j<streams;j++) {
                auto inst=c.take(h);
                if (!inst || inst[1]!=j || inst[2]) return false;
            }
            continue;
        }
        if (h==0x7b000005) {
            if (auto idx=c.take(0x780a0003)) {
                indexWidth=idx[1]==0x102 ? 2:idx[1]==0x202 ? 4:0;
                indexBytes=idx[4];
                auto va=address(idx+2);
                if (!indexWidth || va<heap || va%indexWidth || !indexBytes ||
                    !resolve(va,indexBytes,false,Data)) return false;
            }
        }
        auto p=c.take(h);
        if (!p) return false;
        switch (h) {
        case 0x61010014:
            for (unsigned k=1;k<n;k++)
                if (p[k]!=ref[k] && !(k==13 && p[k]==0x3001)) return false;
            break;
        case 0x78580001:
            if ((p[1]&~1u)!=ref[1] || p[2]!=ref[2]) return false;
            break;
        case 0x791c0007:
            if (__builtin_memcmp(p,ref,28) || (p[7] && p[7]!=ref[7]) || p[8]!=ref[8]) return false;
            ms=p[7]!=0;
            break;
        case 0x780d0000: if (p[1]!=(ms ? 4u:0u)) return false; break;
        case 0x78180000: if (p[1]!=(ms ? 15u:1u)) return false; break;
        case 0x78050008:
            depth=p[1]==0x310003ff;
            if (depth) {
                if (address(p+2)!=0x1000000 || !resolve(address(p+2),262144,true,Data) ||
                    p[4]!=0x1fe01fe || p[5]!=2 || p[6]!=0xc4000010 || p[7]!=64 || p[8] || p[9]) return false;
            } else if (__builtin_memcmp(p,ref,n*4)) return false;
            break;
        case 0x78060006:
            if (p[1]!=(depth ? 0xe0000000u:0u) || __builtin_memcmp(p+2,ref+2,24)) return false;
            break;
        case 0x784e0002:
            if (p[1]!=(depth ? 0x343u:0u) || p[2]!=(depth ? 0xff000000u:0u) || p[3]) return false;
            break;
        case 0x784b0000:
            topology=p[1];
            if (topology!=4 && topology!=5) return false;
            break;
        case 0x784a0000: if (p[1] && p[1]!=0xc000 && p[1]!=0x6000c000) return false; break;
        case 0x78100007:
            if (!kernel(address(p+1),0) || p[3] || p[4] || p[5] ||
                (p[6]&~0x7f00u)!=0x200000 || p[7]!=ref[7] || p[8]) return false;
            break;
        // The encoder emits disabled GS/HS/DS only. The default comparison
        // rejects every nonzero kernel pointer and every enable bit.
        case 0x78500003:
            if ((p[1]&~0x1002u)!=ref[1] || bool(p[1]&4096)!=ms || __builtin_memcmp(p+2,ref+2,12)) return false;
            break;
        case 0x781f0004:
            if ((p[1]&~0x400000u)!=ref[1] || p[2] || p[3] || p[4]>65535 || p[5]) return false;
            break;
        case 0x78140000: if ((p[1]&~0x400800u)!=ref[1]) return false; break;
        case 0x7820000a:
            if (!kernel(address(p+1),4096) || p[4] || p[5] || (p[3]&~0x481c0000u) ||
                (p[6]&~7u)!=0x1f800000 || !(p[6]&7) || (p[7]&~0xff3f3fu)) return false;
            for (unsigned k=8;k<=10;k+=2)
                if (address(p+k) && !kernel(address(p+k),4096)) return false;
            if (bool(p[6]&4)!=bool(address(p+8)) || bool(p[6]&1)!=bool(address(p+10))) return false;
            break;
        case 0x784f0000: if ((p[1]&~0x1800100u)!=0x80000000) return false; break;
        case 0x784d0000: if (p[1]!=0x6398e600 && p[1]!=0x4398e600 && p[1]!=0x41886200) return false; break;
        case 0x7b000005:
            if (p[1]!=(topology|(indexWidth ? 256u:0u)) || p[2]<3 || p[2]>maxVertices ||
                (indexWidth && indexBytes!=indexWidth*p[2]) || p[3] || !p[4] || p[5] || p[6]) return false;
            break;
        case 0x7a000004:
            if (p[1]!=(ref[1]|unsigned(depth)) || __builtin_memcmp(p+2,ref+2,16)) return false;
            break;
        default: if (__builtin_memcmp(p,ref,n*4)) return false;
        }
    }
    return !c.left;
}

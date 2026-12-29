// SPDX-License-Identifier: MIT
#include "PPGTT.hpp"
#include "Cache.h"
#ifdef KERNEL
#include <IOKit/IOLib.h>
#endif
namespace xe {
bool PPGTT::valid(uint64_t address,unsigned bytes) {
    return (bytes==page || bytes==large) && !(address&(bytes-1)) && address<=limit-bytes;
}
PPGTT::PPGTT(uint64_t pa,PageSource pages) : source(pages),base(pa) {
    static_assert(__builtin_offsetof(PPGTT,rootPage)==0 && __builtin_offsetof(PPGTT,commands)==page);
    if (!valid(pa,page) || pa>limit-2*page || bool(source.allocate)!=bool(source.drop)) return;
    top.page={rootPage.slot,pa,nullptr};
    next=pa+2*page;
    xeFlushLines(rootPage.slot,page);
    used=1;
}
PPGTT::~PPGTT() { release(&top); }
PPGTT::Node *PPGTT::create(bool branch) {
    auto node=new Node;
    if (!node) return nullptr;
    if (branch) {
        node->children=new Node *[512];
        if (!node->children) { delete node; return nullptr; }
        __builtin_memset(node->children,0,512*sizeof(Node *));
    }
    TablePage p{};
    if (source.allocate) p=source.allocate(source.ctx);
#ifndef KERNEL
    else if (next<limit) { p={new uint64_t[512],next,nullptr}; next+=page; }
#endif
    if (!p.cpu || !p.pa || !valid(p.pa,page)) {
        if (source.drop && (p.cpu || p.ref)) source.drop(source.ctx,p);
        delete[] node->children;
        delete node;
        return nullptr;
    }
    node->page=p;
    __builtin_memset(p.cpu,0,page);
    xeFlushLines(p.cpu,page);
    ++used;
    return node;
}
void PPGTT::release(Node *node) {
    if (node->children) {
        for (unsigned i=0;i<512;++i) if (node->children[i]) release(node->children[i]);
        delete[] node->children;
    }
    if (node==&top) return;
    if (source.drop) source.drop(source.ctx,node->page);
#ifndef KERNEL
    else delete[] node->page.cpu;
#endif
    delete node;
    --used;
}
uint64_t PPGTT::entry(uint64_t va,unsigned level) const {
    if (!used || va>=limit || level>3) return 0;
    auto node=&top;
    for (unsigned l=3;l>level;--l) {
        if (!node->children || !(node=node->children[index(va,l)])) return 0;
    }
    return node->page.cpu[index(va,level)];
}
void PPGTT::prune(Node **path,unsigned l,uint64_t va) {
    for (;l<3 && !path[l]->count;++l) {
        auto parent=path[l+1];
        auto i=index(va,l+1);
        parent->children[i]=nullptr;
        --parent->count;
        parent->page.cpu[i]=0;
        xeFlushLines(parent->page.cpu+i,8);
        xeFlushFence();
        release(path[l]);
    }
}
bool PPGTT::map(uint64_t va,uint64_t pa,unsigned bytes) {
    if (!used || !valid(va,bytes) || !valid(pa,bytes)) return false;
    if (!top.children) {
        top.children=new Node *[512];
        if (!top.children) return false;
        __builtin_memset(top.children,0,512*sizeof(Node *));
    }
    Node *path[4]={nullptr,nullptr,nullptr,&top};
    for (unsigned l=3;l;--l) {
        auto node=path[l];
        auto i=index(va,l);
        auto &child=node->children[i];
        if (!child) {
            child=create(l>1);
            if (!child) { prune(path,l,va); return false; }
            ++node->count;
            node->page.cpu[i]=child->page.pa|flags;
            xeFlushLines(node->page.cpu+i,8);
        }
        path[l-1]=child;
    }
    auto leaves=path[0]->page.cpu+index(va,0);
    for (unsigned i=0;i<bytes/page;++i) if (leaves[i]) return false;
    for (unsigned i=0;i<bytes/page;++i) leaves[i]=(pa+i*page)|flags|(bytes==large ? ps64:0);
    path[0]->count+=bytes/page;
    xeFlushLines(leaves,bytes/page*8);
    return true;
}
void PPGTT::publish() { xeFlushFence(); }
bool PPGTT::stage(const uint32_t *words,unsigned count) {
    if (staged || !count || count>page/4 || !map(batchVA,base+page,page)) return false;
    protectProgram(batchVA,page);
    __builtin_memset(&commands,0,page);
    __builtin_memcpy(&commands,words,count*4);
    xeFlushLines(&commands,page);
    staged=true;
    return true;
}
void PPGTT::unstage() { if (staged && unmap(batchVA,page)) staged=false; }
void PPGTT::protectProgram(uint64_t va,unsigned bytes) {
    for (unsigned i=0;i<bytes;i+=page) {
        auto node=&top;
        for (unsigned l=3;l;--l) node=node->children[index(va+i,l)];
        auto p=node->page.cpu+index(va+i,0);
        *p&=~2ull;
        xeFlushLines(p,8);
    }
}
bool PPGTT::unmap(uint64_t va,unsigned bytes) {
    if (!used || !valid(va,bytes) || !top.children) return false;
    Node *path[4]={nullptr,nullptr,nullptr,&top};
    for (unsigned l=3;l;--l) if (!(path[l-1]=path[l]->children[index(va,l)])) return false;
    auto leaves=path[0]->page.cpu+index(va,0);
    for (unsigned i=0;i<bytes/page;++i)
        if (!leaves[i] || bool(leaves[i]&ps64)!=(bytes==large)) return false;
    __builtin_memset(leaves,0,bytes/page*8);
    path[0]->count-=bytes/page;
    xeFlushLines(leaves,bytes/page*8);
    prune(path,0,va);
    xeFlushFence();
    return true;
}
}

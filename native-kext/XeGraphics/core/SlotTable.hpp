// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IOLib.h>
#endif
namespace xe {
// Stable addresses: DMA callbacks borrow a slot until the last unpin.
template<class T> class SlotTable {
    static constexpr unsigned width=32;
    struct Block { T items[width]{}; Block *next=nullptr; };
    Block *head=nullptr;
    unsigned size=0;
public:
    static constexpr unsigned limit=4096;
    SlotTable()=default;
    SlotTable(const SlotTable &)=delete;
    ~SlotTable() { clear(); }
    void clear() {
        while (head) { auto p=head; head=p->next; delete p; }
        size=0;
    }
    T *grow() {
        if (size>=limit) return nullptr;
        auto p=new Block;
        if (!p) return nullptr;
        p->next=head;
        head=p;
        size+=width;
        return p->items;
    }
    template<class U> struct Iterator {
        Block *p;
        unsigned i;
        U &operator*() const { return p->items[i]; }
        bool operator!=(Iterator rhs) const { return p!=rhs.p || i!=rhs.i; }
        void operator++() { if (++i==width) { p=p->next; i=0; } }
    };
    Iterator<T> begin() { return {head,0}; }
    Iterator<T> end() { return {nullptr,0}; }
    Iterator<const T> begin() const { return {head,0}; }
    Iterator<const T> end() const { return {nullptr,0}; }
};
}

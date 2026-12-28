// SPDX-License-Identifier: MIT
#include "GuCPhysCT.hpp"
#include "../core/Contexts.hpp"
namespace xe {

static uint32_t load(const uint32_t &p) { return __atomic_load_n(&p, __ATOMIC_ACQUIRE); }
static void publish(uint32_t &p, uint32_t value) {
    __atomic_store_n(&p, value, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
bool GuCPhysCT::request(uint32_t action, uint32_t arg, uint32_t value) {
    io.write(flag, action);
    io.write(flag+4, arg);
    if (action == 0x508) {
        io.write(flag+8, value);
        io.write(flag+12, 0);
    }
    (void)io.read(flag+12);
    io.write(notify, 0);
    if (!io.poll(flag, 1u<<31, 1u<<31, 50000)) return false;
    auto reply = io.read(flag);
    if ((reply >> 28) == 0xb) {
        if (!io.poll(flag, 0x60000000, 0x60000000, 2000000)) return false;
        reply = io.read(flag);
    }
    return reply != ~0u && reply >> 28 == 15 && (action != 0x508 || (reply & 0xfffffff) == 1);
}
bool GuCPhysCT::enable(XeMMIO mmio, CTMemory *buffer, uint32_t addr, bool media) {
    if (mem || !buffer || (uintptr_t(buffer)&4095) || !addr || (addr&4095) ||
        uint64_t(addr)+sizeof(CTMemory) > (1ull<<32)) return false;
    io = mmio;
    notify=media?0x190304:0x1901f0;
    flag=media?0x190310:0x190240;
    __builtin_memset(buffer, 0, sizeof(*buffer));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t config[][2] = {{0x09030002,addr}, {0x09020002,addr+4096},
        {0x09040001,4096}, {0x09060002,addr+2048}, {0x09050002,addr+8192}, {0x09070001,131072}};
    for (auto &k : config) if (!request(0x508, k[0], k[1])) return false;
    if (!request(0x4509, 1, 0)) return false;
    mem = buffer;
    sent = consumed = 0;
    return true;
}
CTB::Result GuCPhysCT::put(const uint32_t *msg, unsigned n, uint16_t fence) {
    if (!mem) return CTB::broken;
    if (!msg || !n || n > 255) return CTB::invalid;
    auto &tx = mem->tx;
    auto head = load(tx.head);
    if (head >= 1024 || load(tx.status) || load(tx.tail) != sent) return CTB::broken;
    unsigned pad = sent+n+1 > 1024 ? 1024-sent : 0;
    if (pad+n+1 > ((head+1023-sent)&1023)) return CTB::full;
    while (pad--) mem->h2g[sent++] = 0;
    sent &= 1023;
    mem->h2g[sent++] = (uint32_t(fence)<<16) | n;
    for (unsigned i = 0; i < n; ++i) mem->h2g[sent++] = msg[i];
    sent &= 1023;
    publish(tx.tail, sent);
    io.write(notify, 0);
    return CTB::ok;
}
CTB::Result GuCPhysCT::get(uint32_t *msg, unsigned capacity, unsigned &n, uint16_t &fence, bool lateOnly) {
    if (!mem) return CTB::broken;
    auto &rx = mem->rx;
    auto tail = load(rx.tail);
    if (tail >= 32768 || load(rx.status) || load(rx.head) != consumed) return CTB::broken;
    if (tail == consumed) return CTB::empty;
    auto header = mem->g2h[consumed];
    unsigned len = header & 255;
    if (!len || (header & 0xff00) || len+1 > ((tail+32768-consumed)&32767)) return CTB::broken;
    if (!msg || len > capacity) return CTB::invalid;
    for (unsigned i = 0; i < len; ++i) msg[i] = mem->g2h[(consumed+i+1)&32767];
    // Never consume an unexpected firmware event or steal a sync reply.
    if (lateOnly && (!clients || (!clients->late(msg,len) && !clients->fault(msg,len)))) return CTB::invalid;
    n = len;
    fence = header >> 16;
    consumed = (consumed+len+1)&32767;
    publish(rx.head, consumed);
    return CTB::ok;
}

// The device gate serializes these requests after both context-enable ACKs.
// A mismatched reply fails the domain. Never count an event as a reply.
bool GuCPhysCT::command(const uint32_t *msg,unsigned n) {
    if (!++sequence) ++sequence;
    if (put(msg,n,sequence)!=CTB::ok) return false;
    WaitBudget wait{100000};
    for (unsigned i=0;i<10000;++i) {
        uint32_t reply[4]{};
        unsigned count=0;
        uint16_t fence=0;
        auto r=get(reply,4,count,fence);
        if (r==CTB::ok && clients && (clients->late(reply,count) || clients->fault(reply,count))) continue;
        if (r!=CTB::empty)
            return r==CTB::ok && fence==sequence && count && reply[0]>>28==15;
        if (!wait.next(io,10)) break;
    }
    return false;
}
bool GuCPhysCT::drainLate() {
    // At most one mode and one deregistration ACK per quarantined slot.
    for (unsigned i=0;i<2*Contexts::capacity;++i) {
        uint32_t msg[3];
        unsigned n;
        uint16_t fence;
        auto result=get(msg,3,n,fence,true);
        if (result==CTB::empty) return true;
        if (result!=CTB::ok) return false;
    }
    return drained();
}
bool GuCPhysCT::drained() const {
    return mem && !load(mem->rx.status) && load(mem->rx.head)==consumed && load(mem->rx.tail)==consumed;
}
}

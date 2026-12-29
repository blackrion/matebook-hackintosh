// SPDX-License-Identifier: MIT
#pragma once
#include "../XeGraphics/hw/Owner.hpp"
#include "Sim.hpp"
#include <cassert>
#include <cstdlib>

struct Memory {
    Sim &sim;
    unsigned fail = 0, live = 0;
    uint64_t nextTable=0x100000000ull;
    bool mapped = false, pinned = false, ctPinned = false;
    xe::Allocator allocator() {
        return {this, [](void *ctx, xe::XeMMIO &io) {
            auto &m = *static_cast<Memory *>(ctx);
            io = m.sim.io();
            m.mapped = m.fail != 1; return m.mapped;
        }, [](void *ctx) {
            auto &m = *static_cast<Memory *>(ctx);
            assert(m.mapped && !m.live && !m.pinned);
            m.mapped = false;
        }, [](void *ctx, unsigned size, xe::CacheMode cache) -> xe::Block {
            assert(cache==xe::CacheMode::Default);
            auto &m = *static_cast<Memory *>(ctx);
            unsigned fault = m.live == 2 ? 11 : 2+4*m.live;
            if (m.fail == fault) return {};
            void *p = nullptr;
            assert(!posix_memalign(&p, 4096, size));
            ++m.live;
            if (m.pinned && size==4096) {
                m.nextTable+=8192;
                return {p,p,m.nextTable,size};
            }
            return {p, m.fail == fault+1 ? nullptr : p,
                    m.fail == fault+2 ? 1u : m.live*0x100000, size-(m.fail == fault+3)};
        }, [](void *ctx, xe::Block b) {
            auto &m = *static_cast<Memory *>(ctx);
            assert(m.live && (!m.pinned || (b.pa>=0x100000000ull && b.length==4096)));
            free(b.ref);
            --m.live;
        }, [](void *ctx, xe::Block b, uint32_t addr) {
            auto &m = *static_cast<Memory *>(ctx);
            if (m.live == 3) {
                assert(m.pinned && b.pa == 0x300000 && addr == 0xa00000);
                m.ctPinned = m.fail != 15;
                return m.ctPinned;
            }
            assert(m.live == 2 && b.pa == 0x100000 && addr == 0x800000);
            m.pinned = m.fail != 10; return m.pinned;
        }, [](void *ctx, xe::Block, uint32_t addr) {
            auto &m = *static_cast<Memory *>(ctx);
            assert(m.pinned);
            if (addr == 0xa00000) { assert(m.ctPinned); m.ctPinned = false; return; }
            assert(!m.ctPinned);
            m.pinned = false;
        }};
    }
    void clean() const { assert(!mapped && !pinned && !ctPinned && !live); }
};

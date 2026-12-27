// SPDX-License-Identifier: MIT
#pragma once
#include "Clients.hpp"

namespace xe {
// Offline model. The caller has already resolved an authorized IOSurface.
// Each connection imports one surface. A close revokes all three endpoints,
// but only retirement (or confirmed DMA stop) releases outstanding work.
template<class Mutex> class SurfaceSessions {
    struct Guard {
        Mutex &mutex;
        explicit Guard(Mutex &m) : mutex(m) { mutex.lock(); }
        ~Guard() { mutex.unlock(); }
    };
    struct Surface {
        uint32_t id;
        unsigned owners, readers;
        bool writer;
    } surfaces[8]{};
    struct Client {
        Session session;
        Surface *surface = nullptr;
        uint64_t token = 0, handle = 0, fence = 0;
        bool closed = false, write = false;
    } clients[8];
    Mutex mutex;
    uint64_t next = 1;
    Client *find(uint64_t token) {
        for (auto &c : clients) if (token && c.token == token) return &c;
        return nullptr;
    }
    static void reap(Client &c) {
        if (!c.closed || c.fence) return;
        c.session.close();
        if (!c.surface->owners && !c.surface->readers && !c.surface->writer) *c.surface = {};
        c.surface = nullptr;
        c.token = 0;
    }
public:
    uint64_t importSurface(uint32_t id) {
        Guard guard(mutex);
        if (!id || !next) return 0;
        Surface *s = nullptr;
        for (auto &entry : surfaces) {
            if (entry.id == id) { s = &entry; break; }
            if (!entry.id) s = &entry;
        }
        if (!s) return 0;
        for (auto &c : clients) if (!c.token && c.session.renew()) {
            if (!c.session.open(5) || !c.session.open(6) || !c.session.open(8) ||
                !c.session.externalMethod(6, 0, 0, c.handle)) {
                c.session.close();
                return 0;
            }
            s->id = id;
            ++s->owners;
            c.surface = s;
            c.closed = false;
            return c.token = next++;
        }
        return 0;
    }
    uint64_t submit(uint64_t token, bool write) {
        Guard guard(mutex);
        Client *c = find(token);
        if (!c || c->closed || c->fence) return 0;
        Surface &s = *c->surface;
        if (s.writer || (write && s.readers) ||
            !c->session.externalMethod(8, 1, c->handle, c->fence)) return 0;
        c->write = write;
        if (write) s.writer = true;
        else ++s.readers;
        return c->fence;
    }
    bool retire(uint64_t token, uint64_t fence) {
        Guard guard(mutex);
        Client *c = find(token);
        if (!c || !fence || fence != c->fence || !c->session.complete(fence)) return false;
        if (c->write) c->surface->writer = false;
        else --c->surface->readers;
        c->fence = 0;
        reap(*c);
        return true;
    }
    bool close(uint64_t token, unsigned type) {
        Guard guard(mutex);
        Client *c = find(token);
        if (!c || c->closed || (type != 5 && type != 6 && type != 8)) return false;
        uint64_t unused;
        if (!c->session.externalMethod(6, 1, c->handle, unused)) return false;
        c->closed = true;
        --c->surface->owners;
        reap(*c);
        return true;
    }
    unsigned refs(uint32_t id) {
        Guard guard(mutex);
        for (auto &s : surfaces) if (s.id == id) return s.owners + s.readers + s.writer;
        return 0;
    }
};
}

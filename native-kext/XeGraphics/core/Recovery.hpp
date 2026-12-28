// SPDX-License-Identifier: MIT
#pragma once
#include "Counters.hpp"
#include "GuCTransport.hpp"

namespace xe {
// Caller serializes transitions on the device command gate.
// Tickets survive replay, GuC completions must match the new context epoch.
class Recovery {
public:
    enum Engine { RCS0, CCS0, BCS0, Engines };
    enum Phase { Ready, Quiescing, Resetting, Rebinding };
    struct Ticket { uint64_t fence, epoch; };
private:
    struct Client { uint64_t id; bool banned; } clients[32]{};
    struct Queue {
        Phase phase = Ready;
        uint64_t epoch = 1;
        struct Job { uint64_t client, fence; } jobs[32]{};
        unsigned count = 0;
    } queues[Engines];
    uint64_t nextClient = 1, nextFence = 1;
    Counters &bank;
    Client *lookup(uint64_t id) {
        for (auto &c : clients) if (id && c.id == id) return &c;
        return nullptr;
    }
public:
    explicit Recovery(Counters &c = graphicsCounters) : bank(c) {}
    uint64_t open() {
        for (auto &c : clients) if (!c.id && nextClient) return c.id = nextClient++;
        return 0;
    }
    bool close(uint64_t id) {
        auto c = lookup(id);
        if (!c) return false;
        for (auto &q : queues)
            for (unsigned i=0; i<q.count; ++i) if (q.jobs[i].client==id) return false;
        *c = {};
        return true;
    }
    uint64_t submit(Engine e, uint64_t id) {
        auto c = lookup(id);
        if (e>=Engines || !c || c->banned || !nextFence) return 0;
        auto &q = queues[e];
        if (q.count==32) return 0;
        q.jobs[q.count++] = {id,nextFence};
        return nextFence++;
    }
    // Single-flight hardware queue. Tokens also survive sleep/rebind and
    // may have gaps following a failed stage or a different submission path.
    bool track(Engine e, uint64_t id, uint64_t token) {
        if (e>=Engines || queues[e].count || !token || token<nextFence || token==UINT64_MAX)
            return false;
        nextFence=token;
        return submit(e,id)==token;
    }
    Ticket head(Engine e) const {
        if (e>=Engines) return {};
        const auto &q = queues[e];
        return q.phase==Ready && q.count ? Ticket{q.jobs[0].fence,q.epoch} : Ticket{};
    }
    bool retire(Engine e, Ticket t, bool fault=false) {
        auto active = head(e);
        if (!active.fence || active.fence!=t.fence || active.epoch!=t.epoch) return false;
        auto &q = queues[e];
        if (!fault) {
            --q.count;
            for (unsigned i=0; i<q.count; ++i) q.jobs[i]=q.jobs[i+1];
            return true;
        }
        auto c = lookup(q.jobs[0].client);
        c->banned = true;
        bank.add(Counters::hang);
        bank.add(Counters::banned_clients);
        // Quiesce any engine running this client. Never free an active DMA
        // reference until the stop acknowledgement has arrived.
        for (auto &r : queues) {
            if (r.count && r.jobs[0].client==c->id && r.phase==Ready) r.phase=Quiescing;
            unsigned kept=0;
            for (unsigned i=0; i<r.count; ++i)
                if (r.jobs[i].client!=c->id || (!i && r.phase==Quiescing))
                    r.jobs[kept++]=r.jobs[i];
            r.count=kept;
        }
        return true;
    }
    // Only a scheduled job timeout identifies a guilty client. A context
    // enable timeout is a transport failure and must not ban the queue head.
    bool timeout(Engine e, GuCTransport &guc, uint64_t now) {
        auto t=head(e);
        if (!t.fence || guc.runningToken()!=t.fence || !guc.expire(now)) return false;
        return retire(e,t,true);
    }
    bool acknowledge(Engine e, Phase phase, bool success) {
        if (e>=Engines || !success || phase==Ready || queues[e].phase!=phase) return false;
        auto &q = queues[e];
        if (phase==Quiescing) {
            --q.count;
            for (unsigned i=0; i<q.count; ++i) q.jobs[i]=q.jobs[i+1];
            q.phase=Resetting;
        } else if (phase==Resetting) {
            if (q.epoch==UINT64_MAX) return false;
            ++q.epoch;
            bank.add(Counters::reset);
            q.phase=Rebinding;
        } else q.phase=Ready;
        return true;
    }
};
}

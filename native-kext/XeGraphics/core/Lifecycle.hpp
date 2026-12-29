// SPDX-License-Identifier: MIT
#pragma once
#include "Clients.hpp"
#include "Contexts.hpp"
#include "Recovery.hpp"
#include "Scheduler.hpp"
#include "../hw/PowerMgmt.hpp"
#include "PPGTT.hpp"
#include "../hw/GuCPhysCT.hpp"
#include "../hw/Hardware.hpp"

namespace xe {
// Serialized by the caller. GGTT addresses must already be pinned by the
// device owner, with WOPCM/ADS and reset complete. No user-supplied PAs.
struct Boot {
    const uint8_t *css;
    uint32_t bytes, firmwareGGTT, lrcGGTT;
    uint32_t ctGGTT = 0;
    CTMemory *ct = nullptr;
    void (*quiesce)(void *) = nullptr;
    void *context = nullptr;
    uint32_t computeGGTT = 0;
    bool (*prepare)(void *, uint64_t root) = nullptr;
    bool (*safeToFree)(void *) = nullptr;
    GuCPhysCT **primary=nullptr;
    uint32_t copyGGTT=0;
    Contexts *clients=nullptr;
};
// Supplied by the trusted PCI owner. Pages and CT callbacks live until
// the boot lease is dropped. Media GuC is outside the GT0 CT namespace.
struct PowerLease {
    struct Domain {
        PowerIO io;
        volatile uint32_t *page;
        uint32_t ggtt, floor, ceiling, boost;
    } gt[2];
    bool (*restoreMedia)(void *);
    unsigned onOrdinal;
};
struct GraphicsDiag;
class Graphics {
    Recovery recovery;
    uint64_t client;
    Recovery::Role role;
    PowerLease lease{};
    PowerMgmt power[2];
    bool online = false, sleeping = false, boosted = false, bootWake = false;
    bool beginJob();
    bool endJob();
    bool park();
    XeMMIO io;
    Forcewake wake;
    GuCPhysCT physical;
    void (*quiesce)(void *) = nullptr;
    void *context = nullptr;
    bool (*safe)(void *) = nullptr;
    bool awake = false;
    uint64_t nextToken = 1;
    unsigned jobs=0;
    friend class AddressSpace;
public:
    Contexts *clients=nullptr;
    GuCTransport guc, compute, copy;
    explicit Graphics(XeMMIO m,Recovery::Role r=Recovery::Application)
        : client(recovery.open(r)), role(r), io(m), wake(m) {}
    // Standalone bootstrap transport. Family2 uses dedicated address spaces.
    bool connect(Recovery::Role r) {
        if (!ready() || !recovery.close(client)) return false;
        role=r;
        client=recovery.open(r);
        return client!=0;
    }
    Recovery::Stats recoveryStats() const { return recovery.stats; }
    bool attachPower(const PowerLease &);
    bool awaitPrimary();
    bool primaryIRQ() {
        if (guc.state()==GuCTransport::enabling) return guc.receive();
        return !clients || physical.drainLate();
    }
    bool activate();
    // IRQ retirement shares our gate. Consume only verified stamps while draining.
    template<class Retire,class Wait> bool drain(Retire retire,Wait wait) {
        for (unsigned i=0;clients && clients->busy();++i) {
            retire();
            if (!clients->busy()) break;
            if (i==50) return false;
            wait(1);
        }
        return true;
    }
    bool sleep();
    bool resume(const Boot &, uint64_t root);
    bool suspended() const { return sleeping; }
    bool active() const { return awake; }
    bool start(const Boot &, GraphicsDiag *diag=nullptr);
    bool stop();
    bool ready() const { return awake && (!lease.onOrdinal || online) && guc.state() == GuCTransport::ready; }
};

// One pending buffer per independent address space.
// Physical backing and completion events belong to the device adapter.
struct SubmissionPage {
    uint32_t id;
    const void *data;
    unsigned bytes;
};
// Stage a validated timestamp and stamp token into the pinned LRC. The
// owner must install the root and invalidate stale translations first.
using Stage = uint64_t (*)(void *, uint64_t root, uint64_t token);
class AddressSpace {
    friend class KernelScanout;
    PPGTT pt;
    Session session;
    Scheduler scheduler{admission};
    struct Mapping { uint64_t va, handle; uint32_t size; profile::Program program; } mappings[32]{};
    uint64_t pending = 0, token = 0;
    Mapping *find(uint64_t id) {
        for (auto &m:mappings) if (m.handle==id) return &m;
        return nullptr;
    }
    bool notification = false;
    unsigned shmem = 0;
    bool publish(Graphics &,uint32_t,void *,Stage,const Batch *);
    bool schedule(Graphics &,uint32_t,uint64_t);
    bool unbind(Mapping &);
    bool overlaps(uint64_t,unsigned,bool) const;
    bool mapPages(uint64_t,uint32_t,void *,uint64_t (*)(void *,unsigned),uint32_t &,profile::Program);
public:
    void *ownerTask=nullptr; // retained by the Family2 shared client
    int lane=-1;
    bool display=false, dedicated=false;
    uint64_t watchdogNS=0;
    uint32_t familyStamp=0; // next Family2 stamp, only while publishing
    uint64_t inFlight() const { return pending ? token:0; }
    explicit AddressSpace(uint64_t root,bool isolated=false) : pt(root),dedicated(isolated) {}
    // Mixed access control makes AddressSpace non-standard-layout in C++17.
    bool dmaLayout() const { return static_cast<const void *>(&pt)==this && pt.root(); }
    bool open(unsigned type) { return pt.tables() && session.open(type); }
    bool bind(uint64_t address, uint64_t backing, uint32_t bytes, uint32_t &id);
    bool importPages(uint64_t address, uint32_t bytes, void *, uint64_t (*)(void *, unsigned), uint32_t &);
    // Provider-only. The caller owns a private validated image without any
    // writable aliases until unmap. Never infer trust from a submission list.
    bool importProgram(profile::Program,void *,uint64_t (*)(void *,unsigned),uint32_t &);
    bool importState(uint64_t,void *,uint64_t (*)(void *,unsigned),uint32_t &);
    bool remove(uint32_t id);
    bool createShmem(uint32_t bytes);
    bool notify();
    bool destroyShmem();
    bool submitPages(Graphics &, const void *, unsigned, SubmissionPage commands,
                     SubmissionPage segments, uint64_t deadline, void *ctx=nullptr, Stage stage=nullptr);
    bool submit(Graphics &, const void *, unsigned, uint64_t deadline);
    struct Resident { uint32_t id; const void *descriptor; unsigned proof=0; };
    bool dispatchBatch(Graphics &,const Resident *,unsigned,const void *,uintptr_t,void *,Stage);
    bool dispatch(Graphics &,uint32_t,const void *,uintptr_t,void *,Stage);
    bool timeout(Graphics &,uint64_t token);
    bool restart(Graphics &,const Boot &);
    bool submitPrepared(Graphics &, uint32_t id, void *, Stage);
    bool complete(Graphics &, uint64_t fence);
    bool close(Graphics &);
    bool renew() { return !pending && pt.tables()==1 && session.renew(); }
    uint64_t root() const { return pt.root(); }
    unsigned tables() const { return pt.tables(); }
    uint64_t entry(uint64_t address) const { return pt.entry(address); }
};
}

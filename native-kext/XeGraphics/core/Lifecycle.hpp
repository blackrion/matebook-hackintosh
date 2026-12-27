// SPDX-License-Identifier: MIT
#pragma once
#include "Clients.hpp"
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
};
class Graphics {
    XeMMIO io;
    Forcewake wake;
    GuCPhysCT physical;
    void (*quiesce)(void *) = nullptr;
    void *context = nullptr;
    bool (*safe)(void *) = nullptr;
    bool awake = false;
    uint64_t nextToken = 1;
    friend class AddressSpace;
public:
    GuCTransport guc, compute;
    explicit Graphics(XeMMIO m) : io(m), wake(m) {}
    bool start(const Boot &);
    bool stop();
    bool ready() const { return awake && guc.state() == GuCTransport::ready; }
};

// One shared owner, one registered context, one pending buffer.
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
    PPGTT pt;
    Session session;
    uint64_t va = 0, handle = 0, pending = 0, token = 0;
    uint32_t size = 0;
    bool notification = false;
    unsigned shmem = 0;
    bool unbind();
public:
    explicit AddressSpace(uint64_t root) : pt(root) {}
    bool open(unsigned type) { return pt.tables() && session.open(type); }
    bool bind(uint64_t address, uint64_t backing, uint32_t bytes, uint32_t &id);
    bool importPages(uint64_t address, uint32_t bytes, void *, uint64_t (*)(void *, unsigned), uint32_t &);
    bool remove(uint32_t id);
    bool createShmem(uint32_t bytes);
    bool notify();
    bool destroyShmem();
    bool submitPages(Graphics &, const void *, unsigned, SubmissionPage commands,
                     SubmissionPage segments, uint64_t deadline);
    bool submit(Graphics &, const void *, unsigned, uint64_t deadline);
    bool submitPrepared(Graphics &, uint32_t id, void *, Stage);
    bool complete(Graphics &, uint64_t fence);
    bool close(Graphics &);
    unsigned tables() const { return pt.tables(); }
    uint64_t entry(uint64_t address) const { return pt.entry(address); }
};
}

// SPDX-License-Identifier: MIT
#include "Lifecycle.hpp"
#include "../hw/Diag.hpp"
#include "Counters.hpp"
#include "Sealed.hpp"
#include "Scheduler.hpp"

namespace xe {
bool Graphics::attachPower(const PowerLease &p) {
    if (awake || lease.onOrdinal || !p.onOrdinal || !p.restoreMedia ||
        p.gt[0].page == p.gt[1].page) return false;
    for (auto &g : p.gt)
        if (!g.page || (uintptr_t(g.page)&4095) || !g.ggtt || (g.ggtt&4095) ||
            !g.io.forcewake || !g.io.ct || !g.io.mmioSend || !g.io.read || !g.io.sync ||
            !g.io.delayUs || !g.io.gateIdle || !g.floor || g.floor>g.boost || g.boost>g.ceiling) return false;
    lease = p;
    return true;
}

// No MSI dependency while matching or restoring. Consume the actual
// MODE_DONE from the shared CT before entering the Family2 accelerator lock.
bool Graphics::awaitPrimary() {
    WaitBudget wait{1000000};
    while (guc.state()==GuCTransport::enabling) {
        if (guc.receive()) break;
        if (guc.state()!=GuCTransport::enabling || !wait.next(io,10)) {
            guc.expire(1000000);
            return false;
        }
    }
    return guc.state()==GuCTransport::ready;
}

bool Graphics::activate() {
    if (ready()) return true;
    if (!awake || !bootWake || !lease.onOrdinal || guc.state()!=GuCTransport::ready) return false;
    bootWake = false;
    if (!wake.release(0) || !lease.restoreMedia(lease.gt[1].io.ctx)) return false;
    for (unsigned i=0;i<2;i++) {
        auto &g=lease.gt[i];
        if (!power[i].start(g.io,i,g.page,g.ggtt,g.floor,g.ceiling,g.boost)) return false;
    }
    if (clients && !clients->resume(physical)) return false;
    sleeping = false;
    online = true;
    return true;
}
bool Graphics::beginJob() {
    if (!lease.onOrdinal) return true;
    if (online && boosted) { ++jobs; return true; }
    if (!online || boosted || !power[0].submit(true)) { online=false; return false; }
    jobs=1;
    boosted=true;
    return true;
}
bool Graphics::endJob() {
    if (!boosted) return true;
    if (jobs && --jobs) return true;
    boosted=false;
    if (power[0].retire(true)) return true;
    online=false;
    return false;
}
bool Graphics::park() {
    online=false;
    jobs=0;
    bool ok=endJob();
    // Observe real residency before CLIENT_SOFT_RESET, never infer it from
    // idle queues. Bound both GT waits even if a residency counter freezes.
    for (unsigned i=2;i--;) {
        auto &m=power[i];
        auto &bus=lease.gt[i].io;
        if (m.state()==PowerMgmt::Cold || m.state()==PowerMgmt::Suspended) continue;
        while (m.state()==PowerMgmt::Idle) {
            bus.delayUs(bus.ctx,1000);
            if (!m.pollIdle()) break;
        }
        if (m.state()!=PowerMgmt::Resident || !m.suspend()) ok=false;
    }
    return ok;
}
bool Graphics::sleep() {
    if (sleeping) return true;
    if (!awake || !lease.onOrdinal || !online) return false;
    if (clients && clients->busy()) return false;
    sleeping=stop() && wake.released();
    return sleeping;
}
bool Graphics::resume(const Boot &b, uint64_t root) {
    if (!sleeping || awake || !root || !b.prepare || !b.prepare(b.context,root)) return false;
    if (start(b)) return true;
    if (b.quiesce) b.quiesce(b.context);
    return false;
}

bool Graphics::start(const Boot &b, GraphicsDiag *diag) {
    Firmware fw;
    if (awake || !b.lrcGGTT || (b.lrcGGTT & 4095) ||
        !parseFirmware(b.css, b.bytes, false, fw) || fw.version != 0x463500 ||
        !wake.acquire(0)) return false;
    awake = bootWake = true;
    clients=b.clients;
    safe = b.safeToFree;
    quiesce = b.quiesce;
    context = b.context;
    if (b.primary) *b.primary=&physical;
    if (b.ct) guc.attach(physical);
    bool uploaded=uploadGuC(io,b.css,b.bytes,b.firmwareGGTT);
    if (diag) diag->gt[0].capture(io);
    if (uploaded &&
        (!b.ct || (quiesce && physical.enable(io, b.ct, b.ctGGTT))) &&
        (!b.computeGGTT || (b.ct && b.computeGGTT != b.lrcGGTT))) {
        // One physical CT. Consume each MODE_DONE before enabling the next context.
        auto enable=[&](GuCTransport &transport,uint16_t id,uint32_t address,unsigned engine) {
            transport.attach(physical);
            if (!transport.registerLRC(id,address,engine) || !transport.enable(1000000)) return false;
            WaitBudget wait{100000};
            while (transport.state()==GuCTransport::enabling) {
                if (transport.receive()) return true;
                if (!wait.next(io,10)) break;
            }
            return false;
        };
        if ((b.computeGGTT && !enable(compute,2,b.computeGGTT,4)) ||
            (b.copyGGTT && (!b.ct || b.copyGGTT==b.lrcGGTT || b.copyGGTT==b.computeGGTT ||
                            !enable(copy,3,b.copyGGTT,3)))) {
            stop();
            return false;
        }
        if (guc.registerLRC(1, b.lrcGGTT, 0) && guc.enable(1000000)) return true;
    }
    stop();
    return false;
}

bool Graphics::stop() {
    if (!awake) return !safe || safe(context);
    bool ok = !lease.onOrdinal || park();
    if (quiesce) quiesce(context);
    copy.reset();
    compute.reset();
    guc.reset();
    awake = false;
    if (bootWake && !wake.release(0)) ok=false;
    bootWake=false;
    return (!safe || safe(context)) && ok;
}

// A read-only PTE alone does not prevent writes through a second VA.
// Compare IOVAs in both registration orders, including unlisted mappings.
bool AddressSpace::overlaps(uint64_t base,unsigned bytes,bool sealing) const {
    for (auto &m:mappings) {
        if (!m.size || (!sealing && m.program==profile::Data)) continue;
        for (unsigned off=0;off<m.size;off+=PPGTT::page) {
            auto pa=pt.entry(m.va+off)&~4095ull;
            if (pa>=base && pa-base<bytes) return true;
        }
    }
    return false;
}

bool AddressSpace::bind(uint64_t address, uint64_t backing, uint32_t bytes, uint32_t &id) {
    id = 0;
    auto m=find(0);
    if (pending || !m || !address || !backing || !bytes || bytes % PPGTT::page ||
        address % PPGTT::large || backing % PPGTT::large ||
        bytes > maxBytes || address > PPGTT::limit-bytes ||
        backing > PPGTT::limit-bytes || overlaps(backing,bytes,false)) return false;
    auto &va=m->va;
    auto &size=m->size;
    auto &handle=m->handle;
    va = address;
    while (size < bytes) {
        unsigned chunk = bytes-size >= PPGTT::large ? PPGTT::large : PPGTT::page;
        if (!pt.map(va+size, backing+size, chunk)) {
            unbind(*m);
            return false;
        }
        size += chunk;
    }
    if (!session.externalMethod(6, 0, 0, handle)) {
        unbind(*m);
        return false;
    }
    id = uint32_t(handle);
    return true;
}

bool AddressSpace::importPages(uint64_t address, uint32_t bytes, void *d,
                               uint64_t (*page)(void *, unsigned), uint32_t &id) {
    return mapPages(address,bytes,d,page,id,profile::Data);
}

bool AddressSpace::mapPages(uint64_t address,uint32_t bytes,void *d,
                            uint64_t (*page)(void *,unsigned),uint32_t &id,profile::Program kind) {
    id = 0;
    auto m=find(0);
    if (pending || !m || !d || !page || !address || !bytes || bytes > maxBytes ||
        (address|bytes) % PPGTT::page || address > PPGTT::limit-bytes) return false;
    auto &va=m->va;
    auto &size=m->size;
    auto &handle=m->handle;
    va = address;
    while (size < bytes) {
        auto pa = page(d, size);
        if (!pa || overlaps(pa,PPGTT::page,kind!=profile::Data) || !pt.map(va+size,pa,PPGTT::page)) {
            unbind(*m);
            return false;
        }
        size += PPGTT::page;
    }
    if (!session.externalMethod(6, 0, 0, handle)) { unbind(*m); return false; }
    m->program=kind;
    if (kind!=profile::Data) pt.protectProgram(address,bytes);
    id = uint32_t(handle);
    return true;
}

bool AddressSpace::importProgram(profile::Program kind,void *image,
                                 uint64_t (*page)(void *,unsigned),uint32_t &id) {
    id=0;
    unsigned bytes=0;
    switch (kind) {
    case profile::Triangle: bytes=12288; break;
    case profile::VecAdd: bytes=4096; break;
    case profile::RenderISA: case profile::ComputeISA: bytes=8192; break;
    default: return false;
    }
    return mapPages(profile::code,bytes,image,page,id,kind);
}

bool AddressSpace::importState(uint64_t va,void *image,uint64_t (*page)(void *,unsigned),uint32_t &id) {
    id=0;
    return (va==0xfe3000 || va==0xfe5000) && mapPages(va,4096,image,page,id,profile::State);
}

bool AddressSpace::unbind(Mapping &m) {
    auto &va=m.va;
    auto &size=m.size;
    auto &handle=m.handle;
    while (size) {
        unsigned chunk = (pt.entry(va+size-PPGTT::page) & (1u<<8)) ? PPGTT::large : PPGTT::page;
        if (!pt.unmap(va+size-chunk, chunk)) return false;
        size -= chunk;
    }
    va = handle = 0;
    m.program=profile::Data;
    return true;
}

bool AddressSpace::remove(uint32_t id) {
    uint64_t ignored;
    auto m=find(id);
    return !pending && !outstanding && !quarantined() && id && m && session.externalMethod(6, 1, id, ignored) && unbind(*m);
}

bool AddressSpace::createShmem(uint32_t bytes) {
    if (shmem >= 2 || !session.isOpen(6) || bytes != PPGTT::page) return false;
    ++shmem;
    return true;
}

bool AddressSpace::destroyShmem() {
    if (!shmem || pending) return false;
    --shmem;
    return true;
}

bool AddressSpace::notify() {
    if (!session.isOpen(8) || notification) return false;
    notification = true;
    return true;
}

// The caller resolves both IDs in the submitting task, never in another
// client's namespace. Snapshot once before consulting any resource handle.
bool AddressSpace::submitPages(Graphics &device, const void *args, unsigned bytes, SubmissionPage a,
                               SubmissionPage b, uint64_t deadline,void *ctx,Stage stage) {
    XeBatch batch;
    if (a.bytes>4096 || b.bytes>4096 || bytes>sizeof(XeSubmitArgs)) return admission.reject(Admission::oversized);
    if (!a.data || !b.data || a.bytes<sizeof(XeKernelCommand) || b.bytes<sizeof(XeSegmentBlock))
        return admission.reject(Admission::bounds);
    if (!xeSnapshotBatch(args,bytes,a.id,b.id,a.data,a.bytes,b.data,b.bytes,&batch))
        return admission.reject(Admission::malformed);
    for (unsigned i=0;i<batch.count;i++)
        if (!find(batch.ids[i])) return admission.reject(Admission::malformed);
    if (!notification || shmem!=2) return false;
    if (stage) return dispatch(device,batch.ids[0],&batch.command,sizeof(batch.command),ctx,stage);
    return schedule(device,batch.ids[0],deadline);
}

bool AddressSpace::submit(Graphics &device, const void *data, unsigned bytes, uint64_t deadline) {
    if (pending) return admission.reject(Admission::excess);
    if (bytes>sizeof(XeSegment)) return admission.reject(Admission::oversized);
    if (!data || bytes<sizeof(XeSegment)) return admission.reject(Admission::bounds);
    uint32_t handle=xeParseSegment(data,bytes);
    if (!handle || !find(handle)) return admission.reject(Admission::malformed);
    return schedule(device,handle,deadline);
}

bool AddressSpace::schedule(Graphics &device,uint32_t handle,uint64_t deadline) {
    if (pending) return admission.reject(Admission::excess);
    if (dedicated || !device.ready() || !device.nextToken || !notification || shmem != 2 || !deadline ||
        !session.externalMethod(8, 1, handle, pending)) return false;
    token = device.nextToken++;
    if (device.beginJob() && device.guc.schedule(token, deadline)) return true;
    graphicsCounters.add(Counters::dispatch_faults);
    device.endJob();
    session.cancel(pending);
    pending = 0;
    return false;
}

bool AddressSpace::dispatch(Graphics &gpu,uint32_t id,const void *cmd,uintptr_t bytes,void *ctx,Stage stage) {
    Scheduler::Job job{};
    if (pending) return admission.reject(Admission::excess);
    return scheduler.submitJob((display || gpu.role==Recovery::Compositor) ? Scheduler::High : Scheduler::Normal,{gpu.nextToken,1},cmd,bytes) &&
           scheduler.next(job) && !job.remaining && job.token==gpu.nextToken &&
           submitPrepared(gpu,id,ctx,stage);
}

bool AddressSpace::timeout(Graphics &gpu,uint64_t expected) {
    if (dedicated) {
        int i=locate(expected);
        return i>=0 && revoke(gpu,unsigned(i),true);
    }
    if (!pending || expected!=token || !gpu.recovery.timeout(Recovery::RCS0,gpu.guc,UINT64_MAX))
        return false;
    // Bootstrap self-test uses the original GT lease, never a Family2 slot.
    if (!gpu.stop()) return false;
    return gpu.recovery.acknowledge(Recovery::RCS0,Recovery::Quiescing,true) &&
           gpu.recovery.acknowledge(Recovery::RCS0,Recovery::Resetting,true);
}

// Only after timeout() confirms DMA stop. Rebuild the pinned LRC and CT
// once, never replay the failed batch or synthesize its completion stamp.
bool AddressSpace::restart(Graphics &gpu,const Boot &boot) {
    if (!pending || gpu.active() || !boot.prepare ||
        !gpu.recovery.awaitingRebind(Recovery::RCS0,gpu.client) || !session.cancel(pending)) return false;
    pending=0;
    if (!boot.prepare(boot.context,root())) return false;
    if (!gpu.start(boot)) {
        if (boot.quiesce) boot.quiesce(boot.context);
        return false;
    }
    for (unsigned i=0;i<10000 && gpu.guc.state()==GuCTransport::enabling;i++) {
        if (gpu.guc.receive()) break;
        gpu.io.delayUS(10);
    }
    if (gpu.activate() && gpu.recovery.acknowledge(Recovery::RCS0,Recovery::Rebinding,true))
        return true;
    gpu.stop();
    return false;
}

bool AddressSpace::submitPrepared(Graphics &device, uint32_t id, void *ctx, Stage stage) {
    return publish(device,id,ctx,stage,nullptr);
}

bool AddressSpace::dispatchExec(Graphics &gpu,const XeBatchExec &cmd,uint32_t id,
                                void *backing,Inspect inspect) {
    auto m=id ? find(id):nullptr;
    uint32_t end=0;
    if (!dedicated || !familyStamp || !m || m->program!=profile::Data || !backing || !inspect ||
        !xeBatchRange(&cmd,m->va,m->size) || !inspect(backing,cmd.batchOffset,cmd.batchBytes,end) ||
        end!=XeMIEnd) return admission.reject(Admission::malformed);
    Batch batch;
    batch.packet.engine=cmd.engine;
    batch.execVA=m->va+cmd.batchOffset;
    return publish(gpu,id,nullptr,nullptr,&batch);
}

bool AddressSpace::dispatchBatch(Graphics &gpu,const Resident *list,unsigned count,const void *data,
                                 uintptr_t bytes,void *ctx,Stage stage) {
    if (!dedicated || !list || !count || count>XeMaxResources || inFlight() || !gpu.clients)
        return admission.reject(Admission::bounds);
    Mapping *ranges[XeMaxResources];
    for (unsigned i=0;i<count;++i) {
        if (!list[i].descriptor || !list[i].id || !(ranges[i]=find(list[i].id)))
            return admission.reject(Admission::malformed);
        for (unsigned j=0;j<i;++j)
            if (ranges[j]==ranges[i] || list[j].descriptor==list[i].descriptor)
                return admission.reject(Admission::malformed);
    }
    unsigned proof=~0u;
    for (unsigned i=0;i<count;++i) if (list[i].proof) proof&=list[i].proof;
    Batch batch;
    batch.primary=list[0].descriptor;
    if (!batch.scan(data,bytes,[&](uint64_t va,unsigned span,bool write,profile::Program program) {
        for (unsigned i=0;i<count;++i) {
            auto &m=*ranges[i];
            if (va<m.va || span>m.size || va-m.va>m.size-span) continue;
            if (m.program!=program) return false;
            for (uint64_t page=va&~4095ull;page<va+span;page+=4096)
                if ((pt.entry(page)&3)!=(program==profile::Data ? 3u:1u)) return false;
            if (write && i==0) batch.writes=true;
            batch.access[i]=list[i].descriptor;
            return true;
        }
        return false;
    }) || (proof!=~0u && !sealed::matches(proof,batch.packet)) ||
        (display && batch.packet.engine!=XeMIRender)) return admission.reject(Admission::malformed);
    batch.access[0]=batch.primary;
    if (familyStamp && !pt.stage(batch.packet.words,batch.length+1)) return admission.reject(Admission::bounds);
    if (publish(gpu,list[0].id,ctx,stage,&batch)) return true;
    if (!quarantined()) pt.unstage();
    return false;
}

bool AddressSpace::publish(Graphics &device,uint32_t id,void *ctx,Stage stage,const Batch *batch) {
    if (pending) return admission.reject(Admission::excess);
    if ((!stage && !(batch && batch->execVA)) || !device.ready() || !device.nextToken ||
        !id || !find(id) || (!session.isOpen(8) && !session.open(8))) return false;
    if (dedicated) {
        if (!device.clients || (bank && bank!=device.clients) || !device.beginJob()) return false;
        bank=device.clients;
        auto kind=batch && batch->packet.engine==XeMICompute ? Contexts::Compute :
            batch && batch->packet.engine==XeMICopy ? Contexts::Copy :
            display ? Contexts::Display : Contexts::Render;
        pt.publish();
        auto &selected=lanes[kind];
        if (selected<0) {
            selected=bank->open(root(),kind,root());
            if (selected<0) {
                // A failed register/enable can still leave this root in GuC.
                // Retain the association so close cannot free it before reset.
                for (unsigned i=0;i<Contexts::capacity;++i) {
                    auto &s=bank->slots[i];
                    if (s.owner==root() && s.kind==kind && s.state==Contexts::Quarantined) selected=int(i);
                }
                device.endJob();
                return false;
            }
        }
        uint64_t ticket=device.nextToken++;
        if (selected>=0 && bank->submit(unsigned(selected),root(),ticket,batch,familyStamp)) {
            lane=selected;
            ++outstanding;
            if (display && stage && !familyStamp) stage(ctx,pt.root(),ticket);
            return true;
        }
        device.endJob();
        return false;
    }
    if (!session.externalMethod(8,1,id,pending)) return false;
    token=device.nextToken++;
    if (!device.recovery.track(Recovery::RCS0,device.client,token)) {
        session.cancel(pending);
        pending=0;
        return false;
    }
    auto deadline = device.beginJob() ? stage(ctx, pt.root(), token) : 0;
    if (deadline && device.guc.schedule(token, deadline)) return true;
    graphicsCounters.add(Counters::dispatch_faults);
    device.recovery.retire(Recovery::RCS0,device.recovery.head(Recovery::RCS0));
    // A staged LRC tail must not be consumed after its pages are unpinned.
    if (deadline) device.stop();
    else device.endJob();
    session.cancel(pending);
    pending = 0;
    return false;
}

int AddressSpace::locate(uint64_t fence) const {
    for (auto i:lanes) if (i>=0 && bank->slots[i].count && bank->slots[i].front().token==fence) return i;
    return -1;
}
bool AddressSpace::revoke(Graphics &device,unsigned i,bool fault) {
    unsigned count=bank->slots[i].count;
    if (device.clients!=bank || !bank->revoke(i,root(),fault)) return false;
    outstanding-=count;
    while (count--) device.endJob();
    if (!outstanding && !quarantined()) pt.unstage();
    return true;
}
bool AddressSpace::complete(Graphics &device, uint64_t fence) {
    if (dedicated) {
        int i=locate(fence);
        if (i<0 || device.clients!=bank || !bank->retire(unsigned(i),root(),fence)) return false;
        if (!--outstanding && !quarantined()) pt.unstage();
        return device.endJob();
    }
    if (!pending || fence != token || !device.guc.retire(fence) || !session.complete(pending))
        return false;
    auto ticket=device.recovery.head(Recovery::RCS0);
    if (ticket.fence && !device.recovery.retire(Recovery::RCS0,ticket)) return false;
    pending = 0;
    return device.endJob();
}

bool AddressSpace::close(Graphics &device) {
    for (auto &i:lanes) if (i>=0) {
        if (!revoke(device,unsigned(i),false)) return false;
        i=-1;
    }
    bank=nullptr;
    lane=-1;
    if (pending) {
        if (device.quiesce) {
            if (!device.stop()) return false;
        } else device.guc.reset();
        auto ticket=device.recovery.head(Recovery::RCS0);
        if (ticket.fence) device.recovery.retire(Recovery::RCS0,ticket);
    }
    session.close();
    pending = 0;
    shmem = 0;
    notification = false;
    for (auto &m:mappings) if (m.handle && !unbind(m)) return false;
    mappings.clear();
    return true;
}
}

// SPDX-License-Identifier: MIT
#pragma once
#include "Cold.hpp"
#include "Routes.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"
#ifdef KERNEL
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#endif
namespace xe {
// Immutable snapshots survive a failed driver's detach on the PCI provider.
// No serializer refers to kext text or a released driver instance.
struct Diagnostic {
    enum Step { Start=1, PCI, GOPProbe, GGTT, Force, GuC, IRQ, FamilyStart, Online, Sleep, Resume, Stop };
    unsigned step=Start, failure=0;
    void mark(Step s) { step=s; failure=0; }
    void fail() { failure=step; }
#ifdef KERNEL
    template<class Record>
    static void publish(const Record &record, IORegistryEntry *owner, IORegistryEntry *pci) {
        OSDictionary *d=OSDictionary::withCapacity(16);
        if (!d) return;
        bool ok=true;
        record.fields([&](const char *key,uint64_t value) {
            OSNumber *n=OSNumber::withNumber(value,64);
            ok=ok && n && d->setObject(key,n);
            if (n) n->release();
        });
        if (ok) {
            owner->setProperty(Record::name,d);
            if (pci) pci->setProperty(Record::name,d);
        }
        d->release();
    }
#endif
};
struct alignas(8) GraphicsDiag : Diagnostic {
    static constexpr auto name="XeGraphicsDiag";
    PCIState pci{};
    uint8_t guc=0, irq=0;
    uint32_t gmd=0, wakes=0;
    Routes::Readback route{};
    bool fw[2]{}, ggtt=false;
    uint32_t ggttBase=0, validPresent=0, invalidHigh=0;
    struct Registers {
        uint32_t size=0, offset=0, status=0;
        // Sample under Forcewake, before any error path resets the GuC.
        void capture(XeMMIO io) {
            size=io.read(0xc050);
            offset=io.read(0xc340);
            status=io.read(0xc000);
        }
    } gt[2]{};
    template<class Scan> void record(const Scan &scan) {
        ggttBase=scan.base;
        validPresent=scan.validPresent;
        invalidHigh=scan.invalidHigh;
    }
    template<class Emit> void fields(Emit emit) const;
};
static_assert(sizeof(GraphicsDiag)==72);
// Stack snapshot keeps the accelerator's audited class size unchanged.
struct GraphicsSnapshot : GraphicsDiag {
    SleepPCI pm{};
    uint64_t faults=0, recovered=0, rebuilt=0;
    uint64_t capacity=0, active=0, displayID=0, quarantined=0, banned=0;
    uint64_t restored=0, rejected=0, submissions=0, bells=0, timeouts=0;
    uint32_t faultAction=0, faultExtra=0, faultReg=0, faultIpehr=0;
    uint64_t faultVA=0;
    template<class Emit> void fields(Emit emit) const {
        emit("step",step); emit("failure",failure); emit("pci_command",pci.command);
        emit("pci_pmcsr_before",pci.before); emit("pci_pmcsr",pci.pmcsr);
        emit("sleep_d3hot_count",pm.sleeps); emit("wake_d0_count",pm.wakes); emit("pm_error",pm.error);
        emit("compositor_faults",faults); emit("compositor_recoveries",recovered);
        emit("compositor_rebuilds",rebuilt);
        emit("context_capacity",capacity); emit("contexts_active",active);
        emit("compositor_guc_id",displayID); emit("contexts_quarantined",quarantined);
        emit("contexts_banned",banned); emit("contexts_restored",restored);
        emit("contexts_refused",rejected); emit("context_submissions",submissions);
        emit("context_doorbells",bells); emit("context_timeouts",timeouts);
        emit("fault_action",faultAction); emit("fault_extra",faultExtra);
        emit("fault_reg",faultReg); emit("fault_ipehr",faultIpehr); emit("fault_va",faultVA);
        emit("gmd_id",gmd); emit("fw_gt0_ok",fw[0]); emit("fw_gt1_ok",fw[1]);
        emit("irq_reg",route.reg); emit("irq_value",route.value);
        emit("ggtt_base",ggttBase); emit("ggtt_valid_present",validPresent); emit("ggtt_invalid_high",invalidHigh);
        emit("wopcm_size",gt[0].size); emit("wopcm_offset",gt[0].offset); emit("guc_status",gt[0].status);
        emit("media_wopcm_size",gt[1].size); emit("media_wopcm_offset",gt[1].offset); emit("media_guc_status",gt[1].status);
        emit("guc_stage",guc); emit("ggtt_ok",ggtt); emit("irq_mode",irq); emit("wake_count",wakes);
    }
};
template<class Emit> void GraphicsDiag::fields(Emit emit) const {
    GraphicsSnapshot{*this}.fields(emit);
}
struct FrameDiag : Diagnostic {
    static constexpr auto name="XeFramebufferDiag";
    bool bound=false, vbl=false, active=false;
    uint64_t changes=0, elapsed=0;
    uint32_t tileBase=0, edidBlocks=0, lastSelector=0, streamResult=0;
    bool streamConfigured=false;
    uint32_t error=0, brightness=~0u;
    uint32_t mode=0,depth=0,format=0,refresh=0;
    uint64_t firstPte=0;
    uint32_t bpc=0;
    GOPMemory::Reject gopReject=GOPMemory::Reject::None;
    template<class Emit> void fields(Emit emit) const {
        emit("step",step); emit("failure",failure); emit("graphics_bound",bound);
        emit("bpc",bpc);
        emit("gop_reject_reason",uint32_t(gopReject));
        emit("mode_id",mode); emit("depth_index",depth); emit("pixel_format",format);
        emit("refresh_hz",refresh);
        emit("tile4_base",tileBase); emit("edid_blocks",edidBlocks);
        emit("agdc_selector",lastSelector); emit("agdc_result",streamResult);
        emit("agdc_stream_configured",streamConfigured);
        emit("agdc_port",1); emit("rgb444",active);
        emit("mode_switch_count",changes); emit("mode_switch_ns",elapsed);
        emit("mode_error",error); emit("brightness_1024",brightness);
        emit("vbl_enabled",vbl); emit("pipe_active",active);
    }
};
struct FrameSnapshot : FrameDiag {
    GOP raw{};
    uint64_t displayQueued=0,displayRetired=0,linearRetired=0;
    unsigned drains=0, cancelled=0, firstFrames=0, pending=0;
    uint64_t commits=0, failures=0, rollbacks=0, timeouts=0, blocks=0, requested=0;
    template<class Emit> void fields(Emit emit) const {
        FrameDiag::fields(emit);
        emit("link_bpc",active?raw.link():0);
        emit("gop_base_hi",0); emit("gop_base_lo",raw.surface);
        emit("gop_width",raw.size ? (raw.size&65535)+1 : 0);
        emit("gop_height",raw.size ? (raw.size>>16)+1 : 0);
        emit("gop_stride",uint64_t(raw.strideBlocks())*64);
        emit("gop_conf",raw.conf); emit("gop_ddi",raw.ddi); emit("gop_ctl",raw.ctl);
        emit("gop_misc",raw.misc); emit("gop_h",raw.h); emit("gop_v",raw.v);
        emit("gop_surf",raw.surface); emit("gop_live",raw.live); emit("gop_stride_raw",raw.stride);
        emit("gop_size",raw.size); emit("gop_pos",raw.pos); emit("gop_offset",raw.offset);
        emit("gop_dpa",firstPte&GOPMemory::mask);
        emit("display_queued",displayQueued); emit("display_retired",displayRetired);
        emit("linear_retired",linearRetired);
        emit("flip_drains",drains); emit("flip_cancellations",cancelled);
        emit("wake_first_frames",firstFrames); emit("flip_pending",pending);
        emit("color_commits",commits); emit("color_readback_failures",failures);
        emit("color_rollbacks",rollbacks); emit("psr2_exit_timeouts",timeouts);
        emit("fbc_blocks",blocks); emit("psr2_requested",requested);
    }
};
}

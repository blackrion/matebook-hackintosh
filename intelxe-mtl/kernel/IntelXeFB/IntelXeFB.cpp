// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// IntelXeFB.cpp is derived from nullmoth's NMIntelFB (kexts/NMIntelFB/intelfb.cpp) and NVRMFB and is therefore licensed
// under the PolyForm Noncommercial License 1.0.0 (kernel/IntelXeFB/LICENSE). IntelXeLink.cpp/.h in this directory are MIT.
// Required Notice: Copyright (c) 2026 NullMoth Systems (https://nullmothsystems.com)
// Modifications Copyright (c) 2026 Yusuf İhsan Kılınç
// IntelXeFB: IOFramebuffer for the Arc B580's outputs (phase 4a).
// The class name carries "Intel": CoreDisplay tells GPU vendors apart by framebuffer class name only (GetGPUVendorFor-
// FramebufferService looks for "Intel", "AMD", "AppleParavirt", "NVDA"), and uses display-pipe transactions
// (IOPresentment) only when every GPU's vendor is a known one. As "IntelXeFB" the vendor was unknown and WindowServer
// fell back to the legacy page-flip path. It takes over the mode the GOP already lit: the first
// pipe whose transcoder and plane 1 are on, linear XRGB8888, published as one fixed mode. The surface is found through
// the GGTT (PTEs at BAR0 + 8 MB) and handed to macOS as BAR2 + its VRAM address, so it must be contiguous VRAM inside
// the visible BAR2 window. Nothing is written to the display engine: if anything does not fit, start() fails, the
// reason is logged and the screen stays as the firmware left it.
//
// Based on nullmoth's NMIntelFB (kexts/NMIntelFB/intelfb.cpp): same plane/transcoder registers (display 14.01 keeps the
// display 12+ layout, Linux i915/display), same 60 Hz-style VBL timer and power answers. Lives in the AuxKC because it
// links IOGraphicsFamily. SSDT-ARCOFF stays: it keeps IONDRVFramebuffer off the card; this matches by PCI ID.

#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
static int gTile4 = 1;
#include <IOKit/IOCommandGate.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include "IntelXeFBModeInfo.hpp"
#include <kern/thread_call.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <IOKit/graphics/IODisplay.h>
#include "IntelXeUma.h"
#include "IntelXeBacklight.h"
#include "IntelXePanel.hpp"
#include "IntelXeCtm.hpp"
#include "IntelXeHdr.hpp"
#include "IntelXeBpc10.hpp"
#include "IntelXeTc.hpp"
#include "IntelXeDmc.hpp"
#include "IntelXePsr.hpp"
#include "IntelXeDisplayPower.hpp"
#include "mtl_dmc_fw.inc"
#include <IOKit/ndrvsupport/IOMacOSVideo.h>
static_assert(intelxebl::panelTFT == kPanelTFTConnect, "Apple panel sense ABI");
#include "IntelXeLink.h"
#include "IntelXeEdid.h"
#include "IntelXeEdidHpd.h"
#include "IntelXeDisplayPlan.h"
#include "IntelXePhaseQuery.hpp"
#include "IntelXeLifecycle.hpp"
#include "IntelXeFrameTrace.h"
static xev2::Ring<xev2::Fb> gFbJoin;
static xft::IntelXeFrameTrace gFrameTrace[4];
static unsigned gTracePipe;   // debug.intelxefb_pacing: what paces the display, counted since the last wake
#include "IntelXeFBScale.h"     // issue #10: plane scaler or GPU scaling for the driver's smaller modes
#include "../IntelXe/uapi/intelxe_bootargs.h"   // the boot-arg names before the rename, for one release
#include "../IntelXe/uapi/intelxe_bootguard.h"  // the boot guard's rules (shared with IntelXe.kext and the host test)
#include "IntelXeFBVrrVbl.h"      // debug.intelxefb_vrr_vbl: when the VBL clients are called under VRR (host-tested)
#include "IntelXeFBVrrWindow.h"   // debug.intelxefb_vrr_window: the Adaptive-Sync window a flip programs (host-tested)
#include "IntelXeUmaDesc.h"
#include "IntelXeVramPool.h"      // bounded reuse pool for physically contiguous nvAllocVram buffers (host-tested)

#define FBLOG(fmt, ...) IOLog("IntelXeFB: " fmt "\n", ##__VA_ARGS__)

// Matches at boot from the AuxKC like any GPU driver (2026-10-29; before, a LaunchDaemon loaded it once userspace was
// up, behind IOPropertyMatch intelxe-fb-armed). Off: boot-arg -intelxe_nofb (or -intelxefb_off), safe mode (-x). Loading it by
// hand (kmutil load) still matches it: kmutil sends the personality and the kernel re-runs matching on the GPU.
extern "C" kern_return_t IntelXeFB_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
// Read existing boot policy from /options. Boot diagnostics never modify firmware keys.
static bool nvramRead(const char *key, char *out, size_t len)
{
	if (!len) return false;
	out[0] = 0;
	IORegistryEntry *opt = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (!opt) return false;
	bool ok = false;
	if (OSObject *o = opt->copyProperty(key)) {
		if (OSData *d = OSDynamicCast(OSData, o)) {
			size_t n = d->getLength() < len - 1 ? d->getLength() : len - 1;
			bcopy(d->getBytesNoCopy(), out, n); out[n] = 0; ok = true;
		} else if (OSString *str = OSDynamicCast(OSString, o)) { strlcpy(out, str->getCStringNoCopy(), len); ok = true; }
		o->release();
	}
	opt->release();
	return ok;
}
static bool bootArg(const char *name) { char d[8]; return intelxeBootArg("IntelXeFB", name, d, sizeof d); }
extern "C" kern_return_t IntelXeFB_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }

namespace {
constexpr uint32_t PLANE_CTL(int p)    { return 0x70180u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_STRIDE(int p) { return 0x70188u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_SIZE(int p)   { return 0x70190u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_SURF(int p)   { return 0x7019Cu + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_POS(int p)    { return 0x7018Cu + (uint32_t)p * 0x1000u; }
// the surface address the plane is scanning out now (_PLANE_SURFLIVE_1_A); PLANE_SURF is the one armed for the next
// start of vblank (skl_universal_plane.c / intel_display_regs.h)
constexpr uint32_t PLANE_SURFLIVE(int p) { return 0x701ACu + (uint32_t)p * 0x1000u; }
// The rest of plane 1's non-arming registers that icl_plane_update_noarm writes for every update (skl_universal_plane_
// regs.h): colour key, offset, chroma upsampler (HDR planes) and PLANE_COLOR_CTL. PLANE_AUX_DIST is not written on BMG
// (HAS_AUX_DIST: display 9-12, ADL-P, MTL only; flat CCS needs none). Double buffered: the PLANE_SURF write arms them.
constexpr uint32_t PLANE_KEYVAL(int p)    { return 0x70194u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_KEYMSK(int p)    { return 0x70198u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_KEYMAX(int p)    { return 0x701A0u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_OFFSET(int p)    { return 0x701A4u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_CUS_CTL(int p)   { return 0x701C8u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_COLOR_CTL(int p) { return 0x701CCu + (uint32_t)p * 0x1000u; }
// glk_plane_color_ctl for an opaque RGB framebuffer without a plane colour pipeline: PLANE_COLOR_PLANE_GAMMA_DISABLE
// (bit 13), PLANE_COLOR_ALPHA_DISABLE (0), no input/plane CSC, no pre-CSC gamma. The GOP leaves 0x2000 (read on the
// B580, 2026-10-30); the register's reset value 0 turns the plane's post-CSC gamma on with whatever its LUT holds.
constexpr uint32_t PLANE_COLOR_PLANE_GAMMA_DISABLE = 1u << 13;
constexpr uint32_t kPlaneColorCtl = PLANE_COLOR_PLANE_GAMMA_DISABLE;
// Pipe colour registers icl_color_commit_arm / icl_load_csc_matrix write (intel_color_regs.h): SKL_BOTTOM_COLOR,
// PIPE_CSC_MODE and the pipe CSC (coefficients, pre- and post-offsets), pipes 0x100 apart (_PIPE_B_CSC_MODE 0x49128).
constexpr uint32_t SKL_BOTTOM_COLOR(int p) { return 0x70034u + (uint32_t)p * 0x1000u; }
constexpr uint32_t PIPE_CSC_MODE(int p)    { return 0x49028u + (uint32_t)p * 0x100u; }
constexpr uint32_t kCscRegs[] = { 0x49010, 0x49014, 0x49018, 0x4901C, 0x49020, 0x49024,   // COEFF RY_GY .. BV
                                  0x49030, 0x49034, 0x49038, 0x49040, 0x49044, 0x49048 }; // PREOFF HI/ME/LO, POSTOFF HI/ME/LO
constexpr int kNumCscRegs = (int)(sizeof kCscRegs / sizeof kCscRegs[0]);
// Pipe scaler 0 (intel_display_regs.h _PS_1A_*; pipe B +0x800) and its PS_CTRL bits
constexpr uint32_t PS_WIN_POS(int p)   { return 0x68170u + (uint32_t)p * 0x800u; }
constexpr uint32_t PS_WIN_SZ(int p)    { return 0x68174u + (uint32_t)p * 0x800u; }
constexpr uint32_t PS_CTRL(int p)      { return 0x68180u + (uint32_t)p * 0x800u; }
constexpr uint32_t PS_VPHASE(int p)    { return 0x68188u + (uint32_t)p * 0x800u; }
constexpr uint32_t PS_HPHASE(int p)    { return 0x68194u + (uint32_t)p * 0x800u; }
constexpr uint32_t PS_SCALER_EN = 1u << 31, PS_BINDING_PLANE1 = 1u << 25;
constexpr uint32_t SDEISR = intelxetc::kSdeIsr;   // south display live status (hotplug); single source in IntelXeTc.hpp
// Display interrupts (Linux intel_display_regs.h; gen11_display_irq_handler, gen8_de_irq_handler, icp/mtp hotplug).
// IntelXe.kext owns the MSI and calls IntelXeFB's handler when GFX_MSTR_IRQ has DISPLAY_IRQ (bit 16); everything below is
// IntelXeFB's. BMG's south display is PCH_MTL-style: TC hotplug in SDE bits 27:24, status in SHOTPLUG_CTL_TC.
constexpr uint32_t GEN11_DISPLAY_INT_CTL = 0x44200, DISPLAY_IRQ_ENABLE = 1u << 31;
constexpr uint32_t DE_PCH_IRQ = 1u << 23, DE_MISC_IRQ = 1u << 22, DE_HPD_IRQ = 1u << 21, DE_PORT_IRQ = 1u << 20;
constexpr uint32_t DE_PIPE_IMR(int p) { return 0x44404u + (uint32_t)p * 0x10u; }
constexpr uint32_t DE_PIPE_IIR(int p) { return 0x44408u + (uint32_t)p * 0x10u; }
constexpr uint32_t DE_PIPE_IER(int p) { return 0x4440Cu + (uint32_t)p * 0x10u; }
constexpr uint32_t PIPE_VBLANK = 1u << 0, PIPE_FIFO_UNDERRUN = 1u << 31;
constexpr uint32_t DE_MISC_IIR = 0x44468, DE_PORT_IIR = 0x44448, DE_HPD_IIR = 0x44478;
constexpr uint32_t SDEIMR = 0xC4004, SDEIIR = 0xC4008, SDEIER = 0xC400C;
constexpr uint32_t SHOTPLUG_CTL_DDI = intelxetc::kShotplugCtlDdi, SHOTPLUG_CTL_TC = intelxetc::kShotplugCtlTc;
constexpr uint32_t SDE_TC_HOTPLUG_MASK = 0xFu << 24;
// Hotplug (v10f; Linux 7.2 intel_hotplug_irq.c icp_irq_handler/mtp_hpd_irq_setup, intel_hotplug.c, intel_dp.c): MTP pins
// (hpd_mtp: what BMG uses, PCH_MTL) are DDI A/B at SDE bits 17:16 and TC1-4 at 27:24. SHOTPLUG_CTL_DDI/_TC hold, per pin
// nibble, enable 8, long-pulse 2 and short-pulse 1 status (sticky; written back to clear). SHPD_FILTER_CNT is the
// hardware HPD debounce: 250 us for DP 1.4a Table 3-4 (a short pulse is 0.5-1 ms).
constexpr uint32_t SDE_DDI_HOTPLUG_MASK = 3u << 16, kHpdPins = SDE_TC_HOTPLUG_MASK | SDE_DDI_HOTPLUG_MASK;
constexpr uint32_t SHPD_FILTER_CNT = 0xC4038, SHPD_FILTER_CNT_250 = 0xF8;
constexpr uint32_t SOUTH_CHICKEN1 = intelxetc::kSouthChicken1;   // HPD inversion bits (mtp_hpd_invert); kept as the firmware set them
constexpr uint32_t HPD_LONG = 2;   // the long-pulse status of a pin nibble (short = 1, cleared with it)
// intel_hotplug.c: long pulses count 10, short ones 1 (short storms only without DP MST: not counted here, BMG has MST);
// over 50 within 1 s the pin is masked and polled, and unmasked again after 2 minutes.
constexpr int kHpdStormThreshold = 50, kHpdStormPeriodMs = 1000, kHpdStormReenableMs = 2 * 60 * 1000;
constexpr uint32_t TRANSCONF(int p)    { return 0x70008u + (uint32_t)p * 0x1000u; }
constexpr uint32_t HTOTAL(int t)       { return 0x60000u + (uint32_t)t * 0x1000u; }
constexpr uint32_t VTOTAL(int t)       { return 0x6000Cu + (uint32_t)t * 0x1000u; }
constexpr uint32_t HSYNC(int t)        { return 0x60008u + (uint32_t)t * 0x1000u; }
constexpr uint32_t VSYNC(int t)        { return 0x60014u + (uint32_t)t * 0x1000u; }
constexpr uint32_t VBLANK(int t)       { return 0x60010u + (uint32_t)t * 0x1000u; }
constexpr uint32_t FRMCOUNT(int p)     { return 0x70040u + (uint32_t)p * 0x1000u; }
// start-of-vblank timestamp and the free-running counter it is taken from, both in microseconds (i915
// __intel_get_crtc_scanline_from_timestamp)
constexpr uint32_t FRMTMSTMP(int p)    { return 0x70048u + (uint32_t)p * 0x1000u; }
constexpr uint32_t TIMESTAMP_CTR = 0x44070;
constexpr uint32_t TRANS_DDI_FUNC_CTL(int t) { return 0x60400u + (uint32_t)t * 0x1000u; }   // port select 30:27 = port + 1
constexpr uint32_t PIPEDSL(int p)      { return 0x70000u + (uint32_t)p * 0x1000u; }   // scanline 19:0
// Seamless pixel-clock change (Linux "update_m_n", intel_cpu_transcoder_set_m1_n1): the DP M/N values are double
// buffered on the transcoder's vblank on display 9+ (HAS_DOUBLE_BUFFERED_M_N), the link stays trained.
constexpr uint32_t TRANS_DATA_M1(int t) { return 0x60030u + (uint32_t)t * 0x1000u; }   // TU 30:25, data M 23:0
constexpr uint32_t TRANS_DATA_N1(int t) { return 0x60034u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_LINK_M1(int t) { return 0x60040u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_LINK_N1(int t) { return 0x60044u + (uint32_t)t * 0x1000u; }
constexpr uint32_t DDI_CLK_VALFREQ(int port) { return 0x64030u + (uint32_t)port * 0x100u; }   // port clock, kHz
constexpr uint32_t WM_LINETIME(int p)   { return 0x45270u + (uint32_t)p * 4u; }   // line time 8:0, 1/8 us (hsw_linetime_wm)
// DP Adaptive-Sync (VRR) on display 14 (Linux 7.2 intel_vrr_regs.h, intel_vrr.c; transcoders A-D 0x1000 apart). The VRR
// timing generator ends a frame at the first "decision line" in [vmin, vmax] - guardband after a push (TRANS_PUSH SEND),
// at vmax - guardband without one; the guardband lines (the vblank) follow and double-buffered registers latch at the
// decision. Display 13+: no flipline offset, VRR_CTL carries the guardband (bits 15:0), display 14 drops IGN_MAX_SHIFT.
constexpr uint32_t TRANS_VRR_CTL(int t)       { return 0x60420u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_VMAX(int t)      { return 0x60424u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_STATUS(int t)    { return 0x6042Cu + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_VMIN(int t)      { return 0x60434u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_FLIPLINE(int t)  { return 0x60438u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_VTOTAL_PREV(int t) { return 0x60480u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_PUSH(int t)          { return 0x60A70u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_VRR_VSYNC(int t)     { return 0x60078u + (uint32_t)t * 0x1000u; }
constexpr uint32_t EMP_AS_SDP_TL(int t)       { return 0x60204u + (uint32_t)t * 0x1000u; }
constexpr uint32_t TRANS_SET_CONTEXT_LATENCY(int t) { return 0x6007Cu + (uint32_t)t * 0x1000u; }
constexpr uint32_t VRR_CTL_VRR_ENABLE = 1u << 31, VRR_CTL_FLIP_LINE_EN = 1u << 29, VRR_CTL_GUARDBAND_MASK = 0xFFFFu;
constexpr uint32_t TRANS_PUSH_EN = 1u << 31, TRANS_PUSH_SEND = 1u << 30;
constexpr uint32_t VRR_STATUS_VRR_EN_LIVE = 1u << 27;
constexpr uint32_t DP_DOWNSPREAD_CTRL = 0x107, DP_MSA_TIMING_PAR_IGNORE_EN = 0x80;
// Hardware cursor (Linux intel_cursor_regs.h / intel_cursor.c i9xx_cursor_update_arm, skl_write_cursor_wm; pipes
// 0x1000 apart). CURBASE arms CURCNTR/CURPOS and the cursor's DDB and watermarks at the next start of vblank.
constexpr uint32_t CURCNTR(int p)      { return 0x70080u + (uint32_t)p * 0x1000u; }
constexpr uint32_t CURBASE(int p)      { return 0x70084u + (uint32_t)p * 0x1000u; }
constexpr uint32_t CURPOS(int p)       { return 0x70088u + (uint32_t)p * 0x1000u; }
constexpr uint32_t CUR_FBC_CTL(int p)  { return 0x700A0u + (uint32_t)p * 0x1000u; }
constexpr uint32_t CUR_WM(int p, int l) { return 0x70140u + (uint32_t)p * 0x1000u + (uint32_t)l * 4u; }
constexpr uint32_t CUR_BUF_CFG(int p)  { return 0x7017Cu + (uint32_t)p * 0x1000u; }
constexpr uint32_t PLANE_BUF_CFG1(int p) { return 0x7027Cu + (uint32_t)p * 0x1000u; }
constexpr uint32_t MCURSOR_MODE_256_ARGB_AX = 0x20 | 0x03;
constexpr uint32_t CURSOR_POS_Y_SIGN = 1u << 31, CURSOR_POS_X_SIGN = 1u << 15;
constexpr uint32_t CUR_WM_EN = 1u << 31;
// The cursor image: 256x256 ARGB (premultiplied) in VRAM, mapped at a fixed GGTT window between the scan-out slots
// (end 0xF8000000) and the firmware surface (0xFC000000). DPA 31 MB: below 64 MB IntelXe.kext's VRAM allocator does not
// hand out memory (xe_core.cpp vramUserStart), its page-table pool starts at 32 MB, the GOP surface ends near 15 MB.
// Until IntelXe.kext offers an allocator for display buffers, IntelXe.kext must keep DPA 0x1F00000-0x1F3FFFF free.
constexpr uint32_t kCurDim = xefbmode::cursorDim, kCurBytes = xefbmode::cursorBytes, kCurGgtt = 0xFBF00000u;
constexpr uint64_t kCurDpa = 0x1F00000ull;
// v10h: the image lives in a display buffer of IntelXe.kext ("intelxeDispVramAlloc", zeroed by its copy engine) whenever
// IntelXe.kext can give one, as a Linux cursor framebuffer is a GEM BO: cleared when made (xe_migrate_clear), saved and
// restored by the GPU over system sleep (xe_bo_evict_all / restore; IntelXe.kext's gDispBos), which also leaves the lines'
// flat-CCS state valid. The fixed DPA above is the fallback (IntelXe.kext without the allocator, or not up yet at start:
// tried again with the next cursor images). After a wake the fixed range held whatever D3cold left -- including its
// flat-CCS metadata, which neither the GOP (it runs at a cold boot only) nor a CPU write through BAR2 puts right -- and
// the hardware cursor showed a pixelated, distorted image however often it was rewritten (sleep test 30 Oct 14:49).
constexpr uint32_t kCurDdbBlocks = 32;   // skl_cursor_allocation: max(32 with one pipe, the computed minimum)
// debug.intelxefb_vrrlog: what the display did, frame by frame, with the flips and VBL callbacks around it (us = the
// display's own microsecond counter, TIMESTAMP_CTR / FRMTMSTMP)
struct VrrEv { uint32_t us; uint16_t type, x; uint32_t a, b; };
enum { kEvFrame = 1, kEvFlip = 2, kEvFlipDone = 3, kEvVbl = 4, kEvLfc = 5, kEvPush = 6, kEvState = 7, kEvWin = 9 };   // 8: gVrrLogOn 2
constexpr uint32_t kVrrLogN = 8192;   // power of two
VrrEv gVrrLog[kVrrLogN];
volatile UInt32 gVrrLogIdx = 0;
int gVrrLogOn = 0;
// VRR at framebuffer start unless intelxefb_vrr=0 says otherwise (-intelxefb_novrr forbids it; debug.intelxefb_vrr=-1 at runtime)
// VRR at start: -1 follow the display mode (v10l). Until v10k this was 1, i.e. debug.intelxefb_vrr forced on at start, so a
// fixed-refresh mode ("180 Hz" in Displays) still ran Adaptive-Sync with LFC and the pacer, and the panel's brightness
// shifted with the varying refresh on an idle desktop. Linux enables VRR only when the CRTC state asks for it
// (intel_vrr_compute_config: the connector's vrr_capable and the CRTC's VRR_ENABLED property, i.e. the compositor's
// request); here the request is the mode: CoreDisplay's "Variable" timings carry a vertical blanking extension.
// Boot-arg intelxefb_vrr=1 / =0 still forces it on / off.
constexpr int gVrrDefault = -1;
uint32_t gVrrVbl = 1;      // debug.intelxefb_vrr_vbl (IntelXeFBVrrVbl.h): 1 = a steady tick at the panel's top rate on a free-running
                           // grid (WindowServer paces by it); 0 and 1 measured alike, 2 worse (before vrrfix); 3 = the tick
                           // re-anchored at every frame start (vrrpace candidate, untested on hardware)
// debug.intelxefb_vrr_stamp_late (vrrpace candidate, untested): 0 (default) = a frame's VRR time stamp goes to the display
// pipe before the flip that latched at that frame is completed (as before), 1 = after it (flipCheck first)
int gVrrStampLate = 0;
// debug.intelxefb_vrr_stamp (IntelXeFBVrrVbl.h, vrrpace candidate): 0 = no VRR time stamps at all, 1 = one per frame start
// (default, as before), 2 = one per flip, for the frame it landed on, after its completion
int gVrrStamp = intelxevbl::kStampAccelOnly;   // vrrpace: VRR words ride on the transaction completions (Apple's drivers); stamp events to CoreDisplay broke presentedTime
uint32_t gVrrTickUs = 0;   // debug.intelxefb_vrr_tick_us: tick of VBL modes 1/2, 0 = the panel's minimum frame
int gVrrLfc = 1;           // debug.intelxefb_vrr_lfc
uint32_t gVrrPaceLo = 5;   // debug.intelxefb_vrr_pace_lo_pct: frames no shorter than the content cadence - this % (0 = pacing off)
uint32_t gVrrPaceHi = 30;  // debug.intelxefb_vrr_pace_hi_pct: and no longer than the cadence + this %
uint32_t gVrrFloorHz = 0;  // debug.intelxefb_vrr_floor_hz: lowest refresh VRR may drop to (0 = the panel's); applied at enable
// debug.intelxefb_vrr_window (IntelXeFBVrrWindow.h), in a Variable mode: 0 = the window stays [vmin, vmax] while VRR runs
// (Linux), 1 = CoreDisplay's longest frame into VMAX only, 2 = CoreDisplay's window into FLIPLINE and VMAX and the cadence
// pacer without one (until 0.1.8, when a ready frame could wait up to vmax). Fixed modes with VRR forced on keep the
// pacer whatever this says.
int gVrrWindow = intelxevrr::kFixed;
int gHidpi = 0;            // HiDPI modes (opt-in): boot-arg intelxefb_hidpi=1 or NVRAM intelxefb-hidpi=1
int gGpuScale = intelxescale::kPlaneScaler;   // issue #10 (IntelXeFBScale.h): boot-arg intelxefb_gpuscale=1 or NVRAM
                           // intelxefb-gpuscale=1 (read at start): the smaller driver modes are GPU scaled, the plane stays native
int gScalerLateDetach = 0; // debug.intelxefb_scaler_late_detach (IntelXeFBScale.h lateDetach): 1 = programMode detaches the
                           // plane scaler after the plane arm (Linux); 0 = before it (default). On anyway with gpuscale 1
int gVrrModes = 1;         // macOS Adaptive-Sync modes: IOFBTimingRange + programmable timings (see vrrModesInit); on by
                           // default since 0.1.3, off with intelxefb_vrrmodes=0 or NVRAM intelxefb-vrr-modes=0
int gHwCursor = 1;         // debug.intelxefb_hwcursor: 0 = decline the hardware cursor (WindowServer draws it)
// debug.intelxefb_wa_skip (waaudit, docs/design/DESIGN-wa-audit.md): display workarounds to leave out, 0 = all on (Linux).
// Bit 0: Wa_22021048059 (intel_display_wa.c:160-161, display 14..35; intel_display_power_well.c:245-264), DSS clock
// gating of a pipe re-enabled after its power well PW_A..D comes on (CLKGATE_DIS_DSSDSC 0x46548 bit 25 + 2 * pipe
// cleared) and disabled again before it goes off; here on the second pipe's well. Boot-arg intelxefb_wa_skip=N.
int gDispWaSkip = 0;
int gDpms = 0;             // debug.intelxefb_dpms: display sleep powers the output down (see blank)
int gVblPrecise = 1;       // debug.intelxefb_vbl_precise: wake in two legs (see early())
// presentcost: debug.intelxefb_flip_first 1 = the VBL thread completes the flip in flight (flipCheck -> NMXAccel's
// nmxFlipDone) before it calls the VBL clients, so the frame's completion does not wait behind IOFramebuffer's and the
// display pipe's VBL handlers; 0 (default) = after them, as before. debug.intelxefb_pacing's "flip seen" latency shows it.
int gFlipFirst = 0;
int gPmGuard = 1;          // debug.intelxefb_pm_guard: after a resume, restore pagingState if IOGraphics' wake left it off (pmGuard)
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
int gEdidDropDisplayId = 0;   // debug.intelxefb_edid_test_drop_displayid (test knob): EDID re-reads lose their DisplayID blocks
#endif
// Pipe post-CSC gamma (stage 4: CoreDisplay's EOTF / system gamma in the display pipe instead of its GPU pass). Linux
// intel_color_regs.h; pipes A/B/C 0x800 apart. Display 13+ (xe2_hpd_display: gamma_lut_size 1024) uses the 10-bit
// mode, 1024 entries of 10:10:10 (icl_gamma_mode, bdw_load_lut_10, then ivb_load_lut_ext_max + glk_load_lut_ext2_max
// clamp inputs above 1.0). PAL_PREC data is not double buffered; GAMMA_MODE latches at the next start of vblank.
constexpr uint32_t GAMMA_MODE(int p)      { return 0x4A480u + (uint32_t)p * 0x800u; }
constexpr uint32_t PREC_PAL_INDEX(int p)  { return 0x4A400u + (uint32_t)p * 0x800u; }
constexpr uint32_t PREC_PAL_DATA(int p)   { return 0x4A404u + (uint32_t)p * 0x800u; }
constexpr uint32_t PREC_PAL_EXT_GC_MAX(int p, int i)  { return 0x4A420u + (uint32_t)p * 0x800u + (uint32_t)i * 4u; }
constexpr uint32_t PREC_PAL_EXT2_GC_MAX(int p, int i) { return 0x4A430u + (uint32_t)p * 0x800u + (uint32_t)i * 4u; }
constexpr uint32_t PAL_PREC_AUTO_INCREMENT = 1u << 15;
constexpr uint32_t kGammaSize = 1024;
// NMXAccel -> IntelXeFB "nmxPipeGamma" (callPlatformFunction p1): count kGammaSize loads lut[] (10:10:10, red 29:20) into
// the pipe's post-CSC gamma and enables it; count 0 puts back the GAMMA_MODE the firmware left.
struct NMXPipeGamma {
	unsigned int version;   // 1
	unsigned int count;     // kGammaSize or 0
	unsigned int lut[1024];
};
// DP AUX (Linux intel_dp_aux_regs.h, display 14 = no xe2lpd remap): A 0x64010, B 0x64110, USBC1-4 0x16f210 + n*0x200;
// five data registers follow each control register
constexpr uint32_t kAuxCtl[6] = { 0x64010, 0x64110, 0x16f210, 0x16f410, 0x16f610, 0x16f810 };
constexpr const char *kAuxName[6] = { "A", "B", "USBC1", "USBC2", "USBC3", "USBC4" };
constexpr uint32_t AUX_SEND_BUSY = 1u << 31, AUX_DONE = 1u << 30, AUX_TIME_OUT_ERROR = 1u << 28, AUX_TIME_OUT_MAX = 3u << 26;
constexpr uint32_t AUX_RECEIVE_ERROR = 1u << 25, AUX_POWER_REQUEST = 1u << 19;
// SKL+ sync pulses as intel_dp_aux: fast-wake 18 (10 precharge + 8 preamble), normal 32 (16 + 16), each field = count - 1
constexpr uint32_t AUX_SYNC = (17u << 5) | 31u;
constexpr uint8_t DP_AUX_I2C_WRITE = 0x0, DP_AUX_I2C_READ = 0x1, DP_AUX_I2C_MOT = 0x4;
constexpr uint32_t kEdidMax = 512;
// Enabled by default at MTL start. BMG never registers the switch or opts in.
static int gUmaDiscrete = 0;
// NMXAccel -> IntelXeFB "nmxScanout" (callPlatformFunction p1), frame path stage 3: the plane flips to WindowServer's frame
// in a VRAM buffer (pinned by IntelXe.kext, "intelxeScanoutPin") instead of NMXAccel copying it into the firmware's surface.
//   op 0 map    dpa/size/width/height/pitch in, ggtt/gen out: map the buffer at a free scan-out slot of the GGTT
//   op 1 unmap  ggtt/gen in: unmap it; busy while the plane shows it or is about to, unless force (it goes home first)
//   op 2 flip   ggtt/gen in: arm PLANE_SURF with it. done(ctx, cookie, 0) runs from the vblank-locked VBL callback once
//               PLANE_SURFLIVE shows it; -1 when it has not in 100 ms, -2 when a mode change or unmap sent the plane home
//               first, -3 when the framebuffer stops. immediate = 1: nothing to wait for (display asleep), done not called
//   op 3 home   the same with the firmware's surface (NMXAccel copies a frame there first); immediate = 1 when it is live
//   op 4 query  armed/live: PLANE_SURF and PLANE_SURFLIVE (addresses); version 4 also vblAgoNs/frameNs (usSinceVblank)
// Never called back under a lock: done may present the next frame, which takes the display lock (nmxPipeGamma).
#define XE_SEGMENT_SYSCTL
#include "../IntelXe/xe_segments.hpp"
static struct {
	uint64_t calls, unlocked, valid, reread, rejected, noPeriod, legacy;
	XeSegments::Histogram query, irq;
} gPhase;
static uint32_t phaseLatency(XeSegments::Histogram &h, uint64_t start, uint64_t end = mach_absolute_time()) {
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(end - start, &ns);
	h.add(ns / 1000);
	return (uint32_t)(ns / 1000);
}
struct NMXScanout {
	unsigned int version;   // 1
	unsigned int op;
	unsigned int ggtt, gen;
	unsigned int width, height, pitch, force;
	unsigned long long dpa, size;
	void (*done)(void *ctx, unsigned long long cookie, int status);
	void *ctx;
	unsigned long long cookie;
	unsigned int immediate, armed, live, pad;
	// version 2: op 2 carries CoreDisplay's adaptive-sync frame-length window (NMXAccel nmxNoteVrr), in lines past
	// the minimum frame; flags bit 0 = valid. Version 1 callers stop before these fields.
	unsigned int vrrFlags, vrrMinExt, vrrMaxExt, pad2;
	// version 3: op 0 (map) may name the buffer's VRAM as DPA runs (IntelXe.kext "intelxeScanoutPin" v2: 4 KB aligned, in
	// address order; one GGTT PTE per 4 KB page of each run) instead of one contiguous dpa
	const struct NMXDpaRun *runs;
	unsigned int nRuns, memoryFlags; // formerly padding: bit 0 system DMA, bit 1 Tile4
	// version 4: op 4 (query) also answers the time since the pipe's last start of vblank (ns; ~0 when its timestamps do
	// not look live) and the frame length (ns), so that NMXAccel knows when a frame it is about to show was due
	// (dispboost, docs/design/DESIGN-display-boost.md)
	unsigned long long vblAgoNs, frameNs;
};
struct NMXDpaRun { unsigned long long dpa, len; };
// Scan-out slots: 64 MB GGTT windows (a 4K frame is 33 MB) below the firmware's surface, which sits at 0xfc000000 on
// this card. xe's GGTT allocator owns all of it on Linux; here IntelXe.kext uses only the first 0xd000000 (IntelXe.h), and
// these stay below GUC_GGTT_TOP (0xfee00000) like everything else.
constexpr uint32_t kSlotGgtt = 0xE0000000u, kSlotSpan = 0x4000000u;
// HiDPI (0.1.3): a mode larger than the panel (CoreDisplay's scaled timings, horizontalScaled above the active width,
// which the plane scaler shrinks to the panel) has its home surface in a display buffer from IntelXe.kext, mapped at
// kHomeGgtt between the scan-out slots and the cursor; the firmware's surface holds the panel's size only. The largest
// is 4096 wide: the scaler's source width limit on display 14 (skl_scaler_max_src_size), 4096x2304 at 16:9.
static int gUmaModeChanges, gUmaFirstFlips;
constexpr uint32_t kHomeGgtt = 0xF8000000u, kScalerMaxW = 4096, kScalerMaxH = 2304, kHomeMax = kScalerMaxW * kScalerMaxH * 4;
constexpr int kSlots = 6;
constexpr uint32_t kGsm = 0x800000;    // GGTT PTEs: BAR0 + 8 MB, 8 bytes per 4 KB page (xe_ggtt_init_early)
constexpr uint64_t kPteAddr = 0x000FFFFFFFFFF000ull;
constexpr uint32_t kEnable = 1u << 31;
constexpr uint32_t fmtOf(uint32_t ctl)  { return (ctl >> 23) & 0x1F; }   // 8 = XRGB8888
constexpr uint32_t tileOf(uint32_t ctl) { return (ctl >> 10) & 0x7; }   // 0 = linear
// IONDRVFramebuffer::initForPM's three states: 0 sleep (only while the GPU's power domain is off: system sleep), 1 doze
// (display asleep; the framebuffer's own floor, changePowerStateTo(1)), 2 on. Leaving 0 is what sends DidWake.
IOPMPowerState kPowerStates[3] = {
	{ kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ kIOPMPowerStateVersion1, 0, 0, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
};
}

class IntelXeFramebufferPipe;   // the second display pipe's framebuffer (below)

// Single MTL internal panel. Sysctl reads never follow an FB pointer or issue AUX.
struct BacklightCounter {
	uint32_t value;
	void add() { __atomic_fetch_add(&value, 1u, __ATOMIC_RELAXED); }
	void set(uint32_t v) { __atomic_store_n(&value, v, __ATOMIC_RELAXED); }
	uint32_t get() const { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
};
static struct {
	BacklightCounter published, sense, integer, bklt, writes, failed, requested, readback, valid;
	BacklightCounter dsyp, linear, probe, state, maximum, user, last;
} gBacklight;

// IODisplay discovers handlers attached to the framebuffer. The native
// brightness key is longer than the four-character connection selector.
class IntelXePanelParameters : public IODisplayParameterHandler {
	OSDeclareDefaultStructors(IntelXePanelParameters)
public:
	IOFramebuffer *fb = nullptr;
	IOLock *lock = nullptr;
	using Key = intelxebl::Key;
	using Target = intelxebl::Target;
	uint32_t maximum = 0; // Nonzero only when we publish the native marker.
	bool (*apply)(IOFramebuffer *, Key, uint32_t, Target &) = nullptr;
	// Own only the parameter entries shared with the display. doIntegerSet
	// receives a single entry, and the display's root may contain its owner.
	OSDictionary *entries = nullptr;
	static bool put(OSDictionary *dict, const char *name, uint32_t value, uint32_t limit = 0) {
		const OSSymbol *key = OSSymbol::withCString(name);
		bool ok = key && (!limit || IODisplay::addParameter(dict, key, 0, (SInt32)limit)) &&
		          IODisplay::setParameter(dict, key, (SInt32)value);
		OSSafeReleaseNULL(key);
		return ok;
	}
	bool init(OSDictionary *dict = nullptr) override {
		if (!IODisplayParameterHandler::init(dict)) return false;
		lock = IOLockAlloc();
		return lock != nullptr;
	}
	void free() override {
		OSSafeReleaseNULL(entries);
		if (lock) IOLockFree(lock);
		IODisplayParameterHandler::free();
	}
	void detachFb() {
		IOLockLock(lock);
		fb = nullptr;
		IOLockUnlock(lock);
	}
	bool setDisplay(IODisplay *display) override {
		if (!display) {
			IOLockLock(lock);
			OSSafeReleaseNULL(entries);
			IOLockUnlock(lock);
			return true;
		}
		if (maximum) {
			Target target;
			IOLockLock(lock);
			bool ok = fb && apply(fb, Key::Snapshot, 0, target);
			IOLockUnlock(lock);
			if (!ok) return false;
			OSObject *old = display->copyProperty(kIODisplayParametersKey);
			auto *dict = OSDynamicCast(OSDictionary, old);
			auto *params = dict ? OSDictionary::withDictionary(dict) : OSDictionary::withCapacity(5);
			OSSafeReleaseNULL(old);
			auto *next = OSDictionary::withCapacity(5);
			ok = params && next && put(next, "dsyp", target.power, 2) &&
			     put(next, kIODisplayBrightnessKey, target.index, 1024) &&
			     put(next, "linear-brightness", target.linear, maximum) &&
			     put(next, "brightness-probe", target.index, 1024) &&
			     put(next, "linear-brightness-probe", target.linear, maximum) &&
			     params->merge(next) && display->setProperty(kIODisplayParametersKey, params);
			if (ok) {
				IOLockLock(lock);
				OSSafeReleaseNULL(entries);
				entries = next;
				next = nullptr;
				IOLockUnlock(lock);
				display->setProperty(kIODisplayHasBacklightKey, true);
			}
			OSSafeReleaseNULL(next);
			OSSafeReleaseNULL(params);
			return ok;
		}
		uintptr_t value = 0;
		IOLockLock(lock);
		bool got = fb && fb->getAttributeForConnection(0, 'bklt', &value) == kIOReturnSuccess;
		IOLockUnlock(lock);
		if (!got) return false;
		OSObject *old = display->copyProperty(kIODisplayParametersKey);
		auto *dict = OSDynamicCast(OSDictionary, old);
		auto *params = dict ? OSDictionary::withDictionary(dict) : OSDictionary::withCapacity(1);
		OSSafeReleaseNULL(old);
		const OSSymbol *key = OSSymbol::withCString(kIODisplayBrightnessKey);
		bool ok = params && key && IODisplay::addParameter(params, key, 0, 1024) &&
		          IODisplay::setParameter(params, key, (SInt32)value);
		if (ok) ok = display->setProperty(kIODisplayParametersKey, params);
		if (ok) display->setProperty(kIODisplayHasBacklightKey, true);
		OSSafeReleaseNULL(key);
		OSSafeReleaseNULL(params);
		return ok;
	}
	bool doIntegerSet(OSDictionary *, const OSSymbol *name, UInt32 value) override {
		IOLockLock(lock);
		bool ok = fb && name && name->isEqualTo(kIODisplayParametersCommitKey);
		if (!ok && fb && name && maximum && entries) {
			Key key = Key::Snapshot;
			if (name->isEqualTo(kIODisplayBrightnessKey)) { key = Key::Brightness; gBacklight.integer.add(); }
			else if (name->isEqualTo("dsyp")) { key = Key::Power; gBacklight.dsyp.add(); }
			else if (name->isEqualTo("linear-brightness")) { key = Key::Linear; gBacklight.linear.add(); }
			else if (name->isEqualTo("brightness-probe")) key = Key::Probe;
			else if (name->isEqualTo("linear-brightness-probe")) key = Key::LinearProbe;
			const bool probe = key == Key::Probe || key == Key::LinearProbe;
			if (probe) gBacklight.probe.add();
			Target result;
			if (key != Key::Snapshot) {
				ok = apply(fb, key, value, result);
				// IODisplay may pre-fill the incoming value. Restore the committed
				// target on AUX failure, without repeating the hardware operation.
				if (!ok && !probe) apply(fb, Key::Snapshot, 0, result);
				if (ok || !probe) {
					ok = put(entries, probe ? "brightness-probe" : kIODisplayBrightnessKey, result.index) && ok;
					ok = put(entries, probe ? "linear-brightness-probe" : "linear-brightness", result.linear) && ok;
					if (key == Key::Power) ok = put(entries, "dsyp", result.power) && ok;
				}
			}
		} else if (!maximum && fb && name && name->isEqualTo(kIODisplayBrightnessKey)) {
			gBacklight.integer.add();
			ok = fb->setAttributeForConnection(0, 'bklt', value) == kIOReturnSuccess;
		}
		IOLockUnlock(lock);
		return ok;
	}
	bool applyAndSync(Key key, uint32_t value) {
		IOLockLock(lock);
		bool ok = false;
		if (fb && maximum) {
			Target result;
			ok = apply(fb, key, value, result);
			if (!ok) apply(fb, Key::Snapshot, 0, result);
			if (entries) {
				ok = put(entries, kIODisplayBrightnessKey, result.index) && ok;
				ok = put(entries, "linear-brightness", result.linear) && ok;
				if (key == Key::Power) ok = put(entries, "dsyp", result.power) && ok;
			}
		}
		IOLockUnlock(lock);
		return ok;
	}
	bool doDataSet(const OSSymbol *, OSData *) override { return false; }
	bool doUpdate() override { return true; }
};
OSDefineMetaClassAndStructors(IntelXePanelParameters, IODisplayParameterHandler)

class IntelXeFramebuffer : public IOFramebuffer {
	OSDeclareDefaultStructors(IntelXeFramebuffer)
	IOPCIDevice *fPCI = nullptr;
	bool fUma = false;
	xelife::Framebuffer fLife{};
	IOLock *fHaltLock = nullptr;  // terminal PM callbacks only, never taken by VBL or scanout
	IOBufferMemoryDescriptor *fUmaCur = nullptr, *fUmaHome = nullptr;
	IntelXePanelParameters *fParameters = nullptr;
	IOService *fBacklight = nullptr;
	bool fInternalPanel = false;
	intelxebl::Panel fPanel;
	uint32_t fBrightness = 0;
	intelxebl::Target fTarget;
	bool panelSetLocked(uint32_t raw) {
		if (fStopping || fBlanked || fSysSuspended || fRestorePending) return true;
		if (fLife.sameBootBrightness(fSuspends != 0, fPanel.active, raw, fPanel.raw,
		                             gBacklight.valid.get(), gBacklight.readback.get())) {
			__atomic_fetch_add(&fLife.brightnessReplays, 1u, __ATOMIC_RELAXED);
			return true;
		}
		return panelTransfer(false, raw);
	}
	// Handler lock (if called from IODisplay) -> display IOLock. No handler
	// callbacks or dictionary operations while the display lock is held.
	bool panelApply(intelxebl::Key key, uint32_t value, intelxebl::Target &result) {
		dispLock();
		bool ok = fTarget.apply(key, value, fPanel.maximum, result, [this](uint32_t raw) {
			if (!panelSetLocked(raw)) return false;
			fPanel.active = true;
			fPanel.raw = raw; // Effective output for blank/resume replay.
			return true;
		});
		if (ok && key != intelxebl::Key::Snapshot && key != intelxebl::Key::Probe && key != intelxebl::Key::LinearProbe) {
			fBrightness = fTarget.index;
			gBacklight.user.set(fBrightness);
			gBacklight.state.set(fTarget.power);
		}
		dispUnlock();
		return ok;
	}
	intelxebl::Metadata fHdr;
	uint8_t fRx[10] = {};
	unsigned fRxValid = 0, fPanelRetries = 0, fPanelFailures = 0, fPanelGoal = 0;
	unsigned fSleepEpoch = 0, fMeasuredUs = 0, fStamp = 0;
	void notePeriod(unsigned stamp) {
		const unsigned delta = stamp - fStamp;
		fStamp = stamp;
		if (delta >= 4000 && delta <= 25000) {
			__atomic_store_n(&fMeasuredUs, delta, __ATOMIC_RELAXED);
			if (__atomic_load_n(&fAfterUs, __ATOMIC_RELAXED) == ~0u) __atomic_store_n(&fAfterUs, delta, __ATOMIC_RELAXED);
		}
	}
	unsigned fWakeReason = 0, fBeforeUs = 0, fAfterUs = 0, fBeforeGamma = 0, fBeforeCsc = 0, fBeforeColor = 0;
	volatile bool fRestorePending = false;
	bool fGuardRetry = false;
	bool fBeforeLut = false, fEdidPeak = false, fTen = false, fPlaneTen = false;
	bool fPanelVrr = false, fVrrArming = false, fVrrKeepTg = false;
	using Trace = xepanel::VrrTrace;
	Trace fVrrTrace{}; // fFlipLock, including IRQ and sysctl copy
	static uint64_t traceUs() {
		uint64_t ns;
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		return ns / 1000;
	}
	void sampleVrr(Trace::Stage stage, uint32_t irq = 0) {
		if (!fUma || fVrrTrace.has(stage)) return;
		const int p = fPipe;
		const uint32_t plane = 0x70240u + (uint32_t)p * 0x1000u;
		fVrrTrace.record(stage, {traceUs(), (uint32_t)p, rd(VTOTAL(p)), rd(VBLANK(p)), rd(VSYNC(p)),
		    rd(TRANS_VRR_VSYNC(p)), rd(TRANS_SET_CONTEXT_LATENCY(p)), rd(WM_LINETIME(p)), rd(plane), rd(plane + 0x3c),
		    rd(TRANS_VRR_CTL(p)), rd(TRANS_VRR_VMIN(p)), rd(TRANS_VRR_VMAX(p)), rd(TRANS_VRR_FLIPLINE(p)),
		    rd(TRANS_PUSH(p)), rd(TRANS_VRR_STATUS(p)), rd(TRANS_VRR_STATUS(p) + 0x10), rd(PIPEDSL(p)),
		    rd(FRMTMSTMP(p)), stage == Trace::FirstIrq ? irq : rd(DE_PIPE_IIR(p))});
	}
	unsigned fVrrFailures = 0, fVrrRollbackFailures = 0, fProbedLo = 0, fProbedHi = 0;
	const char *fVrrReason = "unprobed";
	xepanel::Timing fNativeRange;
	// Only the sleepable display owner may touch the eDP AUX channel.
	int fDpcd107 = -1; // last verified UMA read, invalidated by writes and sleep
	int vrrAux(uint32_t addr, uint8_t *value, bool write) {
		if (!fUma) return dpcd(addr, value, 1, write);
		if (!fInternalPanel || !fAux || !fRegs || fRestorePending || addr != DP_DOWNSPREAD_CTRL) return -1;
		if (!psrBusReadyLocked("vrr-aux")) return -1;
		uint32_t ctl = rd(fAux);
		if (ctl == ~0u) return -1;
		if (!(ctl & AUX_POWER_REQUEST)) { wr(fAux, ctl | AUX_POWER_REQUEST); IODelay(1200); }
		int result = dpcdAt(fAux, addr, value, 1, write);
		fDpcd107 = (result || write) ? -1 : *value;
		if (!(ctl & AUX_POWER_REQUEST)) wr(fAux, rd(fAux) & ~AUX_POWER_REQUEST);
		return result;
	}
	xepanel::VrrRollback fRollback;
	bool restoreMsa() {
		if (!fUma) {
			if (!fVrrSaved || (fMsaBoot & DP_MSA_TIMING_PAR_IGNORE_EN)) return true;
			uint8_t ds = 0;
			if (!dpcd(DP_DOWNSPREAD_CTRL, &ds, 1, false) && (ds & DP_MSA_TIMING_PAR_IGNORE_EN)) {
				ds &= (uint8_t)~DP_MSA_TIMING_PAR_IGNORE_EN;
				(void)dpcd(DP_DOWNSPREAD_CTRL, &ds, 1, true);
			}
			return true;
		}
		if (!fRollback.pending) return false;
		return xepanel::restoreMsaBits(DP_MSA_TIMING_PAR_IGNORE_EN, fRollback.boot, [this](uint8_t &ds, bool write) {
			return !vrrAux(DP_DOWNSPREAD_CTRL, &ds, write);
		});
	}
	bool panelRestore(uint32_t goal) {
		fPanelGoal = goal;
		for (int attempt = 0; attempt < 3; ++attempt) {
			if (attempt) { ++fPanelRetries; IOSleep(2); }
			if (panelTransfer(false, goal) && gBacklight.valid.get() && gBacklight.readback.get() == goal) return true;
		}
		++fPanelFailures;
		return false;
	}
	bool panelTransfer(bool probe, uint32_t raw) {
		if (!probe) { fPanelGoal = raw; gBacklight.valid.set(0); }
		// Public writes defer while pending. Only the locked resume commit may replay brightness.
		if (fSysSuspended || !fAux || !fUma || !fRegs) return false;
		const bool rearm = fPsrState.active;
		if (!psrBusReadyLocked("backlight")) return false;
		const uint32_t ctl = rd(fAux);
		if (ctl == ~0u) return false;
		if (!(ctl & AUX_POWER_REQUEST)) { wr(fAux, ctl | AUX_POWER_REQUEST); IODelay(1200); }
		auto aux = [this](uint32_t a, uint8_t *b, uint32_t n, bool w) {
			bool done = !dpcdAt(fAux, a, b, n, w);
			if (w) (done ? gBacklight.writes : gBacklight.failed).add();
			return done;
		};
		if (probe) {
			const uint16_t addresses[] = {1, 2, 5, 7, 0x70, 0x71, 0x60, 0x90, 0x340, 0x344};
			fRxValid = 0;
			for (unsigned i = 0; i < sizeof fRx; ++i)
				if (aux(addresses[i], &fRx[i], 1, false)) fRxValid |= 1u << i;
			fHdr = intelxebl::metadata(fEdid, fEdidLen);
		}
		bool ok = probe ? fPanel.probe(aux, fHdr.cap(fEdidPeak)) : fPanel.write(aux, raw);
		if (probe && ok && fPanel.intel && fPanel.maximum > fHdr.cap(fEdidPeak)) {
			// Keep the boot value in readback only. Do not raise the write ceiling.
			fPanel.maximum = fPanel.raw = fHdr.cap(fEdidPeak);
		}
		if (ok && !probe) gBacklight.last.set(raw);
		// Sample before giving AUX power back. A read fault does not undo a write.
		uint32_t actual = 0;
		bool valid = ok && fPanel.readLevel(aux, actual);
		if (valid) gBacklight.readback.set(actual);
		gBacklight.valid.set(valid);
		if (!(ctl & AUX_POWER_REQUEST)) wr(fAux, rd(fAux) & ~AUX_POWER_REQUEST);
		if (ok && rearm) psrSyncLocked("backlight");
		return ok;
	}
	void panelInit() {
		if (!fDispLock || fAuxPort != 0) return;
		fInternalPanel = intelxebl::internalPanel(fUma, fAuxPort, panelTransfer(true, 0));
		if (!fInternalPanel) return;
		fBrightness = intelxebl::slider(fPanel.raw, fPanel.maximum);
		fTarget.index = fBrightness;
		fTarget.linear = fPanel.raw;
		fTarget.power = 2;
		gBacklight.maximum.set(fPanel.maximum);
		gBacklight.state.set(fTarget.power);
		gBacklight.user.set(fBrightness);
		// Keep IntelXePanelParameters on every MTL internal panel so PNLF
		// rollback boots preserve the 0..1024 handler instead of falling back
		// to AppleIntelPanelA's raw table values. Only publish our native
		// "backlight" service (and enable getAppleSense) when PNLF is absent.
		fParameters = new IntelXePanelParameters;
		if (fParameters) {
			fParameters->fb = this;
			if (!fParameters->init() || !fParameters->attach(this)) OSSafeReleaseNULL(fParameters);
		}
		auto *match = IOService::nameMatching("backlight");
		if (!match) return;
		OSIterator *services = IOService::getMatchingServices(match);
		match->release();
		// Mirror IOFramebuffer::open: no iterator or no first object means absent.
		bool present = services && services->getNextObject();
		OSSafeReleaseNULL(services);
		if (!intelxebl::publishBacklight(fInternalPanel, present, fParameters != nullptr)) return;
		// open() caches nameMatching("backlight") globally. Register before
		// IOFramebuffer::start publishes us. A plain service cannot match
		// AppleIntelPanelA's IOACPIPlatformDevice personality.
		IOService *marker = new IOService;
		if (!marker) return;
		if (!marker->init() || !marker->attach(this)) { marker->release(); return; }
		marker->setName("backlight");
		fBacklight = marker;
		fTarget.index = fBrightness = intelxebl::nativeIndex(fPanel.raw, fPanel.maximum);
		gBacklight.user.set(fBrightness);
		fParameters->apply = [](IOFramebuffer *fb, intelxebl::Key key, uint32_t value, intelxebl::Target &result) {
			if (key == intelxebl::Key::Brightness) gBacklight.requested.set(value);
			return static_cast<IntelXeFramebuffer *>(fb)->panelApply(key, value, result);
		};
		fParameters->maximum = fPanel.maximum;
		marker->registerService(kIOServiceSynchronous);
		gBacklight.published.set(1);
	}
	bool fDmcOptIn = false;
	xedmc::State fDmcState = {};
	bool fPsrOptIn = false;
	bool fPsrReady = false;
	bool fPsrAuxPowerOwned = false;
	uint32_t fPsrAux = 0;
	volatile unsigned fPsrActive = 0; // version published to the cursor and VBL paths
	volatile bool fPsrIdleRecorded = false;
	xepsr::Caps fPsrCaps = {};
	xepower::State fPsrState = {};
	volatile uint32_t fPsrIdleSamples = 0;
	volatile uint32_t fPsrExits = 0;
	static void psrWaitUs(uint32_t us) {
		if (us < 1000u) IODelay(us);
		else IOSleep((us + 999u) / 1000u);
	}
	bool psrVrrBusyLocked() const {
		if (!fUma || !fRegs || fPipe != 0) return true;
		return xepsr::isVrrBusy(fVrrOn, fVrrArming, fRollback.pending,
		                        rd(TRANS_VRR_CTL(0)), rd(TRANS_VRR_STATUS(0)));
	}
	uint32_t psrVblankUs() const {
		const uint64_t pclk = fPclkCur ? fPclkCur : fPclk;
		const uint32_t vt = fModeVT ? fModeVT : fVT;
		if (!pclk || !fHT || vt <= fHeight) return 0;
		return (uint32_t)((uint64_t)(vt - fHeight) * fHT * 1000000ull / pclk);
	}
	struct PsrIo {
		IntelXeFramebuffer &fb;
		uint32_t auxReg() const { return fb.fAux ? fb.fAux : fb.fPsrAux; }
		uint32_t read(uint32_t r) const { return fb.rd(r); }
		void write(uint32_t r, uint32_t v) { fb.wr(r, v); }
		void delay(uint32_t us) { psrWaitUs(us); }
		bool vrrBusy() const { return fb.psrVrrBusyLocked(); }
		bool readAux(uint32_t a, uint8_t *p, uint32_t n) { return transfer(a, p, n, false); }
		bool writeAux(uint32_t a, uint8_t v) { return transfer(a, &v, 1, true); }
		// One power-up per transaction, including readbacks. Ownership persists on
		// IntelXeFramebuffer until release is verified so failed cleanup retries before DC.
		bool transfer(uint32_t addr, uint8_t *p, uint32_t n, bool writeData) {
			const uint32_t aux = auxReg();
			if (!fb.fUma || !fb.fPsrOptIn || fb.fPipe != 0 || fb.fAuxPort != 0 ||
			    !aux || !fb.fRegs || fb.fSysSuspended || !xepower::busIdle(*this)) return false;
			const uint32_t ctl = read(aux);
			if (ctl == ~0u) return false;
			if (!(ctl & AUX_POWER_REQUEST)) {
				write(aux, ctl | AUX_POWER_REQUEST);
				fb.fPsrAuxPowerOwned = true;
				IODelay(1200);
			}
			return fb.dpcdAt(aux, addr, p, n, writeData) == 0;
		}
		bool finishAux() {
			if (!fb.fPsrAuxPowerOwned) return true;
			const uint32_t aux = auxReg();
			if (!aux || !fb.fRegs || fb.fSysSuspended) return false;
			const uint32_t now = read(aux);
			if (now == ~0u) return false;
			write(aux, now & ~AUX_POWER_REQUEST);
			if (read(aux) & AUX_POWER_REQUEST) return false;
			fb.fPsrAuxPowerOwned = false;
			return true;
		}
		~PsrIo() { (void)finishAux(); }
	};
	void dmcInitStateLocked() {
		if (!fUma) return;
		fDmcState.enabled = fDmcOptIn;
		fDmcState.embedded = kMtlDmcFwEmbedded;
		if (!fDmcOptIn) {
			fDmcState.failReason = xedmc::FailReason::NotEnabled;
			if (kMtlDmcFwEmbedded && kMtlDmcFwSize) {
				xedmc::Parsed parsed = {};
				xedmc::State probe = fDmcState;
				if (xedmc::parse(kMtlDmcFw, kMtlDmcFwSize, xedmc::kWildcard, xedmc::kWildcard, parsed, probe)) {
					fDmcState.version = probe.version;
					fDmcState.date = probe.date;
					fDmcState.mainSize = probe.mainSize;
					fDmcState.pipeASize = probe.pipeASize;
					fDmcState.mainHandlers = probe.mainHandlers;
					fDmcState.pipeAHandlers = probe.pipeAHandlers;
					fDmcState.handlers = probe.handlers;
					fDmcState.mainStartMmio = probe.mainStartMmio;
					fDmcState.pipeAStartMmio = probe.pipeAStartMmio;
					fDmcState.payloadDigest = probe.payloadDigest;
					fDmcState.parsed = true;
				}
			}
			return;
		}
	}
	bool dmcLoadLocked(const char *why) {
		if (!fUma || !fRegs || fStopping || fSysSuspended) return false;
		fDmcState.loaded = false;
		if (!psrBusReadyLocked("dmc-load")) {
			fDmcState.failReason = xedmc::FailReason::HardwareInaccessible;
			++fDmcState.failures;
			return false;
		}
		fDmcState.enabled = fDmcOptIn;
		fDmcState.embedded = kMtlDmcFwEmbedded;
		if (!fDmcOptIn) {
			fDmcState.failReason = xedmc::FailReason::NotEnabled;
			return false;
		}
		if (!kMtlDmcFwEmbedded || !kMtlDmcFwSize) {
			fDmcState.loaded = false;
			fDmcState.failReason = xedmc::FailReason::NoFirmware;
			++fDmcState.failures;
			FBLOG("dmc (%s): skipped, mtl_dmc.bin not embedded", why);
			return false;
		}
		if (rd(0x46070) == ~0u) {
			fDmcState.loaded = false;
			fDmcState.failReason = xedmc::FailReason::HardwareInaccessible;
			++fDmcState.failures;
			FBLOG("dmc (%s): hardware inaccessible", why);
			return false;
		}
		xedmc::Parsed parsed = {};
		if (!xedmc::parse(kMtlDmcFw, kMtlDmcFwSize, xedmc::kWildcard, xedmc::kWildcard, parsed, fDmcState)) {
			++fDmcState.failures;
			FBLOG("dmc (%s): parse failed reason=%s", why, xedmc::failReasonName(fDmcState.failReason));
			return false;
		}
		// Wa_16015201720: disable Pipe DMC clock gating before loading MTL DMC SRAM.
		if (!xedmc::applyWa16015201720([this](uint32_t off) { return rd(off); },
		                               [this](uint32_t off, uint32_t val) { wr(off, val); })) {
			fDmcState.loaded = false;
			fDmcState.failReason = xedmc::FailReason::HardwareInaccessible;
			++fDmcState.failures;
			FBLOG("dmc (%s): Wa_16015201720 hardware inaccessible", why);
			return false;
		}
		const bool ok = xedmc::load(parsed, fDmcState, [this](uint32_t off, uint32_t val) { wr(off, val); });
		FBLOG("dmc (%s): %s ver=%u.%u main=%uB pipeA=%uB handlers=%u writes=%u reason=%s",
		    why, ok ? "loaded" : "failed", fDmcState.versionMajor(), fDmcState.versionMinor(),
		    fDmcState.mainSize, fDmcState.pipeASize, fDmcState.handlers, fDmcState.writesIssued,
		    xedmc::failReasonName(fDmcState.failReason));
		return ok;
	}
	void psrProbeCapsLocked() {
		if (!fUma) return;
		fPsrState.optInEnabled = fPsrOptIn;
		const bool v070 = (fRxValid & (1u << 4)) != 0;
		const bool v071 = (fRxValid & (1u << 5)) != 0;
		fPsrCaps = xepsr::parseCaps(fRx[4], fRx[5], v070, v071);
		if (!fPsrOptIn) fPsrState.lastReason = xepsr::Reason::OptInDisabled;
		if (fPsrState.req.psr == 2 && fInternalPanel && !fPsrState.cleanup) {
			PsrIo io{*this};
			fPsrState.sink = xepower::probe(io, fPsrCaps);
		}
	}
	void publishPsrLocked(unsigned version) {
		// Drain an in-flight cursor nudge before restoring MAN_TRK. Never
		// hold the cursor spin lock over an AUX transfer or an exit wait.
		if (fCurLock) IOSimpleLockLock(fCurLock);
		__atomic_store_n(&fPsrActive, version, __ATOMIC_RELEASE);
		__atomic_store_n(&fPsrIdleRecorded, false, __ATOMIC_RELEASE);
		if (fCurLock) IOSimpleLockUnlock(fCurLock);
	}
	bool psrTakeoverLocked() {
		if (!fPsrOptIn) return true;
		PsrIo io{*this};
		publishPsrLocked(0);
		return xepower::quiesce(io, fPsrState, true);
	}
	bool psrDisableLocked(const char *why) {
		if (!fPsrOptIn || !fPsrState.engaged()) return true;
		if (!fRegs || fSysSuspended) return false;
		publishPsrLocked(0);
		PsrIo io{*this};
		const bool ok = xepower::quiesce(io, fPsrState);
		if (!ok || fPsrLogs++ < 8)
			FBLOG("psr (%s): disabled ok=%u reason=%s status=0x%08x timeouts=%u",
			    why, ok, xepsr::reasonName(fPsrState.lastReason), fPsrState.lastStatus, fPsrState.exitTimeouts);
		return ok;
	}
	bool psrBusReadyLocked(const char *why) {
		if (!fUma || !fPsrOptIn) return true;
		if (!psrDisableLocked(why)) return false;
		PsrIo io{*this};
		return io.finishAux() && xepower::busIdle(io);
	}
	void psrSyncLocked(const char *why) {
		if (!fPsrOptIn || !fPsrReady || !fRegs || fStopping || fSysSuspended || fRestorePending) return;
		const xepower::Mode mode = {fWidth, fHeight, fHT, psrVblankUs(), fPclkCur ? fPclkCur : fPclk,
		    fInternalPanel, xepower::edo142(fEdid, fEdidLen), fDmcState.loaded,
		    fBlanked || fDpmsDown || fPipeB >= 0 || fTile4Faulted};
		PsrIo io{*this};
		if (fPsrState.engaged()) publishPsrLocked(0);
		const bool ok = xepower::sync(io, fPsrState, fPsrCaps, mode);
		if (ok && fPsrState.active) publishPsrLocked(fPsrState.psr2Active ? 2u : 1u);
		if (fPsrLogs++ < 8 || fPsrState.cleanup)
			FBLOG("psr (%s): active=%u psr2=%u dc=%u ctl=0x%08x dpcd170=0x%02x reason=%s",
			    why, fPsrState.active, fPsrState.psr2Active, fPsrState.dc, fPsrState.lastCtl,
			    fPsrState.lastDpcd170, xepsr::reasonName(fPsrState.lastReason));
	}
	void psrNotifyActivity() {
		const unsigned version = __atomic_load_n(&fPsrActive, __ATOMIC_ACQUIRE);
		if (!version || !fRegs) return;
		__atomic_store_n(&fPsrIdleRecorded, false, __ATOMIC_RELEASE);
		PsrIo io{*this};
		if (xepower::activity(io, version)) __atomic_fetch_add(&fPsrExits, 1u, __ATOMIC_RELAXED);
	}
	bool psrHwIdle() const {
		if (!fUma || fPipe != 0 || !fRegs || fSysSuspended || !__atomic_load_n(&fPsrActive, __ATOMIC_ACQUIRE))
			return false;
		return xepsr::isIdleFromHardware(rd(xepsr::EDP_PSR_CTL(0)), rd(xepsr::EDP_PSR_STATUS(0)),
		                                 rd(xepsr::EDP_PSR2_CTL(0)), rd(xepsr::EDP_PSR2_STATUS(0)));
	}
	void panelStop() {
		if (fBacklight) {
			// IOKit finalization detaches the registered child from its provider.
			if (!fBacklight->isInactive()) fBacklight->terminate(kIOServiceRequired);
			OSSafeReleaseNULL(fBacklight);
			gBacklight.published.set(0);
		}
		if (!fParameters) return;
		fParameters->detachFb();
		fParameters->detach(this);
		OSSafeReleaseNULL(fParameters);
	}
	bool systemMap(IOBufferMemoryDescriptor *mem = nullptr, uint32_t at = 0, bool install = false) {
		return fIntelXe && fIntelXe->callPlatformFunction("intelxeDisplaySystem", false, mem,
		       (void *)(uintptr_t)at, install ? this : nullptr, nullptr) == kIOReturnSuccess;
	}
	bool systemAlloc(uint32_t at, uint32_t bytes, IOBufferMemoryDescriptor *&mem, IOMemoryMap *&map) {
		mem = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryKernelUserShared, bytes, 4096);
		if (!mem) return false;
		bzero(mem->getBytesNoCopy(), bytes);
		if (!systemMap(mem, at, true)) { OSSafeReleaseNULL(mem); return false; }
		map = mem->map(kIOMapWriteCombineCache);
		if (map) return true;
		systemFree(mem, at);
		return false;
	}
	void systemFree(IOBufferMemoryDescriptor *&mem, uint32_t at) {
		if (mem && systemMap(mem, at)) OSSafeReleaseNULL(mem);
	}

	IOMemoryMap *fMMIO = nullptr;
	IOMemoryMap *fSurfMap = nullptr;
	void mapFirmwareSurface() {
		if (IODeviceMemory *sm = IODeviceMemory::withRange(fSurfPhys, (IOPhysicalLength)fRowBytes * fHeight)) {
			fSurfMap = sm->map(kIOMapWriteCombineCache); sm->release();
		}
	}
	// the HiDPI home surface (kHomeGgtt): in use while a mode larger than the panel is set
	bool fHomeBig = false;
	int fHomeOwned = -1;              // kHomeGgtt reserved in IntelXe.kext's GGTT allocator (ggttReserve)
	void *fHomeBo = nullptr;          // its display buffer's cookie ("intelxeDispVramFree")
	uint64_t fHomeDpa = 0;
	IOMemoryMap *fHomeMap = nullptr;
	uint32_t fCdclkKhz = 0;           // the display clock as the firmware set it (CDCLK_CTL): scaled timings' pixel rate
	bool fScalerPublished = false;
	volatile SInt64 fUmaDescAllocs = 0, fUmaDescFrees = 0, fUmaDescActiveBytes = 0;
	volatile SInt64 fVramCookieGen = 0;
	uint64_t nextVramCookie() {
		uint64_t cookie;
		do { cookie = (uint64_t)OSIncrementAtomic64(&fVramCookieGen) + 1; } while (!cookie);
		return cookie;
	}
	volatile SInt64 fVramBytes = 0;   // active system memory handed out by nvAllocVram
	IOLock *fVramPoolLock = nullptr;  // leaf lock guarding fVramPool (never held across alloc/bzero/complete/release)
	intelxevram::Pool fVramPool = {};
	static void vramReleaseHandles(void *const *handles, size_t n) {
		for (size_t i = 0; i < n; i++) {
			if (IOBufferMemoryDescriptor *b = (IOBufferMemoryDescriptor *)handles[i]) {
				b->complete();
				b->release();
			}
		}
	}
	bool vramAllocFresh(uint64_t len, intelxevram::Entry &out) {
		out = {};
		IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
			kIODirectionInOut | kIOMemoryPhysicallyContiguous, (mach_vm_size_t)len, 0x0000FFFFFFFFF000ull);
		if (!b) return false;
		if (b->prepare() != kIOReturnSuccess) { b->release(); return false; }
		void *kva = b->getBytesNoCopy();
		const IOPhysicalAddress phys = b->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
		const uint64_t actualLen = (uint64_t)b->getLength();
		if (!kva || !phys || actualLen < len) {
			b->complete();
			b->release();
			return false;
		}
		out.handle = b; out.kva = kva; out.phys = (uint64_t)phys; out.len = actualLen;
		return true;
	}
	void vramPoolCloseAndDrain() {
		void *drained[intelxevram::kMaxEntries];
		size_t n = 0;
		if (fVramPoolLock) IOLockLock(fVramPoolLock);
		n = fVramPool.closeAndDrain(drained, intelxevram::kMaxEntries);
		if (fVramPoolLock) IOLockUnlock(fVramPoolLock);
		vramReleaseHandles(drained, n);
	}
	void vramPoolPrewarm() {
		if (!fVramPoolLock) return;
		intelxevram::PrewarmSizer sizer;
		dispLock();
		if (fRowBytes && fHeight && (uint64_t)fRowBytes <= UINT64_MAX / fHeight)
			sizer.considerBytes((uint64_t)fRowBytes * fHeight);
		for (int i = 0; i < fNumModes; i++)
			sizer.considerCanvas(fModes[i].w, fModes[i].h, 4);
		dispUnlock();
		const intelxevram::PrewarmPlan plan = sizer.finish();
		if (!plan.count || !plan.len) return;
		size_t ok = 0;
		for (size_t i = 0; i < plan.count; i++) {
			intelxevram::Entry e;
			if (!vramAllocFresh(plan.len, e)) {
				IOLockLock(fVramPoolLock);
				fVramPool.stats.prewarmFailed++;
				IOLockUnlock(fVramPoolLock);
				break;
			}
			void *evicted[intelxevram::kMaxEntries];
			size_t nEvicted = 0;
			IOLockLock(fVramPoolLock);
			const auto st = fVramPool.put(e, evicted, intelxevram::kMaxEntries, nEvicted, true);
			IOLockUnlock(fVramPoolLock);
			vramReleaseHandles(evicted, nEvicted);
			if (st == intelxevram::PutStatus::kCached) ok++;
			else if (st == intelxevram::PutStatus::kRejected) vramReleaseHandles(&e.handle, 1);
		}
		if (ok) FBLOG("vram pool: prewarmed %zu x %llu bytes", ok, (unsigned long long)plan.len);
		else FBLOG("vram pool: prewarm %zu x %llu bytes unavailable (falling back to on-demand)", plan.count, (unsigned long long)plan.len);
	}
public:
	int vramPoolInfo(char *buf, size_t cap) {
		intelxevram::Stats st = {};
		if (fVramPoolLock) {
			IOLockLock(fVramPoolLock);
			st = fVramPool.snapshot();
			IOLockUnlock(fVramPoolLock);
		}
		const int64_t active = (int64_t)OSAddAtomic64(0, &fVramBytes);
		int n = intelxevram::formatStats(buf, cap, st, active);
		if (n < 0 || (size_t)n >= cap) return n;
		if (n && buf[n - 1] == '\n') --n;
		return n + snprintf(buf + n, cap - (size_t)n, " uma_discrete=%d desc_allocs=%lld desc_frees=%lld desc_active_bytes=%lld",
			(int)(fUma && gUmaDiscrete), (long long)OSAddAtomic64(0, &fUmaDescAllocs),
			(long long)OSAddAtomic64(0, &fUmaDescFrees), (long long)OSAddAtomic64(0, &fUmaDescActiveBytes));
	}
protected:
	// WindowServer paces a display on its VBL interrupt; until the pipe's vblank interrupt is wired, a timer at the
	// measured refresh stands in (NMIntelFB, NVRMFB's fallback)
	struct Irq { IOFBInterruptProc proc = nullptr; OSObject *target = nullptr; void *ref = nullptr; };
	// VBL has several clients: IOFramebuffer itself and the accelerator's display pipe (IOAccelDisplayPipe, whose
	// events CoreDisplay waits on). One slot let the later registration silently replace the earlier one.
	static constexpr int kVblSlots = 4;
	Irq fVbl[kVblSlots], fConnect;
	volatile bool fVblOn[kVblSlots] = {};
	thread_call_t fVblTimer = nullptr;
	thread_call_t fReplug = nullptr;  // the panel's port came back: retrain (IntelXeLink), off the VBL thread
	// Display interrupts through IntelXe.kext ("intelxeDisplayIrq"): the vblank interrupt wakes the VBL thread call at the
	// start of vblank (flip-done, VBL clients), hotplug comes from the SDE interrupt. The timer then only runs the VRR
	// tick, LFC and a fallback wake 1.5 ms after an expected vblank; if vblank interrupts stop, polling takes over.
	volatile bool fIrqOn = false;
	// Hotplug, interrupt driven (v10f): irqHandle decodes the SDE pins and their long/short status, counts storms and
	// queues fHpdCall; hpdWork does what intel_dp_hpd_pulse does for the panel's port (long: detect + link check,
	// short: the sink's IRQ_HPD vectors + link check), off every interrupt and VBL thread. Polling (pollHpd from the VBL
	// thread) only without the display interrupt or for a pin masked after a storm.
	bool fSdeSaved = false;
	uint32_t fSdeImrBoot = 0, fSdeIerBoot = 0;
	volatile UInt32 fHpdLong = 0, fHpdShort = 0;   // SDE pin bits with a pulse not yet handled
	thread_call_t fHpdCall = nullptr, fHpdReenableCall = nullptr;
	IOSimpleLock *fHpdImrLock = nullptr;           // SDEIMR read-modify-write (interrupt thread vs. re-enable)
	uint32_t fHpdPin = 0;                          // the SDE bit of the panel's port (TRANS_DDI_FUNC_CTL at start)
	volatile uint32_t fHpdStormMask = 0;           // pins masked after a storm: polled until fHpdReenableCall
	uint64_t fHpdStormT0[32] = {}; int fHpdStormCount[32] = {};
	uint32_t fHpdLongs = 0, fHpdShorts = 0, fHpdStorms = 0, fHpdRetrains = 0, fHpdRetrainFails = 0, fHpdEsi = 0;
	uint32_t fHpdFailStreak = 0;                   // retrains failed in a row: 3 stop short-pulse retrains (link.retrain_disabled)
	bool hpdOutputDown() const { return fSysSuspended || fDpmsDown || (gDpms && fBlanked); }
	uint32_t fShpdFilterBoot = ~0u;               // the firmware's SHPD_FILTER_CNT, put back at stop
	// v10i: the hotplug detection enables (SHOTPLUG_CTL_TC/_DDI enable bit 3 of each pin nibble) and SOUTH_CHICKEN1 as
	// the firmware left them at the first registration. D3cold clears them (after the 14:49 wake SHOTPLUG_CTL_TC read 0
	// and the hotplug interrupt came back with no pin); Linux programs them again on every resume (intel_hpd_init ->
	// xelpdp_hpd_irq_setup -> mtp_hpd_irq_setup: mtp_ddi/tc_hpd_detection_setup).
	uint32_t fHpdEnTc = 0, fHpdEnDdi = 0, fSouthChicken1Boot = 0; bool fHpdEnSaved = false;
	uint8_t fSinkCount = 0xFF;                     // DP_SINK_COUNT of a branch device (0xFF: not read / no branch)
	char fHpdLast[160] = "none";
	static void hpdFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->hpdWork(); }
	static void hpdReenableFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->hpdReenable(); }
	void hpdIrq(uint32_t pins, uint32_t longs);
	void hpdWork();
	void hpdReenable();
	bool hpdLinkOk(bool *checked);
	int hpdRetrain(const char *why);
	void hpdShortPulse();
	// edidhpd: Linux's full detection for the panel's port (intel_dp_detect: DPCD, link state, EDID; IntelXeEdidHpd.h)
	// after a long pulse, a short pulse that wants it, a polled replug, and its retries (intel_ddi_hotplug: 5 x 1 s on a
	// TC port). A changed EDID (two complete identical reads that differ from the one in use) rebuilds the mode list,
	// the EDID handed to IODisplay and IOFBTimingRange inside IOGraphics' gates, and raises the connect interrupt.
	// fEdidLock serializes detections (the hotplug work, the retries, debug.intelxefb_edid_reprobe) and is held for the
	// whole of one; order: fEdidLock -> IOGraphics' gates -> fDispLock.
	IOLock *fEdidLock = nullptr;
	thread_call_t fEdidRetryCall = nullptr;
	volatile bool fEdidStopping = false;
	volatile SInt32 fEdidRetriesLeft = 0, fEdidRetryNo = 0;
	uint32_t fEdidChecks = 0, fEdidChanges = 0, fEdidFails = 0, fEdidUnstable = 0, fEdidNotifies = 0, fEdidD0Writes = 0;
	char fEdidLast[200] = "none";
	char fSinkLast[160] = "none";               // the sink's DPCD state at the last detection (black-panel diagnostic)
	uint8_t fEdidRd1[kEdidMax], fEdidRd2[kEdidMax];   // the two re-reads (under fEdidLock)
	struct SinkDiag { bool ok; uint8_t rev, dsp, bw, lanes, sinkCount, st[4], power; };
	// edidhpd, late AUX: the monitor was off when the driver started (no AUX answered, the fixed mode table). The port's
	// own AUX channel (fAuxPort, from TRANS_DDI_FUNC_CTL) is tried again at each detection until the sink answers.
	int fAuxPort = -1;
	uint32_t fAuxLateTries = 0;
	int fVrrBoot = -1;               // boot-arg intelxefb_vrr at start (applied once VRR caps are known, also late)
	bool auxLateLocked(const char *why);
	void sinkDiagLocked(SinkDiag *d);
	const char *detectSkip() const;
	void detectLocked(const char *why, bool longPulse);
	void hpdDetect(const char *why, bool longPulse);
	static void edidRetryFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->edidRetry(); }
	void edidRetry();
	void edidRetriesArm(const char *why);
	int edidRecheckLocked(const char *why);   // caller holds fEdidLock; returns an intelxehpd::Verdict, or -1 (not applied)
	struct EdidApply { IntelXeFramebuffer *fb; const uint8_t *edid; uint32_t len; intelxeedid::Result *parse; bool done; };
	static void edidApplyGated(IntelXeFramebuffer *me, intptr_t arg);
	IOService *fIntelXe = nullptr;
	volatile uint32_t fIrqVbl = 0, fIrqUnderruns = 0, fIrqHpd = 0, fIrqCalls = 0;   // written on IntelXe's interrupt thread
	uint32_t fIrqVblLast = 0, fIrqMiss = 0;
	// debug.intelxefb_pacing (IntelXeFBPacing.h): vblank interrupts per pipe (every pipe whose IIR shows PIPE_VBLANK, not
	// only this one's), VBL thread runs and the interrupt's kicks of it, calls per VBL client, when the VBL clients and
	// the flip completions came after the start of vblank, the falls back to polling; a baseline of the counters at
	// start and at the end of every resume, so a report reads them "since the wake"
	volatile uint32_t fIrqVblPipe[intelxepace::kPipes] = {}, fIrqKicks = 0;
	uint32_t fVblRuns = 0, fVblCalls[intelxepace::kSlots] = {};
	intelxepace::CallbackLatency fLatCb = {};
	intelxepace::Lat fLatFlip = {};
	uint32_t fIrqFallbacks = 0;
	uint64_t fIrqFallbackAt = 0;
	intelxepace::Wake fVblWake = {};   // fFlipLock, including both thread_call_enter variants
	// Only the serialized MTL VBL worker writes/reads these between dispatch and client entry.
	uint64_t fVblStarted = 0;
	uint32_t fVblQueueUs = 0;
	bool fVblFromIrq = false;
	uint32_t fVblmWrites = 0, fVblm = 0;
	intelxepace::Counters fPaceBase = {};
	const char *fPaceBaseWhy = "start";
	void paceCounters(intelxepace::Counters &c) const;
	void paceBaseline(const char *why);
	void vblCallClients(bool hardware = true) {
		// Keep the stamp of the frame we are delivering. Reading the next
		// FRMTMSTMP here would hide a callback delayed across a frame boundary.
		const uint32_t since = !fVblLocked ? ~0u : fUma
		    ? intelxepace::sinceStamp(fLastVblUs, usNow(), fFrameNs) : usSinceVblank();
		const uint64_t entered = fUma ? mach_absolute_time() : 0;
		bool delivered = false;
		for (int i = 0; i < kVblSlots && !fStopping; i++)
			if (fVbl[i].proc && fVblOn[i]) { delivered = true; fVblCalls[i]++; fVbl[i].proc(fVbl[i].target, fVbl[i].ref); }
		if (fUma) {
			uint64_t ns = 0;
			absolutetime_to_nanoseconds(entered - fVblStarted, &ns);
			IOSimpleLockLock(fFlipLock);
			fLatCb.record(since, delivered, hardware, fVblFromIrq, fVblQueueUs, (uint32_t)(ns / 1000));
			IOSimpleLockUnlock(fFlipLock);
		} else if (since != ~0u) fLatCb.add(since);
	}
	static void irqThunk(void *ctx, uint32_t master) { ((IntelXeFramebuffer *)ctx)->irqHandle(master); }
	void irqHandle(uint32_t master);
	bool irqRegister(bool on);
	IOService *intelxe() {
		if (!fIntelXe)
			if (OSDictionary *m = IOService::serviceMatching("IntelXe")) {
				if (OSIterator *it = IOService::getMatchingServices(m)) {
					if ((fIntelXe = OSDynamicCast(IOService, it->getNextObject()))) fIntelXe->retain();
					it->release();
				}
				m->release();
			}
		return fIntelXe;
	}
	// GGTT ranges IntelXeFB writes PTEs in, registered with IntelXe.kext's range allocator ("intelxeGgttAlloc", fixed address)
	// so nothing else is ever given them: the scan-out slot window, the cursor window and the firmware's surface.
	// 1 = reserved, 0 = IntelXe.kext has no allocator (older kext: as before), -1 = taken by someone else.
	uint32_t fGgttHeld[4] = {}; int fNumGgttHeld = 0;
	int ggttReserve(uint32_t ggtt, uint64_t size, const char *what) {
		IOService *b = intelxe();
		struct { uint32_t version, flags; uint64_t size, align; uint32_t ggtt; } r = { 1, 1, (size + 0xFFF) & ~0xFFFull, 0x1000, ggtt };
		const OSSymbol *sym = OSSymbol::withCString("intelxeGgttAlloc");
		const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
		if (sym) sym->release();
		if (rr == kIOReturnSuccess) { if (fNumGgttHeld < 4) fGgttHeld[fNumGgttHeld++] = ggtt; FBLOG("ggtt: 0x%x-0x%llx reserved for %s", ggtt, ggtt + r.size - 1, what); return 1; }
		if (rr == kIOReturnBusy || rr == kIOReturnNoSpace) { FBLOG("ggtt: 0x%x (%s) is not free in IntelXe.kext's allocator (0x%x)", ggtt, what, (unsigned)rr); return -1; }
		FBLOG("ggtt: no range allocator in IntelXe.kext (0x%x), %s used as before", (unsigned)rr, what);
		return 0;
	}
	void (*fPteWriter)(volatile uint8_t *regs, uint32_t ggtt, uint64_t pte) = nullptr;
	void pteWriterGet() {
		IOService *b = intelxe();
		struct { uint32_t version; void (*write)(volatile uint8_t *, uint32_t, uint64_t); } r = { 1, nullptr };
		const OSSymbol *sym = OSSymbol::withCString("intelxeGgttPteWriter");
		const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
		if (sym) sym->release();
		fPteWriter = rr == kIOReturnSuccess ? r.write : nullptr;
		FBLOG("ggtt: entries written %s", fPteWriter ? "through IntelXe.kext (Wa_22019338487 counter)" : "here (IntelXe.kext has no writer)");
	}
	void ggttRelease() {
		const OSSymbol *sym = OSSymbol::withCString("intelxeGgttFree");
		bool keepSlots = false;
		if (fUma) for (const auto &slot : fSlot) if (slot.used) keepSlots = true;
		for (int i = 0; i < fNumGgttHeld; i++) if (fIntelXe && sym) {
			const uint32_t g = fGgttHeld[i];
			if ((g == kCurGgtt && fUmaCur) || (g == kHomeGgtt && fUmaHome) || (g == kSlotGgtt && keepSlots)) continue;
			(void)fIntelXe->callPlatformFunction(sym, false, (void *)(uintptr_t)g, nullptr, nullptr, nullptr);
		}
		if (sym) sym->release();
		fNumGgttHeld = 0;
	}
	bool fSlotsOk = true;
	// System sleep (IntelXe.kext "intelxePowerEvent", phase F): the display loses its power with the GPU (D3cold), GGTT PTEs
	// of IntelXeFB's own ranges and VRAM outside the kernel's tracked buffers included.
	volatile bool fSysSuspended = false;   // UMA: will-suspend to wake event, then fRestorePending gates flips
	thread_call_t fResumeCall = nullptr;
	uint32_t fCoreSaved[48]; bool fCoreSavedOk = false;
	uint32_t fSuspends = 0, fResumes = 0, fResumeFails = 0;
	// The pipe's colour state as it was before the sleep (pipeColorSave), put back by pipeColorCommit; and what the
	// plane/pipe colour registers read right after the last wake, before anything wrote them (debug.intelxefb_pminfo).
	uint32_t fCscModeSaved = 0, fCscSaved[kNumCscRegs] = {}, fBottomSaved = 0; bool fColorSavedOk = false;
	uint32_t fWakeColorCtl = ~0u, fWakeCscMode = ~0u, fWakeGammaMode = ~0u, fWakePlaneCtl = ~0u;
	// Preserve the original firmware CSC independently of the sleep snapshot.
	bool fCtmAllowed = false;
	xectm::ExtendedRequest fCtm = {};
	unsigned fCtmLoads = 0, fCtmFailures = 0, fCtmIdentity = 0;
	bool fCtmV2On = false;
	unsigned fCtmV2Loads = 0;
	// Opt-in Display 14.00 HDR/EDR/Degamma/RGhA state (intelxefb_hdr=1, MTL UMA internal panel Pipe A only).
	bool fHdrOptIn = false, fHdrReady = false, fHdrActive = false, fHdrModeActive = false;
	bool fPlaneRgha = false, fLayoutRgha = false, fHdrSdpOn = false, fHdrAuxOn = false;
	uint32_t fPlanePitch = 0;
	uint32_t fHdrRghaFlips = 0, fDegammaLoads = 0, fDegammaFails = 0;
	const char *fHdrFailReason = "boot-disabled";
	xehdr::DegammaLut fDegammaLut = {};
	xehdr::AuxHdrController fAuxHdr = {};
	xehdr::Watermarks fTileWm8 = {};
	// Opt-in Display 14.00 native 10-bpc eDP link reconfiguration (intelxefb_bpc10=1, MTL UMA Pipe A only).
	bool fBpc10OptIn = false;
	xebpc10::State fBpc10 = {};
	xebpc10::FifoSample bpc10SampleFifo(bool begin) {
		// Same critical section as irqHandle/captureFault. No waits or AUX under this lock.
		if (fFlipLock) IOSimpleLockLock(fFlipLock);
		if (begin) wr(DE_PIPE_IIR(0), PIPE_FIFO_UNDERRUN);
		const xebpc10::FifoSample sample = {rd(DE_PIPE_IIR(0)), __atomic_load_n(&fUnder, __ATOMIC_RELAXED)};
		if (fFlipLock) IOSimpleLockUnlock(fFlipLock);
		return sample;
	}
	bool bpc10WaitBitsLocked(uint32_t off, uint32_t mask, uint32_t want, uint32_t us) {
		uint32_t v = rd(off), t = 0;
		while ((v & mask) != want && t < us) {
			if (t < 100u) { IODelay(1); t += 1u; }
			else if (t < 2000u) { IODelay(10); t += 10u; }
			else { IOSleep(1); t += 1000u; }
			v = rd(off);
		}
		return v != ~0u && (v & mask) == want;
	}
	bool waitVblankLocked(int pipe, uint32_t ms) {
		const uint32_t f0 = rd(FRMCOUNT(pipe));
		if (f0 == ~0u) return false;
		for (uint32_t t = 0; t < ms; ++t) {
			IOSleep(1);
			const uint32_t f1 = rd(FRMCOUNT(pipe));
			if (f1 != ~0u && f1 != f0) return true;
		}
		return false;
	}
	bool bpc10CheckDpcdLocked(uint32_t lanes) {
		if (!fAux) return false;
		uint8_t st[3] = {};
		if (!hdrAuxTransfer(0x202u, st, 3u, false)) return false;
		return xebpc10::dpcdLinkOk(st, lanes);
	}
	xebpc10::AdmissionInput bpc10BuildInputLocked() const {
		xebpc10::AdmissionInput in = {};
		in.optIn      = fBpc10OptIn;
		in.isUma      = fUma;
		in.isInternal = fInternalPanel;
		in.pipe       = fPipe;
		in.rolledBack = fBpc10.rolledBack;
		in.edidBpc    = xebpc10::edidBpc(fEdid, fEdidLen);
		in.dpcdMaxLanes = (fRxValid & 2u) ? (uint32_t)(fRx[1] & 31u) : 0u;
		if (!fRegs || !fFlipLock || fPipe != 0 || fStopping || fSysSuspended || fRestorePending || fDpmsDown) return in;
		const uint32_t pll = rd(0x46070);
		const uint32_t trans = (pll != ~0u && (pll & (1u << 30))) ? rd(TRANSCONF(0)) : 0u;
		in.live       = (trans != ~0u) && ((trans & kEnable) != 0u);
		in.transconf  = trans;
		if (!in.live) return in;
		in.ddiFuncCtl = rd(TRANS_DDI_FUNC_CTL(0));
		in.msaMisc    = rd(0x60410u);
		in.pipeMisc   = rd(0x70030u);
		in.dataM      = rd(TRANS_DATA_M1(0));
		in.dataN      = rd(TRANS_DATA_N1(0));
		in.dscActive  = (rd(0x78004u) & 0x80008000u) != 0u;
		in.vrrActive  = fVrrOn || fVrrArming || fRollback.pending;
		in.vrrCtl     = rd(TRANS_VRR_CTL(0));
		in.vrrVmin    = rd(TRANS_VRR_VMIN(0));
		in.vrrVmax    = rd(TRANS_VRR_VMAX(0));
		in.vrrFlipline = rd(TRANS_VRR_FLIPLINE(0));
		in.transPush  = rd(TRANS_PUSH(0));
		in.expectedVt = fVT;
		in.psrActive  = fPsrState.active || ((rd(0x60800u) & kEnable) != 0u) || ((rd(0x60900u) & kEnable) != 0u);
		in.fbcActive  = (rd(0x43208u) & kEnable) != 0u;
		in.dcStatesOn = (rd(0x45504u) & 0x3u) != 0u;
		for (uint32_t n = 2u; n <= 5u; ++n) {
			const uint32_t c = rd(0x70180u + (n - 1u) * 0x100u);
			if (c != ~0u && (c & kEnable)) { in.extraPlanesOn = true; break; }
		}
		return in;
	}
	void publishBpc10PropertiesLocked() {
		if (!fUma) return;
		if (fBpc10OptIn || fBpc10.active) {
			setProperty("IntelXeFBBpc10", fBpc10.active ? kOSBooleanTrue : kOSBooleanFalse);
			setProperty("IntelXeFBBpc10Reason", xebpc10::reasonName(fBpc10.reason));
			setProperty("IntelXeFBBpc10CanRollback", fBpc10.active && fBpc10.saved.valid);
		}
		if (fBpc10.active) {
			setProperty("IntelXeFBBitsPerComponent", 10ull, 32);
		} else {
			removeProperty("IntelXeFBBitsPerComponent");
		}
	}
	void applyBpc10Locked(const char *why) {
		if (!fUma) return;
		if (!psrBusReadyLocked("bpc10")) return;
		const xebpc10::AdmissionInput in = bpc10BuildInputLocked();
		const bool planeWide = fPlaneTen || fPlaneRgha;
		auto rdFn = [this](uint32_t off) { return rd(off); };
		auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
		auto waitBitsFn = [this](uint32_t off, uint32_t mask, uint32_t want, uint32_t us) {
			return bpc10WaitBitsLocked(off, mask, want, us);
		};
		auto waitVblFn = [this](uint32_t ms) { return waitVblankLocked(0, ms); };
		auto checkDpcdFn = [this](uint32_t lanes) { return bpc10CheckDpcdLocked(lanes); };
		const bool wasParked = cursorPark(true);
		fBpc10.cursorManaged = fCurLock && fCurReady;
		const bool ok = xebpc10::applyBpc10(fBpc10, in, planeWide, rdFn, wrFn, waitBitsFn, waitVblFn, checkDpcdFn,
		    [this](bool begin) { return bpc10SampleFifo(begin); });
		if (!wasParked) cursorPark(false);
		if (ok) {
			fLife.bpc10.mark(xelife::nowUs());
			if (!tenAvailable()) fControllerDepth = kIODisplayRGBColorComponentBits10;
		}
		publishBpc10PropertiesLocked();
		FBLOG("bpc10 (%s): %s (reason=%s edid_bpc=%u ddi=%08x msa=%08x misc=%08x data_m=%08x vrr_ctl=%08x vmin=%u vmax=%u fl=%u push=%08x vrr_was_on=%u rollbacks=%u)",
		      why, ok ? "ACTIVE 10-bpc dither=0" : "10-bpc not verified",
		      xebpc10::reasonName(fBpc10.reason), fBpc10.edidBpc,
		      fRegs && fPipe == 0 ? rd(TRANS_DDI_FUNC_CTL(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(0x60410u) : 0u,
		      fRegs && fPipe == 0 ? rd(0x70030u) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_DATA_M1(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_VRR_CTL(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_VRR_VMIN(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_VRR_VMAX(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_VRR_FLIPLINE(0)) : 0u,
		      fRegs && fPipe == 0 ? rd(TRANS_PUSH(0)) : 0u,
		      (unsigned)fBpc10.saved.vrrWasOn,
		      fBpc10.rollbacks);
	}
	bool rollbackBpc10Locked(xebpc10::Reason why, const char *ctx) {
		if (!fUma || !fBpc10.active || !fRegs || fPipe != 0) return false;
		if (!psrBusReadyLocked("bpc10-rollback")) return false;
		const bool planeWide = fPlaneTen || fPlaneRgha;
		auto rdFn = [this](uint32_t off) { return rd(off); };
		auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
		auto waitBitsFn = [this](uint32_t off, uint32_t mask, uint32_t want, uint32_t us) {
			return bpc10WaitBitsLocked(off, mask, want, us);
		};
		auto waitVblFn = [this](uint32_t ms) { return waitVblankLocked(0, ms); };
		const bool wasParked = cursorPark(true);
		fBpc10.cursorManaged = fCurLock && fCurReady;
		const bool live = xebpc10::rollbackBpc10(fBpc10, why, planeWide, rdFn, wrFn, waitBitsFn, waitVblFn);
		if (!wasParked) cursorPark(false);
		if (live && !tenAvailable()) fControllerDepth = kIODisplayRGBColorComponentBits8;
		publishBpc10PropertiesLocked();
		FBLOG("bpc10 rollback (%s): reason=%s live=%u ddi=%08x msa=%08x misc=%08x data_m=%08x vrr_ctl=%08x push=%08x rollbacks=%u",
		      ctx, xebpc10::reasonName(fBpc10.reason), (unsigned)live,
		      rd(TRANS_DDI_FUNC_CTL(0)), rd(0x60410u), rd(0x70030u), rd(TRANS_DATA_M1(0)),
		      rd(TRANS_VRR_CTL(0)), rd(TRANS_PUSH(0)), fBpc10.rollbacks);
		return live;
	}
	void stageCtm() {
		const unsigned base = (unsigned)fPipe * 0x100u;
		for (unsigned i = 6; i < 9; ++i) wr(kCscRegs[i]+base, fCtm.active ? (fCtm.preoff[i - 6] & 0x1fffu) : fCscSaved[i]);
		for (unsigned i = 0; i < 6; ++i) wr(kCscRegs[i]+base, fCtm.active ? fCtm.coeff[i] : fCscSaved[i]);
		for (unsigned i = 9; i < 12; ++i) wr(kCscRegs[i]+base, fCtm.active ? (fCtm.postoff[i - 9] & 0x1fffu) : fCscSaved[i]);
	}
	void panelDither() {
		if ((!fTen && !fHdrReady && !fBpc10OptIn && !fBpc10.active) || !fUma || !fInternalPanel || fPipe != 0 || !fRegs) return;
		const auto misc = rd(0x70030);
		const auto ddi = rd(TRANS_DDI_FUNC_CTL(0));
		const auto msa = rd(0x60410);
		const auto dss = rd(0x78004);
		const bool planeWide = fPlaneTen || fPlaneRgha;
		const auto next = xectm::pipeMiscForLink(misc, ddi, msa, dss, planeWide);
		if (next != misc) wr(0x70030, next);
	}
	void pipeColorSave();
	void pipeColorCommit();
	void planeNoarm(int p);
	static void powerThunk(void *ctx, uint32_t event) { ((IntelXeFramebuffer *)ctx)->powerEvent(event); }
	void powerEvent(uint32_t event);
	void shutdownDisplay();
	static void resumeFire(thread_call_param_t p0, thread_call_param_t epoch) {
		((IntelXeFramebuffer *)p0)->resumeDisplay((unsigned)(uintptr_t)epoch);
	}
	void queueResumeLocked() {
		if (fResumeCall && !fStopping && !fSysSuspended && fRestorePending)
			thread_call_enter1(fResumeCall, (thread_call_param_t)(uintptr_t)fSleepEpoch);
	}
	void resumeDisplay(unsigned epoch);
	void coreSaveRestore(bool restore);
	void rewritePtes();
	bool powerRegister(bool on);
	int fSlotsOwned = 0, fCurOwned = 0;   // ggttReserve's answers for the slot window and the cursor window
	// Boot policy reads existing guard keys. Current boot health lives only in memory and IORegistry.
	IOLock *fGuardLock = nullptr;
	int fGuardStage = 0;                         // 1 framebuffer, 2 accelerated, 0 nothing open
	bool fAccelSafe = false;                     // IntelXeFBAccelSafe: arm with NMXAccel's conservative settings
	unsigned fGuardAccelFails = 0;               // accelerated boots in a row before this one that ended inside their first minute
	uint64_t fGuardT0 = 0, fAccelT0 = 0;         // when each stage began (mach absolute time)
	uint64_t fVblEvtAt = 0, fVblStableMax = 0;   // last VBL client change; longest stretch with clients and no change
	volatile uint32_t fScanouts = 0;             // NMXAccel frame calls answered (copies and flips)
	uint32_t fScanoutsAtAccel = 0;               // fScanouts when the accelerated stage began
	// WindowServer itself (v10c): its IOFramebuffer server connection (IOServiceOpen type kIOFBServerConnectType from the
	// process named WindowServer) - how many, the last one - and its WindowServer-active attribute. VBL clients alone are
	// not WindowServer: at the 12:48 boot (2026-10-29) NMXAccel's display pipe registered them and made one frame call,
	// WindowServer never started (deadlocked), and the guard still cleared ("accelerated desktop healthy").
	volatile uint32_t fWsOpens = 0;
	uint64_t fWsOpenAt = 0;
	bool fWsActive = false;
	thread_call_t fGuardCall = nullptr;
	bool fAccelAllowed = false;
	void guardBegin();
	IOReturn guardAccel();
	void guardCheck(bool shutdown);
	static void guardFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->guardCheck(false); }
	int vblClients() const { int n = 0; for (int i = 0; i < kVblSlots; i++) if (fVbl[i].proc) n++; return n; }
	void vblEvent() {   // before a VBL client comes or goes: the stretch that ends now counts if clients were there
		const uint64_t now = mach_absolute_time();
		if (vblClients() > 0 && fVblEvtAt && now - fVblEvtAt > fVblStableMax) fVblStableMax = now - fVblEvtAt;
		fVblEvtAt = now;
	}
	void irqWatch(bool hw) {   // in the VBL thread: frames that came without a vblank interrupt
		if (!fIrqOn) return;
		if (fIrqVbl != fIrqVblLast) { fIrqVblLast = fIrqVbl; fIrqMiss = 0; }
		else if (hw && ++fIrqMiss > 16) {
			fIrqOn = false; fIrqFallbacks++; fIrqFallbackAt = mach_absolute_time();
			FBLOG("display irq: 16 frames without a vblank interrupt (%u so far) -- polling again", fIrqVbl);
		}
	}
	uint32_t fHpdPanel = 0;           // the hotplug bits of the ports lit at the first poll
	uint64_t fVblNext = 0;
	volatile bool fStopping = false;
	volatile uint8_t *fRegs = nullptr;
	IOPhysicalAddress fSurfPhys = 0;   // BAR2 physical base + the surface's VRAM address
	uint32_t fWidth = 0, fHeight = 0, fRowBytes = 0, fSurf = 0, fRefresh16 = 60 << 16;
	uint64_t fFrameNs = 16666667ull, fDpa = 0;
	uint32_t fHT = 0, fVT = 0, fHSS = 0, fHSE = 0, fVSS = 0, fVSE = 0, fRefreshMilliHz = 60000;
	uint64_t fPclk = 0;               // the firmware's pixel clock (driver modes run at it unless they name a higher one)
	uint64_t fPclkMax = 0;            // the highest pixel clock a mode may use: fPclk, or a higher EDID timing's (buildModes)
	uint64_t fPclkCur = 0;            // the pixel clock now: a programmable mode may run another (M/N change)
	uint32_t fDataMBoot = 0, fDataNBoot = 0, fLinkMBoot = 0, fLinkNBoot = 0, fLinetimeBoot = 0;
	int fPipe = -1;
	uint32_t fLastFrame = 0;
	bool fVblLocked = false;          // the timer follows the pipe's vblank timestamps
	volatile bool fBlanked = false;   // display asleep: the plane is off (read by the VBL and cursor paths)
	// Modes (v10m): built at start from the monitor's EDID (buildModes, fb/IntelXeEdid.cpp): Linux's EDID mode list,
	// checked as i915 checks a DP mode, gives the sizes and refresh rates; ids 1..fNumModes in table order, 1 = the
	// firmware's own timing unless a higher EDID rate sorted first (fMode starts on the firmware's entry either way).
	// A size other than the panel's is the plane scaled by the pipe's scaler 0 (the pipe keeps the firmware's timing and link, skl_program_plane_scaler); a refresh below the firmware's is the same pixel clock and
	// line length with a longer vertical total (Linux's live LRR path, intel_set_transcoder_timings_lrr), so the link and
	// the PLL stay as the GOP trained them. Without a usable EDID: v10l's 5 sizes x 5 rates (fallbackDriverModes).
	uint32_t fModeW = 0, fModeH = 0, fModeRB = 0, fModeVT = 0;
	// WindowServer's coordinate space for the cursor: the mode's size as reported (a HiDPI mode's scaled size, while the
	// plane runs the panel's size; fModeW/H otherwise)
	uint32_t fCurSpaceW = 0, fCurSpaceH = 0;
	IODisplayModeID fMode = 1;
	bool fScaling = true;             // -intelxefb_noscale offers the native size only
	bool fRates = true;               // -intelxefb_norates offers the firmware's refresh only
	bool fCommonRates = true;         // -intelxefb_edidonly: no VRR common rates (60/75/100/120) beyond the EDID's
	static constexpr IODisplayModeID kDriverModeIdLimit = 0x1000;   // driver ids are below; CoreDisplay's 0x80000000 up
	intelxeedid::DriverMode fModes[intelxeedid::kMaxDriverModes];
	int fNumModes = 0, fFirstVariable = 0;
	bool fModesFromEdid = false;
	intelxeedid::Result *fEdidParse = nullptr;   // the parsed EDID (IOMalloc, ~10 KB), null without one
	uint32_t fEdidValid = 0, fEdidRejected = 0;
	void parseEdid();
	void buildModes();
	uint32_t fHpd = ~0u, fHpdFrames = 0;   // last SDEISR hotplug bits, frames since the last poll
	uint8_t fEdid[kEdidMax];
	uint32_t fEdidLen = 0;
	uint32_t fAux = 0;                // AUX_CH_CTL of the monitor's port (found by probeEdid)
	// Serializes display-register changes: blank, mode changes and the debug.intelxefb_link actions (fb/IntelXeLink.cpp),
	// which take the pipe down for up to ~2 s and restore the plane as blank() last asked.
	IOLock *fDispLock = nullptr;
	// A forced unmap may still be sleeping during stop.
	void free() override {
		vramPoolCloseAndDrain();
		panelStop();
		if (fVramPoolLock) { IOLockFree(fVramPoolLock); fVramPoolLock = nullptr; }
		if (fCurImgLock) IOLockFree(fCurImgLock);
		if (fCurLock) IOSimpleLockFree(fCurLock);
		if (fHaltLock) IOLockFree(fHaltLock);
		if (fDispLock) IOLockFree(fDispLock);
		IOFramebuffer::free();
	}
	void dispLock() { if (fDispLock) IOLockLock(fDispLock); }
	void dispUnlock() { if (fDispLock) IOLockUnlock(fDispLock); }
	// Stage 4: the pipe gamma table NMXAccel last loaded (kept so it can be put back after the display wakes or the
	// link is retrained), and the GAMMA_MODE the firmware left (restored when NMXAccel turns the table off).
	uint32_t fGammaLut[kGammaSize];
	bool fGammaOn = false;
	bool fGammaAllowed = true;        // -intelxefb_nogamma: do not offer or load a pipe gamma table
	uint32_t fGammaModeBoot = 0;
	uint32_t fGammaLoads = 0;
	// Stage 3 scan-out slots (NMXScanout) and the one flip in flight, completed by vblFire. fFlipLock guards fPend only:
	// vblFire must not wait for fDispLock, which a link retrain holds for seconds.
	// runs/nRuns: the buffer's VRAM as DPA runs (a copy, for the PTE rewrite after sleep); nRuns 0: contiguous at dpa
	struct Slot { bool used, tile4, quarantined; uint8_t cpp = 4; uint32_t gen, w, h, pitch; uint64_t dpa, size; IOMemoryMap *cpu; NMXDpaRun *runs; uint32_t nRuns;
		IOBufferMemoryDescriptor *dpt;
		IODMACommand *dma;
		uint64_t tablePa[64]; // Allow for power-of-two DPT row padding (30 pages for 2880x1920 FP16 RGhA).
		uint32_t dptEntries = 0, dptDstStride = 0;
		uint32_t mappedBytes() const { return dpt ? (uint32_t)dpt->getLength() : (uint32_t)size; }
		void releaseTable() {
			if (dma && dma->getMemoryDescriptor()) dma->clearMemoryDescriptor();
			OSSafeReleaseNULL(dma);
			OSSafeReleaseNULL(dpt);
		}
		bool allocateTable() {
			const uint32_t effCpp = cpp == 8 ? 8u : 4u;
			const uint32_t entries = intelxeuma::dptTile4Entries(w, h, effCpp);
			const uint32_t pages = intelxeuma::dptPages(entries);
			if (!entries || !pages || pages > sizeof(tablePa) / sizeof(tablePa[0])) return false;
			dpt = IOBufferMemoryDescriptor::withOptions(kIODirectionOut, pages << 12, 4096);
			if (!dpt) return false;
			const bool filled = intelxeuma::fillDptTiled((uint64_t *)dpt->getBytesNoCopy(), w, h, pitch, effCpp,
				(uint32_t)(size >> 12), runs, nRuns, dpa);
			if (!filled) return false;
			dptEntries = entries;
			dptDstStride = intelxeuma::dptDstStrideTiles(w, effCpp);
			dma = IODMACommand::withSpecification(kIODMACommandOutputHost64, 46, 4096, IODMACommand::kMapped, 0, 4096);
			if (!dma || dma->setMemoryDescriptor(dpt) != kIOReturnSuccess) return false;
			UInt64 off = 0;
			for (uint32_t j = 0; j < pages; ++j) {
				IODMACommand::Segment64 seg;
				UInt32 count = 1;
				if (dma->gen64IOVMSegments(&off, &seg, &count) || count != 1 || seg.fLength != 4096 ||
				    !intelxeuma::dmaRange(seg.fIOVMAddr, 4096)) return false;
				tablePa[j] = seg.fIOVMAddr;
			}
			return true;
		}
	};
	// one PTE per 4 KB page of a slot: contiguous from dpa, or through each run in order
	void slotPtes(const Slot &sl, uint32_t g) {
		if (fUma && sl.dpt) {
			// Immutable while pinned. Flush again on resume before replaying GGTT.
			const char *ptr = (const char *)sl.dpt->getBytesNoCopy();
			const uint32_t bytes = sl.mappedBytes();
			for (uint32_t off = 0; off < bytes; off += 64)
				asm volatile("clflush (%0)" :: "r"(ptr + off) : "memory");
			asm volatile("mfence" ::: "memory");
			for (uint32_t off = 0; off < bytes; off += 4096)
				pteW(g + off, intelxeuma::displayPte(true, sl.tablePa[off >> 12], 0));
			return;
		}
		if (!sl.nRuns) { for (uint64_t off = 0; off < sl.size; off += 0x1000) pteW(g + (uint32_t)off, intelxeuma::displayPte(fUma, sl.dpa + off, fPteFlags)); return; }
		uint64_t at = 0;
		for (uint32_t k = 0; k < sl.nRuns && at < sl.size; k++)
			for (uint64_t off = 0; off < sl.runs[k].len && at < sl.size; off += 0x1000, at += 0x1000) pteW(g + (uint32_t)at, intelxeuma::displayPte(fUma, sl.runs[k].dpa + off, fPteFlags));
	}
	Slot fSlot[kSlots] = {};
	uint32_t fSlotGen = 0, fSlotNext = 0;
	uint64_t fPteFlags = 0;            // the firmware surface's PTE bits (present, local memory, PAT), copied to the slots
	IOPhysicalAddress fBarBase = 0;
	IOPhysicalLength fBarLen = 0;
	IOSimpleLock *fFlipLock = nullptr;
	IOSimpleLock *fTraceLock = nullptr;
	void traceFrame(uint32_t flags, uint32_t frame = 0, uint32_t stamp = 0, uint32_t elapsed = 0) {
		traceJoined(flags, frame, stamp, elapsed, 0);
	}
	void traceJoined(uint32_t flags, uint32_t frame, uint32_t stamp, uint32_t elapsed, uint64_t cookie) {
		if (!fTraceLock || (unsigned)fPipe >= 4) return;
		const unsigned pipe = (unsigned)fPipe;
		xft::Record r = {};
		r.pipe = pipe; r.hwFrame = frame; r.hwStampUs = stamp; r.periodNs = fFrameNs;
		r.flags = flags | (fIrqOn && !fIrqMiss ? xft::IRQ : xft::Polling) | (fVrrOn ? xft::VRR : 0u);
		if (fUma && flags != 0) {
			if (flags & xft::PsrIdle) {
				__atomic_fetch_add(&fPsrIdleSamples, 1u, __ATOMIC_RELAXED);
			} else if (psrHwIdle()) {
				r.flags |= xft::PsrIdle;
				__atomic_fetch_add(&fPsrIdleSamples, 1u, __ATOMIC_RELAXED);
			}
		}
		r.flipUs = elapsed;
		r.phaseUs = flags && !(flags & (xft::Immediate | xft::Aborted)) && fVblLocked ? usSinceVblank() : ~0u;
		IOSimpleLockLock(fTraceLock);
		if (cookie) gFrameTrace[pipe].addJoined(r, cookie, gFbJoin);
		else if (flags) gFrameTrace[pipe].add(r);
		else gFrameTrace[pipe].newEpoch(pipe);
		__atomic_store_n(&gTracePipe, pipe, __ATOMIC_RELEASE);
		IOSimpleLockUnlock(fTraceLock);
	}
	struct Pend { bool on, aborted; uint32_t ggtt, traceFlags; void (*done)(void *, unsigned long long, int); void *ctx; unsigned long long cookie; uint64_t t0; };
	Pend fPend = {};
	uint64_t fPend100ms = 0;
	uint32_t fFlips = 0, fFlipLate = 0;
	uint32_t fModeLogs = 0, fPsrLogs = 0, fVrrLogs = 0;
	uint64_t fAwaitFlipSince = 0; // absolute time, consumed only by a newly armed SURFLIVE match
	// DP Adaptive-Sync (VRR). Capable: the EDID's range limits span more than 10 Hz (intel_vrr_is_capable), the sink
	// ignores MSA timing (DPCD 0x007 bit 6) and is not a branch device. fVrrOn, the TRANS_PUSH writes and the timer's
	// view of them change under fFlipLock (the VBL thread never takes fDispLock); enable/disable also hold fDispLock.
	bool fVrrAllowed = true;          // -intelxefb_novrr: never enabled, the sysctl refuses
	bool fVrrCapable = false;
	volatile bool fVrrOn = false;
	int fVrrForce = -1;               // debug.intelxefb_vrr: 1/0 force on/off, -1 follow the mode (a timing with a vertical blanking extension)
	bool fVrrModeWants = false;       // the current mode is one of CoreDisplay's variable-refresh timings
	uint32_t fVrrModeExt = 0;         // its verticalBlankingExtension (lines past the vertical total)
	bool vrrWanted() const { return fVrrForce >= 0 ? fVrrForce != 0 : fVrrModeWants; }
	// Programmable modes (macOS Adaptive-Sync): CoreDisplay installs detailed timings when IOFBTimingRange is published,
	// and a "variable" twin of each with verticalBlankingExtension when the range's supportedSyncFlags has bit 0x10
	// (CoreDisplay IODisplayInstallTimings / IOFBInstallMode, macOS 15). Only timings this pipe can run without a modeset
	// are taken: the firmware's active size, horizontal timing and syncs, any vertical total from the firmware's up (LRR),
	// any pixel clock up to the firmware's (an M/N change on the trained link).
	struct Prog { IODisplayModeID id; IODetailedTimingInformationV2 t; };
	static constexpr int kMaxProg = 512;   // HiDPI adds CoreDisplay's scaled timings (and their variable twins) to these
	Prog fProg[kMaxProg];
	int fNumProg = 0;
	uint32_t fProgRejects = 0;
	bool fRangePublished = false;
	uint8_t fEdidOut[kEdidMax];       // the EDID handed to IODisplay (with the firmware's timing added, see vrrModesInit)
	bool fEdidAug = false;
	uint32_t fEdidOutLen = 0;         // fEdidOut's length (a DisplayID block may have been appended)
	const char *progCheck(const IODetailedTimingInformationV2 &t) const;
	const char *progCheckHdr(const IODetailedTimingInformationV2 &t) const;
	const Prog *progFind(IODisplayModeID id) const { for (int i = 0; i < fNumProg; i++) if (fProg[i].id == id) return &fProg[i]; return nullptr; }
	bool modeLookup(IODisplayModeID mode, uint32_t *w, uint32_t *h, uint32_t *vt, uint64_t *pclk, uint32_t *ext) const {
		if (const Prog *pm = progFind(mode)) {
			const bool sc = pm->t.horizontalScaled && pm->t.verticalScaled;   // a HiDPI timing: the plane scans out more
			*w = sc ? pm->t.horizontalScaled : fWidth; *h = sc ? pm->t.verticalScaled : fHeight;
			*vt = pm->t.verticalActive + pm->t.verticalBlanking;
			*pclk = pm->t.pixelClock; *ext = pm->t.verticalBlankingExtension;
			return true;
		}
		*pclk = fPclk; *ext = 0;
		if (!modeSize(mode, w, h, vt)) return false;
		if (fFirstVariable && mode >= fFirstVariable) *ext = fNativeRange.max - fNativeRange.min;
		if (const uint32_t k = fModes[mode - 1].pclkKhz) *pclk = (uint64_t)k * 1000;   // a rate above the firmware's
		return true;
	}
	void programPixelClock(uint64_t pclk);
	void vrrModesInit();
	void publishTimingRange(bool on);
	void publishTiming();
	bool applyVrrLocked(const char *why, bool syncPsr = true);
	uint32_t fVrrMinHz = 0, fVrrMaxHz = 0;
	uint32_t fVrrVmin = 0, fVrrVmax = 0, fVrrGuard = 0, fVrrCtlBoot = 0;
	uint32_t fVrrVminUs = 0, fVrrVmaxUs = 0;
	uint32_t fVrrFl = 0, fVrrVm = 0, fVrrFlUs = 0, fVrrVmUs = 0;   // the window programmed now (flipline, vmax)
	uint32_t fVrrReqs = 0;            // flips that carried CoreDisplay's window
	uint32_t fVrrReqMin = 0, fVrrReqMax = 0;   // the last one: lines past vmin (debug.intelxefb_vrrinfo)
	uint32_t fVrrReqMinHi = 0;        // the largest shortest-frame request seen (a hold of that many lines under policy 2)
	bool fVrrWin = false;             // the last flip carried CoreDisplay's window: it paces, the pacer and LFC stay out
	bool fLfcActive = false;          // LFC engaged (with hysteresis, see lfcOnFlip)
	uint32_t fLfcEnter = 0;           // consecutive slow intervals seen
	uint32_t fPaceFrames = 0;         // frames the cadence pacer windowed
	uint32_t fPaceUs = 0;             // the content's cadence: EMA (1/8) of the intervals between new frames on the panel
	uint32_t fPaceLastUs = 0, fPaceLastSurf = 0, fPaceN = 0;   // fPaceN: intervals learned since the last reset
	uint32_t fPaceC = 0;              // the window's centre now (us), ramped toward the cadence (or its LFC fraction)
	bool fPaceLfc = false;            // the cadence is below the panel's range: frames are a fraction of it
	uint32_t fPaceLfcFrames = 0;      // frames shown as a fraction of a below-range cadence
	// FLIPLINE (earliest decision line, the shortest frame) and VMAX (the longest) for the frame now scanning out
	void vrrPace(uint32_t stampUs);
	void setWindow(uint32_t fl, uint32_t vm) {
		if (fl != fVrrFl) { wr(TRANS_VRR_FLIPLINE(fPipe), fl - 1); fVrrFl = fl; fVrrFlUs = (uint32_t)((uint64_t)fHT * fl * 1000000ull / fPclkCur); }
		if (vm != fVrrVm) { wr(TRANS_VRR_VMAX(fPipe), vm - 1); fVrrVm = vm; fVrrVmUs = (uint32_t)((uint64_t)fHT * vm * 1000000ull / fPclkCur); }
	}
	// VRR time stamps for CoreDisplay (NMXAccel "nmxVrrStamp" registration): per scanned-out frame, the frame's start
	// and the earliest/latest start of the next one, as AppleIntelFramebuffer::reportVRRTimeStampInfoInInterrupt hands
	// IOAccelDisplayPipe::reportVRRStampInfo { u64 frameStart, nextEarliest, nextLatest, 0, 0 } (mach absolute time)
	void (*volatile fStampFn)(void *ctx, const uint64_t *info, unsigned n) = nullptr;
	void *fStampCtx = nullptr;
	uint32_t fStamps = 0;
	void vrrStamp(uint32_t stampUs);             // the last flip did: CoreDisplay paces the frames, the driver's LFC stays out
	uint8_t fMsaBoot = 0;             // DPCD 0x107 before the first enable
	bool fVrrSaved = false;           // the firmware's VRR registers (put back by every disable)
	uint32_t fVrrVsyncBoot = 0, fSdpTlBoot = 0;
	uint32_t fLastVblUs = 0;          // FRMTMSTMP of the last frame the timer saw
	uint32_t fLastCbUs = 0;           // when the VBL clients were last called
	intelxevbl::Clock fVblClock = {}; // the VBL clock under VRR (fLastCbUs's successor, IntelXeFBVrrVbl.h; VBL thread only)
	intelxevbl::Stats fVblStats = {}; // what it did, for debug.intelxefb_pacing (reset with debug.intelxefb_vrr_stats_reset)
	uint32_t fStampsLate = 0;         // VRR time stamps sent after the frame's flip completion (debug.intelxefb_vrr_stamp_late)
	uint32_t fStampsSkipped = 0;      // frame starts of a Variable mode that got no stamp (debug.intelxefb_vrr_stamp 0 or 2)
public:
	void vblStatsReset() { if (fFlipLock) IOSimpleLockLock(fFlipLock); fVblStats = {}; fStampsLate = 0; fStampsSkipped = 0; if (fFlipLock) IOSimpleLockUnlock(fFlipLock); }
private:
	uint64_t fWakeAt = 0;             // the timer's deadline (under fFlipLock)
	// LFC: below the panel's range the timer pushes repeats so the panel refreshes at a multiple of the content rate
	uint32_t fLastFlipUs = 0, fFlipIvUs = 0, fLfcNextUs = 0, fLfcLeft = 0, fLfcStepUs = 0;
	uint32_t fVrrPushes = 0, fLfcPushes = 0, fVrrFrames = 0;
	void evLog(uint16_t type, uint16_t x, uint32_t a, uint32_t b, uint32_t us = 0) {
		if (!gVrrLogOn || !fRegs) return;
		uint32_t i = (uint32_t)OSIncrementAtomic((volatile SInt32 *)&gVrrLogIdx) & (kVrrLogN - 1);
		gVrrLog[i] = { us ? us : rd(TIMESTAMP_CTR), type, x, a, b };
	}
	// Push: the next decision line ends the frame, so whatever was armed (a flip, the plane after display sleep, a
	// gamma table, a mode's plane) reaches the panel within one minimum-length frame instead of waiting for vmax.
	void push(uint16_t why) {
		if (!fFlipLock || fPipe < 0) return;
		IOSimpleLockLock(fFlipLock);
		if (fVrrOn) { wr(TRANS_PUSH(fPipe), TRANS_PUSH_EN | TRANS_PUSH_SEND); fVrrPushes++; }
		IOSimpleLockUnlock(fFlipLock);
		if (fVrrOn) evLog(kEvPush, why, 0, 0);
	}
	uint32_t usNow() const { return rd(TIMESTAMP_CTR); }
	// The timer's deadline: the VBL thread sets it (fromTimer), anyone else only brings it forward (a flip just pushed).
	void rearmLocked(uint64_t deadline) {
		if (fStopping || (fUma && !fVblWake.allowDelay())) return;
		fWakeAt = deadline;
		fVblNext = deadline;
		thread_call_enter_delayed(fVblTimer, deadline);
	}
	void rearm(uint64_t deadline, bool fromTimer) {
		if (!fVblTimer || !fFlipLock || fStopping) return;
		IOSimpleLockLock(fFlipLock);
		if (fromTimer || deadline < fWakeAt) rearmLocked(deadline);
		IOSimpleLockUnlock(fFlipLock);
	}
	// Timer coalescing lets a thread call fire up to 1/8 of its delay late (timer_call_slop for normal-urgency kernel
	// timers, about 0.7 ms on a 5.6 ms frame). Long waits are cut short so the last leg, and with it the slop, is small.
	static uint32_t early(uint32_t us) { return (gVblPrecise && us > 300) ? us - us / 7 : us; }
	static uint64_t absIn(uint64_t us) { uint64_t d; nanoseconds_to_absolutetime(us * 1000, &d); return mach_absolute_time() + d; }
	// Hardware cursor: IOFramebuffer's setCursorImage/setCursorState (what WindowServer uses when getAttribute
	// kIOHardwareCursorAttribute says so; NVRMFB does the same). fCurLock (a spinlock: setCursorState also comes from
	// IOFramebuffer's VBL handler on the timer thread) guards the cursor registers and state; link actions park the
	// cursor (IntelXeLink refuses to run with it on) through fCurParked.
	IOSimpleLock *fCurLock = nullptr;
	IOLock *fCurImgLock = nullptr;    // the image: setCursorImage and mode changes re-render it
	IOMemoryMap *fCurMap = nullptr;   // write-combined CPU view of the cursor image in VRAM
	uint32_t *fCurSrc = nullptr;      // the last converted image (straight ARGB, as convertCursorImage returns it)
	uint32_t fCurSrcW = 0, fCurSrcH = 0, fCurCtl = 0, fCurDdb = 0, fCurImages = 0, fCurMoves = 0;
	int32_t fCurX = 0, fCurY = 0;
	bool fCurReady = false, fCurHave = false, fCurVisible = false, fCurParked = false, fCurWm = false, fCurAllowed = true;
	uint64_t fCurDpa = kCurDpa;       // the image's VRAM: IntelXe.kext's display buffer (fCurBo) or the fixed fallback
	void *fCurBo = nullptr;           // the display buffer's cookie ("intelxeDispVramFree")
	uint32_t fCurBoTries = 0;         // allocation attempts after the first one at start (cursorBufferUpgrade)
	bool cursorBufferAlloc(uint64_t *dpa, void **cookie, IOMemoryMap **map);
	void cursorBufferUpgrade();
	// Wa_16023588340 (BMG): CPU writes through BAR2 go into the GPU's L2, which the display never reads; Linux flushes
	// the L2 after the CPU wrote a display buffer (xe_dsb_buffer_flush_map, xe_fb_pin's DPT) and before each flip
	// (intel_td_flush). IntelXe.kext "intelxeL2Flush" = xe_device_l2_flush.
	uint32_t fL2Flushes = 0, fL2Fails = 0;
	void l2Flush();
	// v10k diagnostics: the last cursor image written, as debug.intelxe.dispcheck (rb7d) prints it: word-wise FNV-1a over
	// the 256 KB and its first 4 words, and how many images were rendered
	uint32_t fCurFnv = 0, fCurW[4] = {}, fCurRenders = 0;
	uint32_t fUmaPlaneDdb = 0;
	bool latchUmaPlaneDdb();
	bool cursorInit();
	void cursorRender();
	void cursorWriteLocked();
	// Preserve an outer park (e.g. resume). While parked, cursor updates only change
	// software state. Unpark redraws the latest position and visibility under fCurLock.
	bool cursorPark(bool park) {
		if (!fCurLock) return true;
		IOSimpleLockLock(fCurLock);
		const bool wasParked = fCurParked;
		fCurParked = park;
		cursorWriteLocked();
		IOSimpleLockUnlock(fCurLock);
		return wasParked;
	}
	void cursorRefresh() {
		if (!fCurLock) return;
		IOSimpleLockLock(fCurLock);
		cursorWriteLocked();
		IOSimpleLockUnlock(fCurLock);
	}
	bool vrrCompute(uint32_t vt);
	bool vrrEnableLocked();
	bool vrrDisableLocked(const char *why);
	void vrrProbeCaps();
	void lfcOnFlip(uint32_t now);
	void vblFireVrr();
public:
	int vrrSet(int on);
	int vrrState() {
		if (!fUma) return fVrrOn ? 1 : 0;
		dispLock();
		const int state = fVrrOn ? 1 : (fRollback.pending ? -1 : 0);
		dispUnlock();
		return state;
	}
	int irqState() const { return fIrqOn ? 1 : 0; }
	int irqSet(bool on) { return irqRegister(on) == on ? 0 : EIO; }
	int vrrModesState() const { return fRangePublished ? 1 : 0; }
	void vrrModesSet(bool on) { gVrrModes = on; dispLock(); publishTimingRange(on); dispUnlock(); }
	int vrrInfo(char *buf, int len);
	int pacingInfo(char *buf, int len);
private:
	// ggttwa: each GGTT entry goes through IntelXe.kext's writer ("intelxeGgttPteWriter"), which counts it with IntelXe's
	// own for Wa_22019338487 (a dummy GMD_ID write after every 1100 on BMG-G21, one counter for the GGTT as in Linux);
	// an IntelXe.kext without it: written here, as before.
	void pteW(uint32_t ggtt, uint64_t v) {
		if (fPteWriter) fPteWriter(fRegs, ggtt, v);
		else *(volatile uint64_t *)(fRegs + kGsm + (ggtt >> 12) * 8) = v;
	}
	uint32_t surfArmed() const { return rd(PLANE_SURF(fPipe)) & ~0xFFFu; }
	uint32_t surfLive() const { return rd(PLANE_SURFLIVE(fPipe)) & ~0xFFFu; }
	// Abandon the flip in flight (its frame will not be the one on the panel); vblFire reports it.
	void abortPend() { if (!fFlipLock) return; IOSimpleLockLock(fFlipLock); if (fPend.on) fPend.aborted = true; IOSimpleLockUnlock(fFlipLock); }
	bool pendOn(uint32_t ggtt) {
		bool b = false;
		if (fFlipLock) { IOSimpleLockLock(fFlipLock); b = fPend.on && (!ggtt || fPend.ggtt == ggtt); IOSimpleLockUnlock(fFlipLock); }
		return b;
	}
	// The home surface: the firmware's, or the HiDPI buffer while a mode larger than the panel is set
	uint32_t homeGgtt() const { return fHomeBig ? kHomeGgtt : fSurf; }
	IOPhysicalAddress homePhys() const { return fHomeBig ? (fUma ? 0 : fBarBase + (IOPhysicalAddress)fHomeDpa) : fSurfPhys; }
	IOMemoryMap *homeMap() const { return fHomeBig ? fHomeMap : fSurfMap; }
	bool homeBigAlloc();
	void homeBigFree();
	void publishScalerInfo();
	// Change tiling and stride together before the surface write arms the update.
	bool fLayoutKnown = false, fLayoutTile4 = false; // protected by dispLock
	volatile uint32_t fLayoutTile4Atomic = 0;        // readable from IRQ context
	intelxeuma::Watermarks fLinearWm{}, fTileWm{};
	uint32_t fChicken = 0, fBootDdb = 0, fTileFlips = 0;
	bool fTile4Faulted = false;
	uint32_t umaWmAddress(unsigned i) const { return 0x70240 + (uint32_t)fPipe * 4096 + (i == 8 ? 0x28 : i * 4); }
	bool tileReady() {
		return __atomic_load_n(&gTile4, __ATOMIC_RELAXED) && !fTile4Faulted &&
		    !__atomic_load_n(&fFaultTrippedMask, __ATOMIC_ACQUIRE) && fChicken != ~0u &&
		    intelxeuma::computeTile4Wm(fLinearWm, fModeW, fModeRB, fHT, (uint32_t)(fPclkCur / 1000),
		        intelxeuma::planeBlocks(fUmaPlaneDdb ? fUmaPlaneDdb : fBootDdb), fTileWm);
	}
	// Called during startup or under fDispLock. Queries must not recompute the live WM cache.
	bool tenAvailable() const {
		return __atomic_load_n(&fTen, __ATOMIC_ACQUIRE) && __atomic_load_n(&gTile4, __ATOMIC_RELAXED) &&
		       !__atomic_load_n(&fFaultTrippedMask, __ATOMIC_ACQUIRE);
	}
	void checkPackedLocked() {
		const bool native = fUma && fPipe == 0 && fRegs && fDispLock && fFlipLock && fSurfMap &&
		    intelxescale::nativeResource(fWidth, fHeight, fRowBytes, fSurfPhys,
		        fSurfMap->getVirtualAddress() != 0, fSurfMap->getLength());
		bool slots = false;
		const uint64_t end = (uint64_t)fSurf + (uint64_t)fRowBytes * fHeight;
		for (unsigned i = 0; fSlotsOk && fSlotsOwned == 1 && i < kSlots; ++i) {
			const uint64_t base = kSlotGgtt + (uint64_t)i * kSlotSpan;
			if (!fSlot[i].quarantined && (!fSlot[i].used || (fSlot[i].tile4 && fSlot[i].dpt)) &&
			    (base >= end || base + kSlotSpan <= fSurf)) { slots = true; break; }
		}
		const uint32_t pages = intelxeuma::dptPages(intelxeuma::dptTile4Entries(fWidth, fHeight));
		const uint32_t chicken = native ? rd(0x7026c + (uint32_t)fPipe * 4096) : ~0u;
		const bool dpt = intelxeuma::usesDpt(fUma, true, fChicken) && intelxeuma::usesDpt(fUma, true, chicken) &&
		    pages && pages <= sizeof(fSlot[0].tablePa) / sizeof(fSlot[0].tablePa[0]);
		const char *reason = xefbmode::packedBlock(fInternalPanel, native, slots, native && tileReady(), dpt);
		if (reason) { disablePackedLocked(reason); return; }
		if (!fTen) {
			__atomic_store_n(&fTen, true, __ATOMIC_RELEASE);
			setProperty("IntelXeFBPacked10", kOSBooleanTrue);
		}
	}
	void disablePackedLocked(const char *reason) {
		if (fPlaneTen && fRegs && fPipe >= 0) homeLocked();
		__atomic_store_n(&fTen, false, __ATOMIC_RELEASE);
		fDepth = 0; fControllerDepth = kIODisplayRGBColorComponentBits8;
		setProperty("IntelXeFBPacked10", kOSBooleanFalse);
		setProperty("IntelXeFBPacked10Fallback", reason);
		FBLOG("packed RGB disabled: %s", reason);
		if (fRangePublished) publishTimingRange(true);
	}
	bool computeTile4Wm8Locked(uint32_t pitch, intelxeuma::Watermarks &out) const {
		return intelxeuma::computeTile4Wm(fLinearWm, fModeW, pitch, 8u, fHT, (uint32_t)(fPclkCur / 1000),
		    intelxeuma::planeBlocks(fUmaPlaneDdb ? fUmaPlaneDdb : fBootDdb), out);
	}
	bool hdrAuxTransfer(uint32_t addr, uint8_t *buf, uint32_t len, bool write, bool allowStopping = false) {
		if (!fUma || !fInternalPanel || !fAux || !fRegs || !buf || !len ||
		    fSysSuspended || fRestorePending || (!allowStopping && fStopping)) return false;
		if (!psrBusReadyLocked("hdr-aux")) return false;
		const uint32_t ctl = rd(fAux);
		if (ctl == ~0u) return false;
		if (!(ctl & AUX_POWER_REQUEST)) { wr(fAux, ctl | AUX_POWER_REQUEST); IODelay(1200); }
		const bool ok = dpcdAt(fAux, addr, buf, len, write) == 0;
		if (!(ctl & AUX_POWER_REQUEST)) wr(fAux, rd(fAux) & ~AUX_POWER_REQUEST);
		return ok;
	}
	void suspendHdrOutputLocked(bool terminal = false) {
		if (!fUma || fPipe != 0) return;
		if (fRegs && (fHdrSdpOn || fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive)) {
			auto rdFn = [this](uint32_t off) { return rd(off); };
			auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
			(void)xehdr::disableDpHdrSdpDip(fPipe, rdFn, wrFn);
		}
		fHdrSdpOn = false;
		if (fAux && (!fStopping || terminal) && !fSysSuspended && !fRestorePending &&
		    (fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive)) {
			auto auxFn = [this, terminal](uint32_t a, uint8_t *b, uint32_t l, bool w) { return hdrAuxTransfer(a, b, l, w, terminal); };
			fAuxHdr.rollbackToSdr(auxFn);
		}
		fHdrAuxOn = false;
		fHdrActive = false;
		// Preserve fHdrModeActive so blank(false) / resumeDisplay() restores HDR output.
	}
	void updateHdrOutputLocked(bool wantHdrMode, bool wantRgha) {
		if (!fUma || !fInternalPanel || fPipe != 0 || !fRegs) return;
		const bool canMmio = !fStopping && !fSysSuspended && !fRestorePending;
		const bool rearm = canMmio && fPsrState.active;
		if (canMmio && !psrBusReadyLocked("hdr")) return;
		const bool wantActive = fHdrReady && (wantHdrMode || wantRgha);
		auto rdFn = [this](uint32_t off) { return rd(off); };
		auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
		auto auxFn = [this](uint32_t a, uint8_t *b, uint32_t l, bool w) { return hdrAuxTransfer(a, b, l, w); };
		if (wantActive) {
			if (canMmio && (!fHdrSdpOn || fHdrModeActive != wantHdrMode)) {
				const xehdr::HdrMetadata meta = wantHdrMode
					? xehdr::makeEdo142Hdr10Metadata(xehdr::kPrimariesDisplayP3)
					: xehdr::makeSdrMetadata(xehdr::kPrimariesDisplayP3);
				xehdr::DpSdpPacket pkt = {};
				if (xehdr::packHdr10Sdp(meta, pkt)) {
					xehdr::DrmDipWords words = {};
					xehdr::packDrmDipWords(pkt, words);
					fHdrSdpOn = xehdr::writeDpHdrSdpDip(fPipe, words, rdFn, wrFn);
				}
			}
			if (wantHdrMode && !fHdrAuxOn && canMmio && fAux && fAuxHdr.supportsPq && fAuxHdr.supportsNits) {
				const uint16_t targetNits = fAuxHdr.sdrWhiteNits ? fAuxHdr.sdrWhiteNits : xehdr::kEdo142Bounds.maxFullNits;
				if (fAuxHdr.enableHdr(auxFn, targetNits, fAuxHdr.supportsSdpColorimetry)) fHdrAuxOn = true;
				else { fHdrAuxOn = false; fHdrFailReason = "aux-enable"; }
			} else if (!wantHdrMode && fHdrAuxOn && canMmio && fAux) {
				(void)fAuxHdr.disableHdr(auxFn);
				fHdrAuxOn = false;
			}
			fHdrModeActive = wantHdrMode;
			fHdrActive = true;
		} else {
			if (canMmio && fHdrSdpOn) {
				(void)xehdr::disableDpHdrSdpDip(fPipe, rdFn, wrFn);
				fHdrSdpOn = false;
			}
			if (canMmio && fAux && (fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive)) {
				fAuxHdr.rollbackToSdr(auxFn);
				fHdrAuxOn = false;
			}
			fHdrModeActive = false;
			fHdrActive = false;
		}
		if (rearm) psrSyncLocked("hdr");
	}
	void checkHdrLocked() {
		auto fail = [this](const char *reason) {
			if (fHdrReady) disableHdrLocked(reason);
			else { fHdrReady = false; fHdrFailReason = reason; }
		};
		if (!fHdrOptIn) { fail("boot-disabled"); return; }
		if (!fUma) { fail("not-uma"); return; }
		if (!fInternalPanel) { fail("not-internal"); return; }
		if (fPipe != 0) { fail("not-pipe0"); return; }
		if (!fRegs || !fDispLock || !fFlipLock || !fSurfMap) { fail("not-ready"); return; }
		if ((fColorSavedOk && (fCscModeSaved & kEnable)) || (!fColorSavedOk && (rd(PIPE_CSC_MODE(0)) & kEnable))) {
			fail("csc-in-use"); return;
		}
		bool slots = false;
		const uint64_t end = (uint64_t)fSurf + (uint64_t)fRowBytes * fHeight;
		for (unsigned i = 0; fSlotsOk && fSlotsOwned == 1 && i < kSlots; ++i) {
			const uint64_t base = kSlotGgtt + (uint64_t)i * kSlotSpan;
			if (!fSlot[i].quarantined && (!fSlot[i].used || (fSlot[i].tile4 && fSlot[i].dpt)) &&
			    (base >= end || base + kSlotSpan <= fSurf)) { slots = true; break; }
		}
		if (!slots) { fail("no-slot"); return; }
		if (!tileReady()) { fail("no-tile4"); return; }
		const uint32_t dptPages8 = xehdr::dptPages(xehdr::dptTile4Entries(fWidth, fHeight, 8u));
		const uint32_t chicken = rd(0x7026c + (uint32_t)fPipe * 4096);
		if (!intelxeuma::usesDpt(fUma, true, fChicken) || !intelxeuma::usesDpt(fUma, true, chicken) ||
		    !dptPages8 || dptPages8 > sizeof(fSlot[0].tablePa) / sizeof(fSlot[0].tablePa[0])) {
			fail("dpt-limit"); return;
		}
		const uint32_t rghaPitch = (fWidth * 8u + 127u) & ~127u;
		if (!computeTile4Wm8Locked(rghaPitch, fTileWm8)) {
			fail("wm8-ddb"); return;
		}
		if (fAux && fAuxHdr.state == xehdr::AuxHdrState::Unprobed) {
			auto auxFn = [this](uint32_t a, uint8_t *b, uint32_t l, bool w) { return hdrAuxTransfer(a, b, l, w); };
			(void)fAuxHdr.probe(auxFn, xehdr::kEdo142Bounds);
		}
		const bool wasReady = fHdrReady;
		fHdrReady = true;
		fHdrFailReason = "ok";
		if (!wasReady) {
			setProperty("IntelXeFBHdrReady", kOSBooleanTrue);
			setProperty("IntelXeFBWideColor", kOSBooleanTrue);
			setProperty("IntelXeFBPipeDegammaSize", (unsigned long long)xehdr::kDegammaCoreEntries, 32);
			FBLOG("hdr: ready (pipe A, RGhA DPT %u pages, aux_pq=%u aux_nits=%u)",
			      dptPages8, (unsigned)fAuxHdr.supportsPq, (unsigned)fAuxHdr.sdrWhiteNits);
		}
	}
	void disableHdrLocked(const char *reason) {
		if (!fUma) return;
		if (fPlaneRgha && fRegs && fPipe >= 0) homeLocked();
		if (fRegs && fPipe == 0) {
			auto rdFn = [this](uint32_t off) { return rd(off); };
			auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
			(void)xehdr::disableDpHdrSdpDip(fPipe, rdFn, wrFn);
		}
		fHdrSdpOn = false;
		if (fAux && !fSysSuspended && !fRestorePending &&
		    (fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive)) {
			auto auxFn = [this](uint32_t a, uint8_t *b, uint32_t l, bool w) {
				return hdrAuxTransfer(a, b, l, w, /*allowStopping=*/true);
			};
			fAuxHdr.rollbackToSdr(auxFn);
		}
		fHdrAuxOn = false;
		fHdrActive = false;
		fHdrModeActive = false;
		fPlaneRgha = false;
		const bool hadDegamma = fDegammaLut.enabled;
		bzero(&fDegammaLut, sizeof fDegammaLut);
		if (fRegs && fPipe == 0 && !fSysSuspended && !fRestorePending &&
		    (hadDegamma || (rd(GAMMA_MODE(fPipe)) & xehdr::kGammaModePreCscEnable))) {
			wr(GAMMA_MODE(fPipe), xehdr::gammaModeCoexist(fGammaModeBoot, fGammaOn, false, fDegammaLut));
			push(4);
		}
		const bool wasReady = fHdrReady;
		fHdrReady = false;
		fHdrFailReason = reason ? reason : "disabled";
		if (wasReady) {
			setProperty("IntelXeFBHdrReady", kOSBooleanFalse);
			setProperty("IntelXeFBWideColor", kOSBooleanFalse);
			removeProperty("IntelXeFBPipeDegammaSize");
			setProperty("IntelXeFBHdrFallback", fHdrFailReason);
			FBLOG("hdr: disabled (%s)", fHdrFailReason);
			if (fRangePublished) publishTimingRange(true);
		}
	}
	void layoutRegisters(bool tiled, bool rgha = false) {
		if (rgha) {
			for (unsigned i = 0; i < 9; ++i) wr(umaWmAddress(i), fTileWm8.reg[i]);
		} else {
			const auto &wm = tiled ? fTileWm : fLinearWm;
			for (unsigned i = 0; i < 9; ++i) wr(umaWmAddress(i), wm.reg[i]);
		}
		wr(0x701c0 + (uint32_t)fPipe * 4096, 0); // PLANE_AUX_DIST
		wr(PLANE_OFFSET(fPipe), 0);
		if (tiled != fLayoutTile4 || rgha != fLayoutRgha) {
			// Reset FIFO underrun aggregation across layout transitions; never discard a tripped latch.
			if (fFlipLock) IOSimpleLockLock(fFlipLock);
			fFaultTracker.resetFifo();
			if (fFlipLock) IOSimpleLockUnlock(fFlipLock);
		}
		fLayoutKnown = true;
		fLayoutTile4 = tiled;
		fLayoutRgha = rgha;
		__atomic_store_n(&fLayoutTile4Atomic, tiled ? 1u : 0u, __ATOMIC_RELEASE);
	}
	void planeLayout(bool tile4, uint32_t pitchOverride = 0) {
		if (!fUma) return;
		const bool rgha = fPlaneRgha && tile4;
		const uint32_t effPitch = pitchOverride ? pitchOverride : fModeRB;
		uint32_t ctl = rd(PLANE_CTL(fPipe));
		layoutRegisters(tile4, rgha);
		uint32_t next = intelxeuma::control(ctl, tile4);
		if (rgha) {
			(void)xehdr::applyPlaneCtlFormat(next, xehdr::kFourccRgha, false, next);
		} else if (fTen || fHdrReady || (ctl & xehdr::kPlaneCtlOrderRgbx)) {
			const uint32_t fmt4 = fPlaneTen ? xehdr::kFourccL10r : xehdr::kFourccBgra;
			(void)xehdr::applyPlaneCtlFormat(next, fmt4, false, next);
		}
		const uint32_t stride = tile4
			? intelxeuma::tile4ScanoutStride(fModeW, effPitch, rgha ? 8u : 4u, intelxeuma::usesDpt(true, true, fChicken))
			: intelxeuma::stride(effPitch, false);
		if ((rd(PLANE_STRIDE(fPipe)) & 0xFFFu) != stride) wr(PLANE_STRIDE(fPipe), stride);
		if (next != ctl) wr(PLANE_CTL(fPipe), next);
		fPlanePitch = effPitch;
		panelDither();
	}
	void homeLocked() {
		if (fPipe < 0 || (surfArmed() == homeGgtt() && (!fUma || (fLayoutKnown && !fLayoutTile4 && !fPlaneTen && !fPlaneRgha)))) return;
		const bool rearm = fUma && fPsrState.active;
		if (fUma && !psrDisableLocked("home")) return;
		const bool wasRgha = fPlaneRgha;
		fPlaneTen = false;
		fPlaneRgha = false;
		planeLayout(false);
		wr(PLANE_SURF(fPipe), homeGgtt() | (rd(PLANE_SURF(fPipe)) & 0xFFFu));
		push(3);
		abortPend();
		if (wasRgha && fHdrReady && !fHdrModeActive) updateHdrOutputLocked(false, false);
		if (rearm) psrSyncLocked("home");
	}
	int slotOf(uint32_t ggtt, uint32_t gen) const {
		if (ggtt < kSlotGgtt) return -1;
		uint32_t i = (ggtt - kSlotGgtt) / kSlotSpan;
		return (i < (uint32_t)kSlots && ggtt == kSlotGgtt + i * kSlotSpan && fSlot[i].used && !fSlot[i].quarantined && fSlot[i].gen == gen) ? (int)i : -1;
	}
	bool slotClearLocked(int i) {
		Slot &sl = fSlot[i];
		const uint32_t g = kSlotGgtt + (uint32_t)i * kSlotSpan;
		for (uint64_t off = 0; off < sl.mappedBytes(); off += 0x1000) pteW(g + (uint32_t)off, 0);
		if (fUma && !systemMap()) {
			sl.quarantined = true;
			sl.gen = 0;
			return false;
		}
		if (sl.dpt) sl.releaseTable();
		OSSafeReleaseNULL(sl.cpu);
		if (sl.runs) IOFree(sl.runs, sl.nRuns * sizeof(NMXDpaRun));
		sl = {};
		return true;
	}
	IOReturn scanout(NMXScanout *r);
	// Caller holds dispLock. PREC_PAL_INDEX is set to 0 first and then with auto-increment, as Linux does (the hardware
	// ignores the index bits in the same write that sets auto-increment), and reset to 0 after.
	uint32_t gammaModeDesiredLocked() const {
		return xehdr::gammaModeCoexist(fGammaModeBoot, fGammaOn, fHdrReady, fDegammaLut);
	}
	void loadDegammaLocked() {
		if (!fHdrReady || fPipe != 0 || !fRegs) return;
		if (fDegammaLut.enabled)
			xehdr::writeDegammaRegs(fPipe, fDegammaLut, [this](uint32_t off, uint32_t val) { wr(off, val); });
		wr(GAMMA_MODE(fPipe), gammaModeDesiredLocked());
		push(4);
	}
	void loadGammaLocked() {
		if (fPipe < 0 || !fRegs) return;
		const int p = fPipe;
		if (!fGammaOn) { wr(GAMMA_MODE(p), gammaModeDesiredLocked()); push(4); return; }
		wr(PREC_PAL_INDEX(p), 0);
		wr(PREC_PAL_INDEX(p), PAL_PREC_AUTO_INCREMENT);
		for (uint32_t i = 0; i < kGammaSize; i++) wr(PREC_PAL_DATA(p), fGammaLut[i]);
		wr(PREC_PAL_INDEX(p), 0);
		for (int c = 0; c < 3; c++) { wr(PREC_PAL_EXT_GC_MAX(p, c), 1u << 16); wr(PREC_PAL_EXT2_GC_MAX(p, c), 1u << 16); }
		wr(GAMMA_MODE(p), gammaModeDesiredLocked());
		push(4);   // GAMMA_MODE latches at the next decision line
		fGammaLoads++;
	}
	void reloadGamma() { if (!fGammaOn) return; dispLock(); loadGammaLocked(); dispUnlock(); }

	uint32_t rd(uint32_t off) const { return *(volatile uint32_t *)(fRegs + off); }
	void wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(fRegs + off) = v; }
	int auxXfer(uint32_t ctl, const uint8_t *tx, uint32_t txn, uint8_t *rx, uint32_t rxmax);
	int i2cAux(uint32_t ctl, uint8_t req, const uint8_t *data, uint32_t len, uint8_t *out, uint8_t addr = 0x50);
public:
	int dpcd(uint32_t addr, uint8_t *buf, uint32_t len, bool write);
private:
	bool readEdid(uint32_t ctl);
	void probeEdid();
	// Display sleep turns the plane off, so the panel shows the pipe's black background as on any Mac whose display
	// sleeps; left on, the monitor kept the last frame and the machine looked frozen. Pipe, transcoder and DP link stay
	// up, so waking needs no link training. Plane registers latch on the PLANE_SURF write.
	void blank(bool off) {
		if (fPipe < 0 || !fRegs || (off == fBlanked && !fRestorePending)) return;
		if (!off && fDpmsDown && !fRestorePending) { dpmsWake(); return; }
		dispLock();
		if (fUma && fLife.shutdown.get()) { dispUnlock(); return; }
		if (fUma && (fRestorePending || fSysSuspended)) {
			fBlanked = off;
			if (!off) queueResumeLocked();
			dispUnlock(); return;
		}
		if (fUma && !psrBusReadyLocked("blank")) { dispUnlock(); return; }
		uint32_t ctl = rd(PLANE_CTL(fPipe));
		if (fUma && off && (fHdrSdpOn || fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive))
			suspendHdrOutputLocked();
		if (fUma) layoutRegisters(fLayoutTile4, fLayoutRgha);
		wr(PLANE_CTL(fPipe), (off ? ctl & ~kEnable : ctl | kEnable) & (fUma ? ~(1u << 9) : ~0u));
		wr(PLANE_SURF(fPipe), rd(PLANE_SURF(fPipe)));
		push(5);
		fBlanked = off;
		// A flip armed just before display sleep cannot rely on another VBL.
		// Complete that cookie as abandoned, never as a successful latch.
		if (fUma && off) abortPend();
		if (fPanel.maximum && fPanel.active && !fSysSuspended && !panelRestore(off ? 0 : fPanel.raw))
			FBLOG("blank: AUX brightness verification failed (off=%d)", off);
		cursorRefresh();   // hidden while asleep
		if (!off && fHdrReady && fDegammaLut.enabled) loadDegammaLocked();
		if (!off && fGammaOn) loadGammaLocked();   // the table must still be there after the display wakes
		if (fUma && !off && fHdrReady && (fHdrModeActive || fPlaneRgha))
			updateHdrOutputLocked(fHdrModeActive, fPlaneRgha);
		if (fUma && !off && fInternalPanel && fPipe == 0 && fRegs && !fSysSuspended && !fRestorePending &&
		    fBpc10.needsUnblankReapply(rd(TRANS_DDI_FUNC_CTL(0))))
			applyBpc10Locked("unblank");
		if (fUma && !off) psrSyncLocked("unblank");
		dispUnlock();
		if (fUma && off) flipCheck();   // completion can re-enter scanout
		FBLOG("display %s", off ? "asleep: plane off" : "awake: plane on");
		// DPMS (debug.intelxefb_dpms=1): asleep also takes the output down -- transcoder, DDI, PLL off, the sink in D3 -- as
		// Linux's crtc disable does; the wake is a full modeset at the same mode (dpmsWake). Off by default until tested.
		if (!fUma && off && gDpms && fAux) {
			int r = linkAction(IntelXeLink::kPowerDown);
			fDpmsDown = r == 0;
			FBLOG("dpms: output %s (%d)", r ? "NOT powered down" : "powered down", r);
		}
	}
	volatile bool fDpmsDown = false;
	void dpmsWake() {
		dispLock(); fBlanked = false; dispUnlock();
		int r = linkAction(IntelXeLink::kModeset);
		if (r) { FBLOG("dpms: wake modeset failed (%d), once more", r); IOSleep(200); r = linkAction(IntelXeLink::kModeset); }
		fDpmsDown = false;
		dispLock();
		// the power down detached the pipe scaler; a scaled mode programs it (and its plane) again
		if (fModeW != fWidth || fModeH != fHeight) programMode(fModeW, fModeH);
		if (fGammaOn) loadGammaLocked();
		dispUnlock();
		FBLOG("dpms: output %s (%d)", r ? "NOT restored -- debug.intelxefb_link=2 to retry" : "back on", r);
	}
	bool modeSize(IODisplayModeID mode, uint32_t *w, uint32_t *h, uint32_t *vt = nullptr) const {
		if (mode < 1 || mode > fNumModes) return false;
		const intelxeedid::DriverMode &d = fModes[mode - 1];
		*w = d.w; *h = d.h;
		if (vt) *vt = d.vt;
		return true;
	}
	uint32_t refresh16(uint32_t vt) const {
		return (fPclk && fHT && vt) ? (uint32_t)((fPclk << 16) / ((uint64_t)fHT * vt)) : fRefresh16;
	}
	// LRR: TRANS_VBLANK, TRANS_VSYNC, then TRANS_VTOTAL, which latches at the transcoder's vblank (the sync pulse stays,
	// the back porch grows); then the VBL timer's period.
	void programVTotal(uint32_t vt) {
		const bool vrr = fVrrOn;   // Linux changes timings only with VRR off (intel_vblank_evade_init's warning)
		if (vrr) vrrDisableLocked("refresh mode change");
		programVTotalFixed(vt);
		if (vrr) vrrEnableLocked();
	}
	void programVTotalFixed(uint32_t vt) {
		int t = fPipe;
		uint32_t vb = rd(VBLANK(t));
		wr(VBLANK(t), (vt - 1) << 16 | (vb & 0xFFFF));
		wr(VSYNC(t), rd(VSYNC(t)));
		wr(VTOTAL(t), (vt - 1) << 16 | (fHeight - 1));
		fModeVT = vt;
		if (fPclkCur) fFrameNs = (uint64_t)fHT * vt * 1000000000ull / fPclkCur;
		publishFlipWait();
	}
	// How long NMXAccel lets WindowServer's next present wait for the frame in flight before queueing it: a refresh
	// period and a quarter (NVRMFB publishes the same property for nullmoth's NVIDIA display pipe).
	void publishFlipWait() { setProperty("NVRMFlipWaitUs", (unsigned long long)(fFrameNs * 5 / 4 / 1000), 32); }
	// Initial phase for RGB (skl_scaler_calc_phase, sub 1): -0.5 + scale/2 in u2.13, trip bit when not negative.
	static uint32_t scalerPhase(uint32_t scale) {
		int phase = -0x8000 + (int)(scale / 2);
		uint32_t trip = 0;
		if (phase < 0) phase += 0x10000; else trip = 1;
		return (((uint32_t)phase >> 2) & 0xfffe) | trip;
	}
	// Plane registers first, then the scaler, then PLANE_CTL and PLANE_SURF, whose write arms all of it for the next
	// vblank (skl_program_plane_noarm/_arm). The surface is cleared so the old layout does not flash stretched.
	bool programMode(uint32_t w, uint32_t h) {
		int p = fPipe;
		const uint32_t rb = fUma && w == fWidth && h == fHeight ? fRowBytes : (w * 4 + 63) & ~63u;
		// a mode the firmware's surface cannot hold uses the HiDPI buffer (setDisplayMode allocated it, at most kHomeMax)
		const bool big = (uint64_t)rb * h > (uint64_t)fRowBytes * fHeight;
		if (big && ((!fHomeBo && !fUmaHome) || (uint64_t)rb * h > kHomeMax)) { FBLOG("mode %ux%u: no HiDPI home surface, not programmed", w, h); return false; }
		IOMemoryMap *hm = big ? fHomeMap : fSurfMap;
		if (!hm || hm->getLength() < (size_t)rb * h) return false;
		fHomeBig = big;
		bzero((void *)hm->getVirtualAddress(), (size_t)rb * h);
		__asm__ __volatile__("sfence" ::: "memory");
		l2Flush();
		if (fPlaneTen || fPlaneRgha) { fPlaneTen = false; fPlaneRgha = false; planeLayout(false); }
		else if (fUma) layoutRegisters(false);
		wr(PLANE_STRIDE(p), rb / 64);
		wr(PLANE_POS(p), 0);
		wr(PLANE_SIZE(p), (h - 1) << 16 | (w - 1));
		planeNoarm(p);   // colour key, offset, CUS, PLANE_COLOR_CTL: what icl_plane_update_noarm writes besides the above
		// IntelXeFBScale.h programOrder: a scaler is enabled before the plane is armed; it is detached before the arm
		// (default, as through 0.1.8) or, with debug.intelxefb_scaler_late_detach 1 or GPU scaling on, after it as Linux
		// does (commit_pipe_post_planes, intel_display.c).
		intelxescale::Step steps[3];
		const int nsteps = intelxescale::programOrder(w != fWidth || h != fHeight, intelxescale::lateDetach(gScalerLateDetach, gGpuScale), steps);
		for (int i = 0; i < nsteps; i++) switch (steps[i]) {
		case intelxescale::kScalerOn:
			wr(PS_CTRL(p), PS_SCALER_EN | PS_BINDING_PLANE1);   // normal mode, medium filter
			wr(PS_VPHASE(p), scalerPhase((h << 16) / fHeight));
			wr(PS_HPHASE(p), scalerPhase((w << 16) / fWidth));
			wr(PS_WIN_POS(p), 0);
			wr(PS_WIN_SZ(p), fWidth << 16 | fHeight);
			break;
		case intelxescale::kArm:
			wr(PLANE_CTL(p), fUma ? intelxeuma::control(rd(PLANE_CTL(p)), false) : rd(PLANE_CTL(p)));
			// home: a stage 3 slot holds a frame of the old size (NMXAccel's next flip to one is refused on the size)
			wr(PLANE_SURF(p), homeGgtt() | (rd(PLANE_SURF(p)) & 0xFFFu));
			break;
		case intelxescale::kScalerOff:
			wr(PS_CTRL(p), 0); wr(PS_WIN_POS(p), 0); wr(PS_WIN_SZ(p), 0);   // skl_detach_scaler
			break;
		default: break;
		}
		push(6);
		abortPend();
		if (fUma) traceFrame(0);
		fModeW = w; fModeH = h; fModeRB = rb;
		// the cursor follows the new scale factor
		if (fCurReady) { IOLockLock(fCurImgLock); cursorRender(); IOLockUnlock(fCurImgLock); cursorRefresh(); }
		return true;
	}
	// Hotplug by polling the south display's live HPD state (MTL+ SDE: DDI A/B bits 17:16, TC1-TC4 bits 27:24, enabled
	// by the firmware: SHOTPLUG_CTL_TC 0x8888): only without the display interrupt, or for a pin masked after a storm
	// (intel_hpd_irq_storm_switch_to_polling). A level poll sees neither short pulses nor a quick unplug/replug; the
	// interrupt path (hpdWork) does. When the panel's own port goes away and comes back, its link is gone: retrain it on
	// a thread call (about 150 ms, the sink's long-pulse case in intel_dp_detect / intel_dp_retrain_link).
	void pollHpd() {
		if (fUma) return;
		uint32_t live = rd(SDEISR) & kHpdPins;
		if (live == fHpd) return;
		FBLOG("hotplug: live ports 0x%08x -> 0x%08x (polled)", fHpd, live);
		const uint32_t panel = fHpdPin ? fHpdPin : fHpdPanel;
		if (fHpd == ~0u) fHpdPanel = live;
		else if (panel && !(fHpd & panel) && (live & panel) && fReplug) thread_call_enter(fReplug);
		if (fPipeBAllowed && fPipeBCall && fHpd != ~0u && ((fHpd ^ live) & ~panel)) thread_call_enter(fPipeBCall);   // another connector
		fHpd = live;
		setProperty("IntelXeFBHotplugLive", live, 32);
	}
	bool hpdPolling() const { return !fIrqOn || fHpdStormMask; }
	static void replugFire(thread_call_param_t p0, thread_call_param_t) {
		IntelXeFramebuffer *me = (IntelXeFramebuffer *)p0;
		if (me->fStopping || me->fDpmsDown) return;   // asleep with the output off: the wake modesets anyway
		IOSleep(500);   // let the sink's AUX come up after its hotplug pulse
		int r = me->linkAction(1);
		if (r && !me->fStopping) r = me->linkAction(2);
		if (!r && !me->fStopping) me->reloadGamma();
		FBLOG("hotplug: panel back, link %s (%d)", r ? "NOT restored" : "retrained", r);
		if (!me->fStopping) me->hpdDetect("panel back (polled)", false);   // edidhpd: the EDID again, and the retries
	}
	uint64_t pte(uint32_t ggtt) const { return *(volatile uint64_t *)(fRegs + kGsm + (ggtt >> 12) * 8); }
	bool adoptFirmwareMode(IOPhysicalAddress barBase, IOPhysicalLength barLen);
	// Adopt the existing linear home layout only when it exactly matches
	// planeLayout(false). A first NMX home request can then complete without
	// rewriting watermarks, the plane, the scaler or the GOP surface.
	bool inheritGopLocked() {
		if (!fUma || !fInternalPanel || fPipe != 0 || !fRegs || fBlanked || fRestorePending ||
		    fPlaneTen || fPlaneRgha || fHomeBig || fSysSuspended) return false;
		const uint32_t ctl = rd(PLANE_CTL(0)), conf = rd(TRANSCONF(0)), ddi = rd(TRANS_DDI_FUNC_CTL(0));
		if (!(conf & xebpc10::kTransconfState) ||
		    (ddi & (kEnable | xebpc10::kFuncPortMask | xebpc10::kFuncModeMask)) !=
		        (kEnable | xebpc10::kFuncPortDdiA | xebpc10::kFuncModeDpSst)) return false;
		uint32_t desired = intelxeuma::control(ctl, false);
		if (ctl == ~0u || conf == ~0u || !xehdr::applyPlaneCtlFormat(desired, xehdr::kFourccBgra, false, desired))
			return false;
		const xelife::GopPlane gop{fWidth, fHeight, fRowBytes, fSurf,
		    (rd(HTOTAL(0)) & 0xffffu) + 1, (rd(VTOTAL(0)) & 0xffffu) + 1,
		    rd(PLANE_SIZE(0)), rd(PLANE_STRIDE(0)), rd(PLANE_POS(0)), rd(PLANE_OFFSET(0)),
		    rd(0x701c0), surfArmed(), surfLive(), (conf & ctl & kEnable) != 0,
		    ctl == desired, (rd(PS_CTRL(0)) & PS_SCALER_EN) != 0};
		if (!gop.reusable()) return false;
		for (unsigned i = 0; i < 9; ++i)
			if (rd(umaWmAddress(i)) != fLinearWm.reg[i]) return false;
		fLayoutKnown = true;
		fPlanePitch = fRowBytes;
		return true;
	}
	// Microseconds since the pipe's last start of vblank, or ~0u when the timestamps do not look live.
	uint32_t usSinceVblank() const {
		return intelxepace::phaseUs([this] { return rd(FRMTMSTMP(fPipe)); },
		                            [this] { return rd(TIMESTAMP_CTR); }, fFrameNs);
	}
	// The callback runs once per scanned-out frame (frame counter changed), just after the start of vblank: the next
	// deadline is the pipe's own next vblank (+50 us so its timestamp has latched), not a free-running period.
	static void vblFire(thread_call_param_t p0, thread_call_param_t) {
		IntelXeFramebuffer *me = (IntelXeFramebuffer *)p0;
		if (me->fStopping) return;
		if (me->fUma) {
			IOSimpleLockLock(me->fFlipLock);
			if (!me->fVblWake.begin()) { IOSimpleLockUnlock(me->fFlipLock); return; }
			me->fVblFromIrq = me->fVblWake.pending;
			if (me->fVblFromIrq) ++me->fIrqKicks; // runs, independent of merged IRQ count
			const auto at = me->fVblWake.take();
			IOSimpleLockUnlock(me->fFlipLock);
			me->fVblStarted = mach_absolute_time();
			me->fVblQueueUs = at ? phaseLatency(gPhase.irq, at, me->fVblStarted) : 0;
			// Rollback can change the clock. Select the timer path only afterwards.
			me->serviceFault();
		}
		if (!me->fStopping) vblRun(me);
		if (me->fUma) {
			IOSimpleLockLock(me->fFlipLock);
			const bool notify = me->fVblWake.finish();
			IOSimpleLockUnlock(me->fFlipLock);
			if (notify) {
				// Only the last callback at shutdown ever waits on the display mutex.
				me->dispLock();
				IOLockWakeup(me->fDispLock, &me->fVblWake, false);
				me->dispUnlock();
			}
		}
	}
	static void vblRun(IntelXeFramebuffer *me) {
		if (me->fVrrOn) { me->vblFireVrr(); return; }
		uint32_t frame = me->rd(FRMCOUNT(me->fPipe));
		// Stamp the selected frame before trace/flip work can cross a vblank.
		const bool deliver = !me->fVblLocked || frame != me->fLastFrame;
		const uint32_t stamp = me->fUma && deliver ? me->rd(FRMTMSTMP(me->fPipe)) : 0;
		me->fVblRuns++;
		me->irqWatch(frame != me->fLastFrame);
		bool psrIdle = false;
		if (me->fUma && frame != me->fLastFrame && !me->fBlanked && !me->fSysSuspended && !me->fRestorePending) {
			__atomic_store_n(&me->fPsrIdleRecorded, false, __ATOMIC_RELEASE);
			me->notePeriod(stamp);
			me->traceFrame(xft::Scan, frame, stamp);
		} else if (me->fUma && frame == me->fLastFrame && !me->fBlanked && !me->fSysSuspended && !me->fRestorePending && me->psrHwIdle()) {
			psrIdle = true;
			if (!__atomic_exchange_n(&me->fPsrIdleRecorded, true, __ATOMIC_ACQ_REL))
				me->traceFrame(xft::PsrIdle, frame, me->rd(FRMTMSTMP(me->fPipe)));
		}
		if (gFlipFirst) me->flipCheck();   // presentcost: the flip's completion first (the call below then finds nothing)
		if (me->fStopping) return;
		if (deliver) {
			if (gVrrLogOn && me->fVblLocked) me->evLog(kEvFrame, (uint16_t)(frame - me->fLastFrame), frame, 0, me->rd(FRMTMSTMP(me->fPipe)));
			me->fLastFrame = frame;
			me->fLastVblUs = me->fUma ? stamp : me->rd(FRMTMSTMP(me->fPipe));
			me->vblCallClients();
		}
		if (me->fStopping) return;
		if (me->hpdPolling() && ++me->fHpdFrames >= 256) { me->fHpdFrames = 0; me->pollHpd(); }
		me->flipCheck();
		if (me->fStopping) return;
		uint64_t frameUs = me->fFrameNs / 1000, delayNs = me->fFrameNs;
		uint32_t since = me->fVblLocked ? me->usSinceVblank() : ~0u;
		if (psrIdle && !me->pendOn(0)) delayNs = 50000000ull;   // PSR self-refresh idle: back off fallback timer to 50 ms
		else if (me->fIrqOn) delayNs = (uint64_t)((since < frameUs ? frameUs - since : 0) + 1500) * 1000;   // fallback only
		else if (since < frameUs) delayNs = (uint64_t)early((uint32_t)(frameUs - since + 50)) * 1000;
		else if (since != ~0u) delayNs = 50000;   // a vblank is due now
		uint64_t d; nanoseconds_to_absolutetime(delayNs, &d);
		me->rearm(mach_absolute_time() + d, true);
	}
	// The flip in flight is done when PLANE_SURFLIVE shows it. This runs just after the start of vblank, where armed plane
	// registers latch (the flip-done event Linux sends from its vblank work, drm_crtc_send_vblank_event).
	uint32_t fLastFault = 0, fUnder = 0, fPlaneFaults = 0, fAts = 0;
	intelxeuma::FifoGuard fFifo{};
	struct FifoSnapshot {
		uint32_t raw, frame, ctl, vmin, vmax, flip, push, status, status2, plane, ier, imr;
	} fFirstFifo{};
	void appendFifo(char *buf, size_t len) {
		if (!fUma || !fFlipLock) return;
		IOSimpleLockLock(fFlipLock);
		const auto g = fFifo;
		const auto s = fFirstFifo;
		const bool sampling = fIrqOn && g.sample(fFaultTracker.tripped);
		IOSimpleLockUnlock(fFlipLock);
		const size_t n = strlen(buf);
		if (n < len) snprintf(buf + n, len - n, " fifo_masked=%u fifo_sampling=%u fifo_rearms=%u fifo_vrr_blocked=%u fifo_vrr_rollbacks=%u"
		    " fifo_first_iir=%08x fifo_first_frame=%u fifo_first_ctl=%08x fifo_first_vmin=%08x fifo_first_vmax=%08x fifo_first_flipline=%08x"
		    " fifo_first_push=%08x fifo_first_vstatus=%08x fifo_first_status2=%08x fifo_first_plane=%08x fifo_first_ier=%08x fifo_first_imr=%08x",
		    g.masked, sampling, g.rearms, g.blocked, g.rollbacks, s.raw, s.frame, s.ctl, s.vmin, s.vmax, s.flip, s.push, s.status, s.status2, s.plane, s.ier, s.imr);
	}
	uint32_t fFaultTrippedMask = 0;
	intelxeuma::FaultTracker fFaultTracker{}; // protected by fFlipLock (leaf lock)
	// IRQ callback holds the provider lock. Never take dispLock or log here.
	// Aggregates per-frame FIFO underruns and latches hard faults using the exact hardware
	// FRMTMSTMP at interrupt time so delayed VBL consumption can never merge distinct frames.
	// Caller holds fFlipLock across IIR read, W1C and mask changes so an old
	// VRR sample cannot be consumed after the fixed-refresh rearm.
	bool captureFault(uint32_t raw, uint32_t frame) {
		if (raw == ~0u) return false;
		const uint32_t faultBits = raw & intelxeuma::faults;
		if (faultBits) {
			__atomic_store_n(&fLastFault, faultBits, __ATOMIC_RELAXED);
			if (faultBits & intelxeuma::fifo) __atomic_fetch_add(&fUnder, 1, __ATOMIC_RELAXED);
			if (faultBits & intelxeuma::planeFault) __atomic_fetch_add(&fPlaneFaults, 1, __ATOMIC_RELAXED);
			if (faultBits & intelxeuma::atsFault) __atomic_fetch_add(&fAts, 1, __ATOMIC_RELAXED);
		}
		const bool hwTiled = fRegs && fPipe >= 0 && ((rd(PLANE_CTL(fPipe)) & (7u << 10)) == (5u << 10));
		const bool tiled = hwTiled || (__atomic_load_n(&fLayoutTile4Atomic, __ATOMIC_ACQUIRE) != 0);
		const int p = fPipe;
		if ((faultBits & intelxeuma::fifo) && !fFirstFifo.raw) {
			fFirstFifo = {raw, frame, rd(TRANS_VRR_CTL(p)), rd(TRANS_VRR_VMIN(p)), rd(TRANS_VRR_VMAX(p)),
			    rd(TRANS_VRR_FLIPLINE(p)), rd(TRANS_PUSH(p)), rd(TRANS_VRR_STATUS(p)), rd(TRANS_VRR_STATUS(p) + 0x10),
			    rd(PLANE_CTL(p)), rd(DE_PIPE_IER(p)), rd(DE_PIPE_IMR(p))};
		}
		const bool tripped = fFifo.capture(fFaultTracker, tiled, faultBits, frame, fVrrOn || fVrrArming);
		// ISR -> ~IMR -> IIR -> IER -> CPU. Suppress delivery before W1C,
		// leaving subsequent underruns latched for the next VBlank.
		if (faultBits & intelxeuma::fifo) {
			wr(DE_PIPE_IER(p), fFifo.fifoIer(rd(DE_PIPE_IER(p))));
			wr(DE_PIPE_IMR(p), fFifo.fifoImr(rd(DE_PIPE_IMR(p))));
			(void)rd(DE_PIPE_IMR(p));
		}
		if (faultBits) wr(DE_PIPE_IIR(p), faultBits);
		if (tripped) {
			const uint32_t mask = faultBits ? faultBits : intelxeuma::fifo;
			__atomic_fetch_or(&fFaultTrippedMask, mask, __ATOMIC_RELEASE);
		}
		return tripped;
	}
	uint32_t fFaultCtl = 0, fFaultStride = 0, fFaultSurf = 0, fFaultLive = 0;
	uint32_t fFaultChicken = 0, fFaultDdb = 0, fFaultDptPages = 0, fFaultDstStride = 0;
	void serviceFault() {
		if (!fDispLock || !IOLockTryLock(fDispLock)) return;
		if (!fStopping && !fSysSuspended && !fRestorePending && fPipe >= 0 && fRegs) {
			const int p = fPipe;
			if (fFlipLock) IOSimpleLockLock(fFlipLock);
			if (!fIrqOn) {
				const uint32_t raw = rd(DE_PIPE_IIR(p));
				const uint32_t frame = rd(FRMTMSTMP(p));
				if (raw != ~0u && (raw & intelxeuma::faults)) {
					captureFault(raw, frame);
				} else if (fLayoutTile4) {
					captureFault(0, frame);
				}
			}
			const bool rollback = fFlipLock && !fDpmsDown && fFifo.beginRollback();
			if (fFlipLock) IOSimpleLockUnlock(fFlipLock);
			// fDispLock serializes AUX and timing changes. Never sleep under fFlipLock.
			if (rollback && vrrDisableLocked("fifo underrun") && fUma) psrSyncLocked("fifo rollback");
			if (fPsrState.active && !fPsrState.cleanup && (rd(xepsr::EDP_PSR_IIR(0)) & xepsr::kPsrIrqError)) {
				++fPsrState.sourceErrors;
				fPsrState.fault = true;
				(void)psrDisableLocked("source-error");
				if (!fPsrState.cleanup) fPsrState.lastReason = xepsr::Reason::SourceError;
			}
			if (fUma && p == 0 && fBpc10.active && !fBpc10.settled) {
				const uint32_t curFrame = rd(FRMCOUNT(0));
				const auto sample = bpc10SampleFifo(false);
				const bool hadFifo = sample.under != fBpc10.underBase || (sample.iir & PIPE_FIFO_UNDERRUN);
				if (fBpc10.observeRuntime(curFrame, hadFifo) &&
				    !rollbackBpc10Locked(xebpc10::Reason::RuntimeUnderrun, "serviceFault")) {
					dispUnlock();
					return;
				}
			}
			const uint32_t status = __atomic_load_n(&fFaultTrippedMask, __ATOMIC_ACQUIRE);
			if (status && !fTile4Faulted) {
				if (fUma && !psrDisableLocked("plane-fault")) { dispUnlock(); return; }
				fTile4Faulted = true;
				fFaultCtl = rd(PLANE_CTL(p));
				fFaultStride = rd(PLANE_STRIDE(p));
				fFaultSurf = surfArmed();
				fFaultLive = surfLive();
				fFaultChicken = rd(0x7026c + (uint32_t)p * 4096);
				fFaultDdb = rd(PLANE_BUF_CFG1(p));
				for (uint32_t i = 0; i < (uint32_t)kSlots; ++i) {
					const Slot &sl = fSlot[i];
					if (sl.used && sl.dpt && fFaultLive == kSlotGgtt + i * kSlotSpan) {
						fFaultDptPages = sl.mappedBytes() >> 12;
						fFaultDstStride = sl.dptDstStride;
						break;
					}
				}
				traceFrame(xft::Fault | xft::Tile4, rd(FRMCOUNT(p)), rd(FRMTMSTMP(p)));
				FBLOG("Tile4 fallback IIR=%x IER=%x IMR=%x CTL=%x STRIDE=%x SURF=%x LIVE=%x CHICKEN=%x DDB=%x WM=%x/%x/%x/%x/%x/%x SAGV=%x/%x TRANS=%x",
				    status, rd(DE_PIPE_IER(p)), rd(DE_PIPE_IMR(p)), fFaultCtl, fFaultStride, fFaultSurf, fFaultLive,
				    fFaultChicken, fFaultDdb, rd(umaWmAddress(0)), rd(umaWmAddress(1)), rd(umaWmAddress(2)),
				    rd(umaWmAddress(3)), rd(umaWmAddress(4)), rd(umaWmAddress(5)), rd(umaWmAddress(6)), rd(umaWmAddress(7)), rd(umaWmAddress(8)));
				homeLocked();
				if (fTen) checkPackedLocked();
				if (fHdrReady) disableHdrLocked("fault");
				setProperty("IntelXeFBTile4Scanout", kOSBooleanFalse);
			}
		}
		dispUnlock();
	}
public:
	void tileSwitch(int value) {
		dispLock();
		__atomic_store_n(&gTile4, value, __ATOMIC_RELAXED);
		if (fTen && !fStopping && !fSysSuspended && !fRestorePending) checkPackedLocked();
		if (fHdrOptIn && !value && fHdrReady && !fStopping && !fSysSuspended && !fRestorePending)
			disableHdrLocked("tile4-disabled");
		if (!value && fLayoutTile4 && !fStopping && !fSysSuspended && !fRestorePending) homeLocked();
		setProperty("IntelXeFBTile4Scanout", tileReady() ? kOSBooleanTrue : kOSBooleanFalse);
		dispUnlock();
	}
	void copyVrrTrace(Trace &out) {
		if (!fFlipLock) return;
		IOSimpleLockLock(fFlipLock);
		out = fVrrTrace;
		IOSimpleLockUnlock(fFlipLock);
	}
	void panelSnapshot(char *buf, size_t len) {
		if (!fUma || fAuxPort != 0 || !fDispLock) { strlcpy(buf, "internal=0", len); return; }
		dispLock();
		const int p = fPipe;
		const bool live = !fStopping && !fSysSuspended && !fRestorePending && !fDpmsDown && fRegs && p >= 0 && p < 4 &&
		                  (rd(0x46070) & (1u << 30)) && (rd(TRANSCONF(p)) & kEnable);
		const uint32_t offset = (uint32_t)p * 4096;
		const uint32_t ddi = live ? rd(TRANS_DDI_FUNC_CTL(p)) : 0;
		const unsigned bpc[] = {8, 10, 6, 12, 0, 0, 0, 0};
		const uint32_t misc = live ? rd(0x70030 + offset) : 0;
		const uint32_t dsc = live ? rd(0x78004 + offset / 8) : 0;
		const auto &m = fHdr;
		snprintf(buf, len, "internal=%u pipe=%d live=%u ddi=%08x bpc=%u lanes=%u hsync_pos=%u vsync_pos=%u msa=%08x pipe_misc=%08x dither=%u "
		    "plane=%08x color=%08x csc=%08x gamma=%08x data_mn=%08x/%08x link_mn=%08x/%08x psr=%u psr2=%u fbc=%u dsc=%u dss2=%08x "
		    "rx_valid=%03x rate=%02x max_lanes=%u d005=%02x d007=%02x d070=%02x d071=%02x d060=%02x d090=%02x d340=%02x d344=%02x "
		    "displayid_raw=%04x/%04x/%04x full_mnit=%u peak10_mnit=%u min_mnit=%u colors=%04x eotf=%02x types=%02x cta_raw=%02x/%02x/%02x cta_max=%u cta_avg=%u cta_min_mnit=%u "
		    "range=%u-%u vmin=%u vmax=%u guard=%u reason=%s allowed=%u on=%u failures=%u rollback_fail=%u ten=%u plane10=%u "
		    "ctm_allowed=%u ctm_active=%u ctm_loads=%u ctm_id=%u ctm_fail=%u ctm_regs=%08x/%08x/%08x/%08x/%08x/%08x "
		    "suspended=%u pending=%u wake_reason=%u before_us=%u after_us=%u before_color_csc_gamma_lut=%08x/%08x/%08x/%u wake_color_csc_gamma=%08x/%08x/%08x lut=%u target=%u readback=%u valid=%u retries=%u aux_failures=%u",
		    fInternalPanel, p, live, ddi, live ? bpc[(ddi >> 20) & 7] : 0, live ? ((ddi >> 1) & 7) + 1 : 0, (ddi >> 16) & 1, (ddi >> 17) & 1,
		    live ? rd(0x60410 + offset) : 0, misc, (misc >> 4) & 1, live ? rd(PLANE_CTL(p)) : 0, live ? rd(PLANE_COLOR_CTL(p)) : 0,
		    live ? rd(PIPE_CSC_MODE(p)) : 0, live ? rd(GAMMA_MODE(p)) : 0, live ? rd(TRANS_DATA_M1(p)) : 0, live ? rd(TRANS_DATA_N1(p)) : 0,
		    live ? rd(TRANS_LINK_M1(p)) : 0, live ? rd(TRANS_LINK_N1(p)) : 0, live ? rd(0x60800 + offset) >> 31 : 0,
		    live ? rd(0x60900 + offset) >> 31 : 0, live ? rd(0x43208) >> 31 : 0, !!(dsc & 0x80008000u), dsc,
		    fRxValid, fRx[0], fRx[1] & 31, fRx[2], fRx[3], fRx[4], fRx[5], fRx[6], fRx[7], fRx[8], fRx[9],
		    m.full, m.peak, m.minimum, intelxebl::milliNits(m.full), intelxebl::milliNits(m.peak), intelxebl::milliNits(m.minimum), m.colors, m.eotf, m.types,
		    m.maxCode, m.avgCode, m.minCode, intelxebl::ctaNits(m.maxCode), intelxebl::ctaNits(m.avgCode), m.ctaMinMilli(),
		    fProbedLo, fProbedHi, fNativeRange.min, fNativeRange.max, fNativeRange.guard, fVrrReason, fVrrAllowed, fVrrOn, fVrrFailures, fVrrRollbackFailures, fTen, fPlaneTen,
		    fCtmAllowed, fCtm.active, fCtmLoads, fCtmIdentity, fCtmFailures, fCtm.coeff[0], fCtm.coeff[1], fCtm.coeff[2], fCtm.coeff[3], fCtm.coeff[4], fCtm.coeff[5],
		    fSysSuspended, fRestorePending, fWakeReason, fBeforeUs, __atomic_load_n(&fAfterUs, __ATOMIC_RELAXED), fBeforeColor, fBeforeCsc, fBeforeGamma, fBeforeLut,
		    fWakeColorCtl, fWakeCscMode, fWakeGammaMode, fGammaOn, fPanelGoal, gBacklight.readback.get(), gBacklight.valid.get(), fPanelRetries, fPanelFailures);
		const size_t used = strlen(buf);
		if (used < len) {
			snprintf(buf + used, len - used, " dmc_optin=%u dmc_loaded=%u dmc_ver=%u.%u psr_optin=%u psr_active=%u psr_idle=%u"
			    " hdr_optin=%u hdr_ready=%u hdr_active=%u rgha_flips=%u degamma=%u ctm_v2=%u sdp=%u aux_hdr=%u"
			    " bpc10_optin=%u bpc10_active=%u bpc10_rollbacks=%u bpc10_reason=%s edid_bpc=%u bpc10_vrr_ctl=%08x",
			    (unsigned)fDmcOptIn, (unsigned)fDmcState.loaded, fDmcState.versionMajor(), fDmcState.versionMinor(),
			    (unsigned)fPsrOptIn, (unsigned)fPsrState.active, (unsigned)(live && psrHwIdle()),
			    (unsigned)fHdrOptIn, (unsigned)fHdrReady, (unsigned)fHdrActive, fHdrRghaFlips,
			    (unsigned)fDegammaLut.enabled, (unsigned)fCtmV2On, (unsigned)fHdrSdpOn, (unsigned)fHdrAuxOn,
			    (unsigned)fBpc10OptIn, (unsigned)fBpc10.active, fBpc10.rollbacks,
			    xebpc10::reasonName(fBpc10.reason), fBpc10.edidBpc,
			    live ? rd(TRANS_VRR_CTL(p)) : 0u);
		}
		appendFifo(buf, len);
		dispUnlock();
	}
	void hdrStats(char *buf, size_t len) {
		if (!fUma || !fDispLock) { strlcpy(buf, "optin=0 ready=0 fail_reason=not-uma", len); return; }
		dispLock();
		snprintf(buf, len,
		    "optin=%u ready=%u active=%u rgha_flips=%u degamma_on=%u degamma_loads=%u ctm_v2_on=%u ctm_v2_loads=%u "
		    "sdp_on=%u aux_hdr_on=%u aux_nits=%u fail_reason=%s",
		    (unsigned)fHdrOptIn, (unsigned)fHdrReady, (unsigned)fHdrActive, fHdrRghaFlips,
		    (unsigned)fDegammaLut.enabled, fDegammaLoads, (unsigned)fCtmV2On, fCtmV2Loads,
		    (unsigned)fHdrSdpOn, (unsigned)fHdrAuxOn, (unsigned)fAuxHdr.sdrWhiteNits,
		    fHdrFailReason ? fHdrFailReason : "unknown");
		dispUnlock();
	}
	void tcDiag(char *buf, size_t len) {
		if (!fUma || !fDispLock) { strlcpy(buf, "uma=0", len); return; }
		dispLock();
		if (fStopping || fSysSuspended || fRestorePending || !fRegs) {
			dispUnlock();
			strlcpy(buf, "live=0 reason=inactive", len);
			return;
		}
		// Strictly read-only MMIO snapshot (zero writes) for MTL Display 14.00 HDMI / USB-C topology diagnosis.
		const uint32_t sdeIsr    = rd(SDEISR);
		const uint32_t southCh1  = rd(SOUTH_CHICKEN1);
		const uint32_t shpdDdi   = rd(SHOTPLUG_CTL_DDI);
		const uint32_t shpdTc    = rd(SHOTPLUG_CTL_TC);
		const uint32_t picaIsr   = rd(intelxetc::kPicaInterruptIsr);
		const uint32_t ddiA      = rd(intelxetc::ddiBufCtlReg(intelxetc::kPortA));
		const uint32_t ddiB      = rd(intelxetc::ddiBufCtlReg(intelxetc::kPortB));
		const uint32_t transDdi0 = rd(intelxetc::transDdiFuncCtlReg(0));
		const uint32_t transDdi1 = rd(intelxetc::transDdiFuncCtlReg(1));
		const uint32_t transDdi2 = rd(intelxetc::transDdiFuncCtlReg(2));
		const uint32_t transDdi3 = rd(intelxetc::transDdiFuncCtlReg(3));
		uint32_t fiaDpsp[2], fiaDppms[2], fiaDpcsss[2], fiaPa1[2];
		for (int f = 0; f < 2; ++f) {
			fiaDpsp[f]   = rd(intelxetc::portTxDflexDpsp(f));
			fiaDppms[f]  = rd(intelxetc::portTxDflexDppms(f));
			fiaDpcsss[f] = rd(intelxetc::portTxDflexDpcsss(f));
			fiaPa1[f]    = rd(intelxetc::portTxDflexPa1(f));
		}
		uint32_t tcBufCtl1[4], tcDdiCtl[4], tcDdiSt[4];
		for (int tc = 0; tc < 4; ++tc) {
			tcBufCtl1[tc] = rd(intelxetc::tcPortBufCtl1(tc));
			tcDdiCtl[tc]  = rd(intelxetc::ddiBufCtlReg(intelxetc::kPortTc1 + tc));
			tcDdiSt[tc]   = rd(intelxetc::tcssDdiStatusReg(tc));
		}
		dispUnlock();
		int off = snprintf(buf, len,
		    "live=1 sde_isr=%08x south_ch1=%08x shpd_ddi=%08x shpd_tc=%08x pica_isr=%08x\n"
		    "ddi_a=%08x(hpd=%u) ddi_b=%08x(hpd=%u) trans_ddi=%08x/%08x/%08x/%08x\n",
		    sdeIsr, southCh1, shpdDdi, shpdTc, picaIsr,
		    ddiA, (unsigned)((sdeIsr & intelxetc::sdeDdiLiveBit(intelxetc::kPortA)) != 0u),
		    ddiB, (unsigned)((sdeIsr & intelxetc::sdeDdiLiveBit(intelxetc::kPortB)) != 0u),
		    transDdi0, transDdi1, transDdi2, transDdi3);
		for (int tc = 0; tc < 4 && off > 0 && (size_t)off < len; ++tc) {
			const int f = tc / 2;
			const auto d = intelxetc::decodeTcDiagPort(tc, picaIsr, sdeIsr,
			    fiaDpsp[f], fiaDppms[f], fiaDpcsss[f], fiaPa1[f], tcBufCtl1[tc], tcDdiCtl[tc], tcDdiSt[tc]);
			off += snprintf(buf + off, len - (size_t)off,
			    "TC%d(FIA%d.%d): state=%s pin=%s lanes=%u(mask=0x%x) owned=0x%x rev=%u flip=%u own=%u tbt_io=%u pwr=%u rdy=%u ddi=%u "
			    "ddi_st=%08x dpsp=%08x dppms=%08x dpcsss=%08x pa1=%08x buf1=%08x ddi_ctl=%08x%s",
			    tc + 1, f, d.fiaIdx, intelxetc::tcModeName(d.mode, d.fiaCold),
			    intelxetc::pinAssignmentName(d.pin), (unsigned)d.lanes.maxLanes, (unsigned)d.lanes.laneMask,
			    (unsigned)d.ownedLaneMask, (unsigned)d.reversal, (unsigned)d.cableFlipped, (unsigned)d.phyOwned,
			    (unsigned)d.tbtIo, (unsigned)d.tcssPowered, (unsigned)d.phyReady, (unsigned)d.ddiEnabled,
			    tcDdiSt[tc], fiaDpsp[f], fiaDppms[f], fiaDpcsss[f], fiaPa1[f], tcBufCtl1[tc], tcDdiCtl[tc],
			    tc < 3 ? "\n" : "");
		}
	}
	void dmcStats(char *buf, size_t len) {
		if (!fUma || !fDispLock) { strlcpy(buf, "enabled=0 reason=not-uma", len); return; }
		dispLock();
		const uint32_t dcEn = (!fStopping && !fSysSuspended && !fRestorePending && fRegs) ? rd(xedmc::kDcStateEnReg) : 0u;
		const auto &s = fDmcState;
		snprintf(buf, len,
		    "enabled=%u embedded=%u parsed=%u loaded=%u ver=%u.%u date=%08x main_bytes=%u pipe_a_bytes=%u "
		    "main_handlers=%u pipe_a_handlers=%u handlers=%u writes=%u loads=%u failures=%u "
		    "main_mmio=%08x pipe_a_mmio=%08x digest=%08x dc_state_en=%08x reason=%s "
		    "dc_requested=%u dc_allowed=%u dc_enables=%u dc_disables=%u dc_failures=%u dc_reason=%s dc5_count=%u",
		    (unsigned)s.enabled, (unsigned)s.embedded, (unsigned)s.parsed, (unsigned)s.loaded,
		    s.versionMajor(), s.versionMinor(), s.date, s.mainSize, s.pipeASize,
		    s.mainHandlers, s.pipeAHandlers, s.handlers, s.writesIssued, s.loads, s.failures,
		    s.mainStartMmio, s.pipeAStartMmio, s.payloadDigest, dcEn, xedmc::failReasonName(s.failReason),
		    fPsrState.req.dc, fPsrState.dc, fPsrState.dcEnables, fPsrState.dcDisables,
		    fPsrState.dcFailures, fPsrState.dcReason,
		    fPsrState.req.dc && s.loaded && !fStopping && !fSysSuspended && !fRestorePending && fRegs
		        ? rd(xepower::kDc5Count) : 0u);
		dispUnlock();
	}
	void psrStats(char *buf, size_t len) {
		if (!fUma || !fDispLock) { strlcpy(buf, "enabled=0 reason=not-uma", len); return; }
		dispLock();
		const bool live = !fStopping && !fSysSuspended && !fRestorePending && fRegs && fPipe == 0;
		const uint32_t ctl = live ? rd(xepsr::EDP_PSR_CTL(0)) : 0u;
		const uint32_t status = live ? rd(xepsr::EDP_PSR_STATUS(0)) : 0u;
		const uint32_t dbg = live ? rd(xepsr::EDP_PSR_DEBUG(0)) : 0u;
		const uint32_t ctl2 = live ? rd(xepsr::EDP_PSR2_CTL(0)) : 0u;
		const uint32_t status2 = live ? rd(xepsr::EDP_PSR2_STATUS(0)) : 0u;
		const uint32_t vblUs = psrVblankUs();
		const auto p2 = xepsr::validatePsr2Params(fPsrCaps, fWidth, fHeight, vblUs);
		const bool idle = live && xepsr::isIdleFromHardware(ctl, status, ctl2, status2);
		const auto &c = fPsrCaps;
		const auto &s = fPsrState;
		snprintf(buf, len,
		    "enabled=%u eligible=%u supported=%u psr2_supported=%u y_coord=%u et=%u psr2_ready=%u "
		    "no_train_exit=%u setup_us=%u vblank_us=%u active=%u idle=%u vrr_on=%u vrr_blocked=%u "
		    "enables=%u disables=%u exits=%u timeouts=%u aux_failures=%u idle_samples=%u "
		    "ctl=%08x status=%08x debug=%08x psr2_ctl=%08x psr2_status=%08x d070=%02x d071=%02x dpcd170=%02x reason=%s "
		    "requested=%u psr2_active=%u psr2_reason=%s alpm=%02x su_x=%u su_y=%u latency=%u link=%02x/%u "
		    "man_trk=%08x fallbacks=%u cleanup=%u source_errors=%u dc_allowed=%u",
		    (unsigned)fPsrOptIn, (unsigned)(fUma && fInternalPanel && fPipe == 0),
		    (unsigned)c.psr1Supported, (unsigned)c.psr2Supported, (unsigned)c.yCoordSupported,
		    (unsigned)c.earlyTransportSupported, (unsigned)p2.ready, (unsigned)c.noTrainOnExit,
		    (unsigned)c.setupTimeUs, vblUs, (unsigned)s.active, (unsigned)idle, (unsigned)fVrrOn,
		    (unsigned)s.vrrBlocked, s.enables, s.disables,
		    __atomic_load_n(&fPsrExits, __ATOMIC_RELAXED), s.exitTimeouts, s.auxFailures,
		    __atomic_load_n(&fPsrIdleSamples, __ATOMIC_RELAXED),
		    ctl, status, dbg, ctl2, status2, c.raw070, c.raw071, s.lastDpcd170,
		    xepsr::reasonName(s.lastReason), s.req.psr, (unsigned)s.psr2Active, s.psr2Reason,
		    c.raw02e, s.sink.x, s.sink.y, s.sink.latency, s.sink.rate, s.sink.lanes,
		    live && fPsrOptIn ? rd(xepower::kManTrk) : 0u, s.fallbacks, (unsigned)s.cleanup, s.sourceErrors, s.dc);
		dispUnlock();
	}
	void tileStats(char *buf, size_t len) {
		dispLock();
		const int n = snprintf(buf, len, "dpt_enabled=%u plane_chicken=0x%x wm0_lin=0x%x wm0_t4=0x%x t4_flips=%u underruns=%u plane_faults=%u ats_faults=%u fault_fallback=%u iir=0x%x",
		    (unsigned)intelxeuma::usesDpt(true, true, fChicken), fChicken, fLinearWm.reg[0], fTileWm.reg[0], fTileFlips,
		    __atomic_load_n(&fUnder, __ATOMIC_RELAXED), __atomic_load_n(&fPlaneFaults, __ATOMIC_RELAXED), __atomic_load_n(&fAts, __ATOMIC_RELAXED),
		    (unsigned)fTile4Faulted, __atomic_load_n(&fLastFault, __ATOMIC_RELAXED));
		if (fTile4Faulted && n > 0 && (size_t)n < len)
			snprintf(buf + n, len - (size_t)n, " fault_ctl=0x%x fault_stride=0x%x fault_surf=0x%x fault_live=0x%x fault_ddb=0x%x"
			    " fault_chicken=0x%x fault_dpt_pages=%u fault_dst_stride=%u",
			    fFaultCtl, fFaultStride, fFaultSurf, fFaultLive, fFaultDdb, fFaultChicken, fFaultDptPages, fFaultDstStride);
		appendFifo(buf, len);
		dispUnlock();
	}
private:
	void flipCheck() {
		if (!fFlipLock || !fPend.on) return;
		Pend p = {};
		int st = 1;
		IOSimpleLockLock(fFlipLock);
		if (fPend.on) {
			if (fPend.aborted) st = -2;
			else if (surfLive() == fPend.ggtt) st = 0;
			else if (mach_absolute_time() - fPend.t0 > fPend100ms) st = -1;
			if (st <= 0) { p = fPend; fPend = {}; }
		}
		IOSimpleLockUnlock(fFlipLock);
		if (st > 0 || !p.done) return;
		if (fUma) {
			uint64_t ns = 0;
			absolutetime_to_nanoseconds(mach_absolute_time() - p.t0, &ns);
			uint32_t flags = p.traceFlags | (st == 0 ? xft::Present : st == -1 ? xft::Timeout : xft::Aborted);
			if ((flags & xft::Tile4) && fTile4Faulted) flags |= xft::Fault;
			if (fSysSuspended || fBlanked || st == -2) traceFrame(flags | xft::Aborted);
			else traceJoined(flags, rd(FRMCOUNT(fPipe)), rd(FRMTMSTMP(fPipe)), (uint32_t)(ns / 1000), p.cookie);
		}
		evLog(kEvFlipDone, (uint16_t)(st + 8), p.ggtt, 0);
		if (st == 0) {
			fFlips++;
			if (fUma) {
				if (!(p.traceFlags & xft::Home) && !fLife.firstFlip.get()) fLife.firstFlip.mark(xelife::nowUs());
				uint64_t since = __atomic_load_n(&fAwaitFlipSince, __ATOMIC_ACQUIRE);
				if (since && p.t0 >= since && __atomic_compare_exchange_n(&fAwaitFlipSince, &since, 0, false,
				        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
					__atomic_fetch_add(&gUmaFirstFlips, 1, __ATOMIC_RELAXED);
			}
			if (fVrrOn) fVblStats.flips.add(usNow());
			const uint32_t since = fVblLocked ? usSinceVblank() : ~0u;
			if (since != ~0u) fLatFlip.add(since);
		}
		else if (st == -1 && fFlipLate++ < 8) FBLOG("flip to 0x%x not on the panel after 100 ms (armed 0x%x live 0x%x)", p.ggtt, surfArmed(), surfLive());
		p.done(p.ctx, p.cookie, st);
	}
public:
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	// MMIO read for debug.intelxefb_peek: registers below the GGTT only, 4-byte aligned. Never writes.
	bool peek(uint32_t off, uint32_t *v) const {
		if (!fRegs || (off & 3) || off >= kGsm) return false;
		*v = rd(off);
		return true;
	}
#endif
	// debug.intelxefb_mode: program a mode's plane and scaler without WindowServer (hardware test from a remote shell;
	// WindowServer keeps drawing its own mode until it is told). setDisplayMode is the real path.
	bool testMode(IODisplayModeID mode) {
		if (!intelxescale::allowDebugMode(fUma)) return false;
		uint32_t w, h, vt;
		if (!fRegs || fPipe < 0 || !modeSize(mode, &w, &h, &vt)) return false;
		dispLock();
		if (fStopping) { dispUnlock(); return false; }
		if (vt != fModeVT) programVTotal(vt);
		if (w != fModeW || h != fModeH) programMode(w, h);
		fMode = mode;
		dispUnlock();
		FBLOG("test mode %d: %ux%u, vertical total %u", (int)mode, w, h, vt);
		return true;
	}
	int currentMode() const { return (int)fMode; }
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	bool poke(uint32_t off, uint32_t v) {
		if (fUma) return false;
		if (!fRegs || (off & 3) || off < 0x40000 || off >= 0x200000) return false;
		wr(off, v);
		FBLOG("poke 0x%x = 0x%08x", off, v);
		return true;
	}
#endif
	// debug.intelxefb_link: one IntelXeLink action on the adopted pipe's output (0 dump, 1 retrain, 2/3 full modeset), under
	// the display lock so that a display sleep or mode change waits for it. Never called from anywhere else.
	static int dpcdThunk(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len, bool write) {
		return ((IntelXeFramebuffer *)ctx)->dpcd(addr, buf, len, write);
	}
	int linkAction(int action) {
		if (fUma) return ENOTSUP;
		if (!fRegs || fPipe < 0) return -1;
		if (!fAux) { FBLOG("link: no AUX channel answered at start (no EDID), nothing to train over"); return -1; }
		dispLock();
		// the link actions take the transcoder down: VRR goes off first (as Linux disables it before a modeset) and
		// comes back only when the link did; a failed action leaves fixed refresh, the recovery state
		const bool readOnly = action == IntelXeLink::kDump || action == IntelXeLink::kSave;
		const bool vrr = fVrrOn && !readOnly;
		if (vrr) vrrDisableLocked("link action");
		const bool park = !readOnly && fCurReady;   // IntelXeLink runs only with the cursor off
		if (park) { cursorPark(true); IOSleep(25); }
		IntelXeLink link(fRegs, fAux, dpcdThunk, this);
		int r = link.run(action, fPipe, !fBlanked);
		if (park) cursorPark(false);
		if (r == 0 && action != IntelXeLink::kPowerDown && (vrr || vrrWanted())) vrrEnableLocked();
		dispUnlock();
		return r;
	}
	// debug.intelxefb_thumb / _crop (v10l): what the plane really scans out. The surface is PLANE_SURFLIVE's GGTT address
	// (the firmware's surface, or a scan-out slot NMXAccel bound, whose buffer the Metal plugin placed in VRAM above
	// the BAR2 window), its size and pitch from the mode or the slot; its bytes are found through the GGTT the way the
	// plane finds them: each 4 KB page's PTE gives its DPA. Runs inside the 1 GB BAR2 window are read by the CPU, the rest
	// by IntelXe.kext's copy engine ("intelxeVramRead", kernel rb7e; without it those pages read as 0). Slow, test only.
	bool liveGeom(uint32_t *ggtt, uint32_t *w, uint32_t *h, uint32_t *rb) const {
		if (!fModeW || !fModeH || fPipe < 0) return false;
		*ggtt = homeGgtt(); *w = fModeW; *h = fModeH; *rb = fModeRB;
		const uint32_t live = surfLive();
		for (int i = 0; i < kSlots; i++)
			if (fSlot[i].used && live == kSlotGgtt + (uint32_t)i * kSlotSpan) {
				*ggtt = live; *w = fSlot[i].w; *h = fSlot[i].h; *rb = fSlot[i].pitch;
			}
		return true;
	}
	// bytes [off, off + len) of the surface at GGTT `ggtt` into dst
	bool readGgtt(uint32_t ggtt, uint64_t off, uint64_t len, uint8_t *dst) {
		if (fUma && ggtt != fSurf) return false; // DMA addresses are never BAR offsets
		if (!fRegs || !len) return false;
		const uint64_t p0 = off & ~0xFFFull, p1 = (off + len + 0xFFF) & ~0xFFFull, n = p1 - p0;
		uint8_t *tmp = (uint8_t *)IOMallocZero((size_t)n);
		if (!tmp) return false;
		bool ok = true;
		for (uint64_t a = p0; a < p1 && ok;) {   // runs of pages contiguous in VRAM, all inside or all outside BAR2
			const uint64_t e = pte(ggtt + (uint32_t)a);
			if (!(e & 1) || e == ~0ull) { a += 0x1000; continue; }   // not mapped: zeros
			const uint64_t dpa = e & kPteAddr;
			const bool inBar = dpa + 0x1000 <= fBarLen;
			uint64_t run = 0x1000;
			while (a + run < p1 && run < (8ull << 20)) {
				const uint64_t f = pte(ggtt + (uint32_t)(a + run));
				if (!(f & 1) || f == ~0ull || (f & kPteAddr) != dpa + run || (dpa + run + 0x1000 <= fBarLen) != inBar) break;
				run += 0x1000;
			}
			uint8_t *to = tmp + (a - p0);
			if (inBar) {
				if (IODeviceMemory *m = IODeviceMemory::withRange(fBarBase + dpa, (IOPhysicalLength)run)) {
					if (IOMemoryMap *mm = m->map(kIOMapWriteCombineCache)) {
						const volatile uint32_t *src = (const volatile uint32_t *)mm->getVirtualAddress();
						for (uint64_t k = 0; k < run / 4; k++) ((uint32_t *)to)[k] = src[k];
						mm->release();
					} else ok = false;
					m->release();
				} else ok = false;
			} else {
				IOService *b = intelxe();
				const OSSymbol *sym = OSSymbol::withCString("intelxeVramRead");
				struct { uint32_t version, flags; uint64_t dpa, size; void *dst; } r = { 1, 0, dpa, run, to };
				const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
				if (sym) sym->release();
				if (rr != kIOReturnSuccess && fVramReadFails++ < 4)
					FBLOG("live view: VRAM 0x%llx +%llu KB outside BAR2 not read by IntelXe.kext (0x%x): zeros", dpa, run >> 10, (unsigned)rr);
			}
			a += run;
		}
		if (ok) bcopy(tmp + (off - p0), dst, (size_t)len);
		IOFree(tmp, (size_t)n);
		return ok;
	}
	// debug.intelxefb_crop: a full-resolution cw x ch window at (x0, y0) of the live surface, to compare the scanned-out
	// pixels with a screenshot
	bool crop(uint32_t *out, uint32_t x0, uint32_t y0, unsigned cw, unsigned ch) {
		uint32_t g, w, h, rb;
		if (!liveGeom(&g, &w, &h, &rb)) return false;
		uint32_t *row = (uint32_t *)IOMalloc(rb);
		if (!row) return false;
		bool ok = true;
		for (unsigned y = 0; y < ch && ok; y++) {
			const uint32_t sy = y0 + y < h ? y0 + y : 0;
			ok = readGgtt(g, (uint64_t)sy * rb, rb, (uint8_t *)row);
			for (unsigned x = 0; x < cw; x++) out[y * cw + x] = (x0 + x < w && y0 + y < h) ? row[x0 + x] : 0;
		}
		IOFree(row, rb);
		return ok;
	}
	bool thumb(uint32_t *out, unsigned tw, unsigned th) {
		uint32_t g, w, h, rb;
		if (!liveGeom(&g, &w, &h, &rb)) return false;
		uint32_t *row = (uint32_t *)IOMalloc(rb);
		if (!row) return false;
		bool ok = true;
		for (unsigned y = 0; y < th && ok; y++) {
			ok = readGgtt(g, (uint64_t)(y * h / th) * rb, rb, (uint8_t *)row);
			for (unsigned x = 0; x < tw; x++) out[y * tw + x] = row[x * w / tw];
		}
		IOFree(row, rb);
		return ok;
	}
	uint32_t fVramReadFails = 0;
private:
	void armVbl() {
		// Default is already HIGH. ONCE makes fLastFrame and client delivery
		// single-writer even if an IRQ arrives while a client is running.
		fVblTimer = fUma ? thread_call_allocate_with_options(vblFire, this, THREAD_CALL_PRIORITY_HIGH,
		                                                    THREAD_CALL_OPTIONS_ONCE)
		                 : thread_call_allocate(vblFire, this);
		if (fVblTimer) { uint64_t d; clock_interval_to_deadline((uint32_t)(fFrameNs / 1000), kMicrosecondScale, &d); fVblNext = d; thread_call_enter_delayed(fVblTimer, d); }
		else FBLOG("vbl timer: thread_call_allocate failed");
	}

public:
	int lifecycleInfo(char *b, size_t n) const { return fLife.format(b, n); }
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;

	IOReturn enableController() override { return kIOReturnSuccess; }
	bool isConsoleDevice() override { return true; }
	void systemWillShutdown(IOOptionBits spec) override {
		if (fUma && (spec == kIOMessageSystemWillPowerOff || spec == kIOMessageSystemWillRestart))
			shutdownDisplay();
		guardCheck(true);
		IOFramebuffer::systemWillShutdown(spec);
	}
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override {
		if (aperture != kIOFBSystemAperture) return nullptr;
		if (fUma && fUmaHome && (fHomeBig ||
		    (uint64_t)((fCurSpaceW * 4 + 63) & ~63u) * fCurSpaceH > (uint64_t)fRowBytes * fHeight)) {
			// IOFramebuffer declares IODeviceMemory but uses the IOMemoryDescriptor interface.
			fUmaHome->retain();
			return reinterpret_cast<IODeviceMemory *>(fUmaHome);
		}
		return IODeviceMemory::withRange(homePhys(), (IOPhysicalLength)fModeRB * fModeH);   // never past the home surface
	}
	IODeviceMemory *getVRAMRange() override { return getApertureRange(kIOFBSystemAperture); }
	IOIndex fDepth = 0;
	// IOGraphics negotiates controller precision separately from the active surface and link.
	uintptr_t fControllerDepth = kIODisplayRGBColorComponentBits8;
	const char *getPixelFormats() override { return tenAvailable() ? IO32BitDirectPixels "\0" kIO30BitDirectPixels "\0" : IO32BitDirectPixels "\0"; }
	// driver modes (ids 1..fNumModes), then the programmable ones CoreDisplay installed (setDetailedTimings)
	IOItemCount getDisplayModeCount() override { return (IOItemCount)fNumModes + (IOItemCount)fNumProg; }
	IOReturn getDisplayModes(IODisplayModeID *modes) override {
		IOItemCount n = 0;
		for (IODisplayModeID m = 1; m <= fNumModes; m++) modes[n++] = m;
		for (int i = 0; i < fNumProg; i++) modes[n++] = fProg[i].id;
		return kIOReturnSuccess;
	}
	IOOptionBits modeFlags(IODisplayModeID mode) const {
		uint32_t w, h, vt, ext; uint64_t pclk;
		if (!modeLookup(mode, &w, &h, &vt, &pclk, &ext)) return 0;
		// the default is the firmware's own timing (mode 1 unless an EDID rate above it sorted first)
		const bool fw = !ext && mode >= 1 && mode <= fNumModes && fModes[mode - 1].why == intelxeedid::kWhyFirmware &&
		                fModes[mode - 1].w == fWidth && fModes[mode - 1].h == fHeight;
		// an EDID size of another aspect (1280x1024 on 16:9) fills the panel: say so, as Apple's drivers do
		const bool stretched = mode >= 1 && mode <= fNumModes && fModes[mode - 1].stretched;
		const Prog *pm = progFind(mode);
		const bool progScaled = pm &&
		    ((pm->t.horizontalScaled && pm->t.horizontalScaled != pm->t.horizontalActive) ||
		     (pm->t.verticalScaled && pm->t.verticalScaled != pm->t.verticalActive));
		return xefbmode::displayModeFlags(true, fw, stretched,
		    xefbmode::modeAccelBacked(fUma && fInternalPanel, progScaled, gpuScaledMode(mode)));
	}
	IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info) override {
		uint32_t w, h, vt, ext; uint64_t pclk;
		if (!info || !modeLookup(mode, &w, &h, &vt, &pclk, &ext)) return kIOReturnBadArgument;
		bzero(info, sizeof(*info));
		info->nominalWidth = w; info->nominalHeight = h;
		info->maxDepthIndex = tenAvailable() ? 1 : 0;
		uint16_t wMm, hMm;
		if (fUma && intelxeuma::edidImageMm(fEdid, fEdidLen, wMm, hMm)) {
			info->imageWidth = wMm;
			info->imageHeight = hMm;
		}
		info->refreshRate = (pclk == fPclk && vt == fVT) ? fRefresh16 : (uint32_t)((pclk << 16) / ((uint64_t)fHT * vt));
		info->flags = modeFlags(mode);
		return kIOReturnSuccess;
	}
	// a driver mode WindowServer scales on the GPU (intelxefb_gpuscale=1, IntelXeFBScale.h): the plane runs the panel's size
	bool gpuScaledMode(IODisplayModeID mode) const {
		if (mode < 1 || mode > fNumModes) return false;
		const intelxeedid::DriverMode &d = fModes[mode - 1];
		if (fUma) return intelxescale::umaGpuScaled(d.w, d.h, fWidth, fHeight, d.stretched);
		return intelxescale::gpuScaled(gGpuScale, d.w, d.h, fWidth, fHeight, d.stretched);
	}
	IOReturn validateDetailedTiming(void *description, IOByteCount size) override;
	IOReturn setDetailedTimings(OSArray *array) override;
	UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
	IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation *pi) override {
		uint32_t w, h, vt0, ext0; uint64_t pc0;
		if (!modeLookup(mode, &w, &h, &vt0, &pc0, &ext0) || (depth != 0 && !(tenAvailable() && depth == 1)) || aperture != kIOFBSystemAperture || !pi) return kIOReturnUnsupportedMode;
		bzero(pi, sizeof(*pi));
		pi->bytesPerRow = fUma && w == fWidth && h == fHeight ? fRowBytes : (w * 4 + 63) & ~63u;
		pi->bitsPerPixel = 32; pi->pixelType = kIORGBDirectPixels;
		pi->componentCount = 3; pi->bitsPerComponent = 8;
		pi->componentMasks[0] = 0x00FF0000; pi->componentMasks[1] = 0x0000FF00; pi->componentMasks[2] = 0x000000FF;
		strlcpy(pi->pixelFormat, IO32BitDirectPixels, sizeof(pi->pixelFormat));
		if (depth == 1) {
			pi->bitsPerComponent = 10;
			pi->componentMasks[0] = xepanel::red; pi->componentMasks[1] = xepanel::green; pi->componentMasks[2] = xepanel::blue;
			strlcpy(pi->pixelFormat, kIO30BitDirectPixels, sizeof(pi->pixelFormat));
		}
		pi->activeWidth = w; pi->activeHeight = h;
		return kIOReturnSuccess;
	}
	IOReturn getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth) override { *mode = fMode; *depth = fDepth; return kIOReturnSuccess; }
	IOReturn getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth) override {
		// Prefer packed RGB at startup, leaving the live GOP surface at depth zero until a modeset.
		*mode = fMode; *depth = static_cast<IOIndex>(xefbmode::preferredDepth(tenAvailable()));
		return kIOReturnSuccess;
	}
	// WindowServer showed 0.00 Hz without detailed timing (NMIntelFB)
	IOReturn getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info) override {
		uint32_t w, h, vt;
		if (!info) return kIOReturnUnsupportedMode;
		if (const Prog *pm = progFind(mode)) {   // CoreDisplay's own timing, extension included
			bzero(info, sizeof(*info));
			info->appleTimingID = kIOTimingIDInvalid;
			info->flags = kIODetailedTimingValid;
			info->detailedInfo.v2 = pm->t;   // as installed (the mode id stays in __reservedA[0])
			return kIOReturnSuccess;
		}
		uint32_t ext; uint64_t pclk;
		if (!modeLookup(mode, &w, &h, &vt, &pclk, &ext)) return kIOReturnUnsupportedMode;
		bzero(info, sizeof(*info));
		info->appleTimingID = kIOTimingIDInvalid;
		if (!pclk || fHT <= fWidth || fVT <= fHeight) return kIOReturnSuccess;
		IODetailedTimingInformationV2 &d = info->detailedInfo.v2;
		d.verticalBlankingExtension = ext;
		d.pixelClock = d.minPixelClock = d.maxPixelClock = pclk;
		d.horizontalActive = fWidth; d.horizontalBlanking = fHT - fWidth;
		d.horizontalSyncOffset = fHSS > fWidth ? fHSS - fWidth : 0; d.horizontalSyncPulseWidth = fHSE > fHSS ? fHSE - fHSS : 0;
		d.verticalActive = fHeight; d.verticalBlanking = vt - fHeight;
		d.verticalSyncOffset = fVSS > fHeight ? fVSS - fHeight : 0; d.verticalSyncPulseWidth = fVSE > fVSS ? fVSE - fVSS : 0;
		info->flags = kIODetailedTimingValid;
		if (w != fWidth || h != fHeight) {   // the panel timing stays native; the scaled size is what the plane scans out
			d.horizontalScaled = w; d.verticalScaled = h;
			info->flags |= kIOScalingInfoValid;
		}
		return kIOReturnSuccess;
	}
	IODisplayModeID fixedPeerLocked() const {
		if (!fVrrModeWants) return fMode;
		const auto matches = [this](IODisplayModeID id) {
			uint32_t w, h, vt, ext; uint64_t clk;
			return modeLookup(id, &w, &h, &vt, &clk, &ext) && !ext && w == fCurSpaceW &&
			       h == fCurSpaceH && vt == fModeVT && clk == fPclkCur;
		};
		for (int i = 1; i <= fNumModes && (!fFirstVariable || i < fFirstVariable); ++i)
			if (matches(i)) return i;
		for (int i = 0; i < fNumProg; ++i) if (matches(fProg[i].id)) return fProg[i].id;
		return 1; // A custom canvas may have no fixed peer. The native panel is always first.
	}
	void recoverVrrLocked(uint32_t oldExt, bool retry) {
		const auto fixed = fixedPeerLocked();
		xefbmode::recoverVariable(fMode, fVrrModeWants, fVrrModeExt, fixed, oldExt,
		    [this, retry] { return retry && fVrrForce && vrrEnableLocked(); });
		if (!fVrrModeWants) {
			if (fRollback.pending) removeProperty("intelxefb_vrr");
			else setProperty("intelxefb_vrr", kOSBooleanFalse);
		}
		publishTiming();
	}
	IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) override {
		uint32_t w, h, vt, ext; uint64_t pclk;
		if ((depth != 0 && !(fUma && depth == 1)) || !modeLookup(mode, &w, &h, &vt, &pclk, &ext)) return kIOReturnUnsupported;
		if (fUma && (vt != fVT || pclk != fPclk || (ext && (!fVrrAllowed || !fVrrCapable || !fNativeRange.accepts(ext))))) return kIOReturnUnsupportedMode;
		dispLock();
		if (fStopping || (fUma && (fSysSuspended || fRestorePending))) { dispUnlock(); return kIOReturnNotReady; }
		if (fUma && depth == 1) {
			if (fTen) checkPackedLocked();
			if (!tenAvailable()) { dispUnlock(); return kIOReturnUnsupportedMode; }
		}
		if (mode == fMode && depth == fDepth && (!fUma || fVrrOn || (!ext && !fRollback.pending))) {
			dispUnlock(); return kIOReturnSuccess;
		}
		// the cursor's coordinates come in the reported size (a HiDPI mode's scaled size); the plane runs the panel's
		const uint32_t spaceW = w, spaceH = h;
		{   // accelerator backed (a CoreDisplay HiDPI timing, or a GPU-scaled driver mode): WindowServer scales on the GPU
			const intelxescale::PlaneSize ps = intelxescale::planeSize(progFind(mode) != nullptr, gpuScaledMode(mode), w, h, fWidth, fHeight);
			w = ps.w; h = ps.h;
		}
		const uint64_t need = (uint64_t)((w * 4 + 63) & ~63u) * h;
		// On UMA the reported aperture can exceed the native plane even with GPU scaling.
		const uint64_t spaceNeed = (uint64_t)((spaceW * 4 + 63) & ~63u) * spaceH;
		const uint64_t homeNeed = fUma && spaceNeed > need ? spaceNeed : need;
		if (homeNeed > (uint64_t)fRowBytes * fHeight && (homeNeed > kHomeMax || !homeBigAlloc())) {
			FBLOG("mode 0x%x: %ux%u needs the HiDPI home surface, which is not available", (unsigned)mode, w, h);
			dispUnlock(); return kIOReturnNoMemory;
		}
		if (fUma) {
			// Fail before touching the plane, cursor or mode. Keep the last latched surface
			// through resource creation, including when WindowServer cannot allocate vidmem.
			if (fPipe < 0 || !fRegs || w != fWidth || h != fHeight ||
			    !fSurfMap || !intelxescale::nativeResource(w, h, fRowBytes, fSurfPhys,
			        fSurfMap->getVirtualAddress() != 0, fSurfMap->getLength()) ||
			    (spaceNeed > (uint64_t)fRowBytes * fHeight && (!fUmaHome || !fHomeMap ||
			        fUmaHome->getLength() < spaceNeed || fHomeMap->getLength() < spaceNeed))) {
				dispUnlock();
				FBLOG("UMA mode 0x%x rejected: invalid native scanout or aperture", (unsigned)mode);
				return kIOReturnNotReady;
			}
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
			IOMemoryMap *old = homeMap();
			FBLOG("UMA before mode 0x%x canvas %ux%u scanout %ux%u pitch %u phys 0x%llx kva %d actualSize %llu",
			      (unsigned)fMode, fCurSpaceW, fCurSpaceH, fModeW, fModeH, fModeRB, (unsigned long long)homePhys(),
			      old && old->getVirtualAddress(), old ? (unsigned long long)old->getLength() : 0ull);
#endif
		}
		if (fUma && !psrBusReadyLocked("mode change")) { dispUnlock(); return kIOReturnIOError; }
		// timings change with VRR off (Linux: intel_vrr_disable before an M/N or LRR update); applyVrrLocked decides after
		if ((fVrrOn && (pclk != fPclkCur || vt != fModeVT || ext != fVrrModeExt)) || (!fVrrOn && fRollback.pending)) {
			if (!vrrDisableLocked("mode change") && fUma) {
				if (!fVrrOn) recoverVrrLocked(fVrrModeExt, true);
				psrSyncLocked("mode rollback");
				dispUnlock(); return kIOReturnIOError;
			}
		}
		// Confirm the variable timing before committing a new mode/depth or changing the home surface.
		if (fUma && ext && !fVrrOn) {
			const uint32_t oldExt = fVrrModeExt;
			fVrrModeExt = ext;
			if (!fVrrForce || !vrrEnableLocked()) {
				recoverVrrLocked(oldExt, true);
				psrSyncLocked("mode rollback");
				dispUnlock(); return kIOReturnIOError;
			}
		}
		if (pclk != fPclkCur) programPixelClock(pclk);
		if (vt != fModeVT) programVTotalFixed(vt);
		if (w != fModeW || h != fModeH) programMode(w, h);
		if (spaceW != fCurSpaceW || spaceH != fCurSpaceH) {
			if (fCurImgLock) IOLockLock(fCurImgLock);
			if (fCurLock) IOSimpleLockLock(fCurLock);
			fCurSpaceW = spaceW; fCurSpaceH = spaceH;
			if (fCurLock) IOSimpleLockUnlock(fCurLock);
			if (fCurReady) cursorRender();
			if (fCurImgLock) IOLockUnlock(fCurImgLock);
			if (fCurReady) cursorRefresh();
		}
		fMode = mode; fDepth = depth;
		if (fUma) {
			__atomic_store_n(&fAwaitFlipSince, mach_absolute_time(), __ATOMIC_RELEASE);
			__atomic_fetch_add(&gUmaModeChanges, 1, __ATOMIC_RELAXED);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
			FBLOG("UMA after mode 0x%x canvas %ux%u scanout %ux%u pitch %u phys 0x%llx kva %d actualSize %llu",
			      (unsigned)fMode, fCurSpaceW, fCurSpaceH, fModeW, fModeH, fModeRB, (unsigned long long)homePhys(),
			      !!fSurfMap->getVirtualAddress(), (unsigned long long)fSurfMap->getLength());
#endif
		}
		fVrrModeExt = ext; fVrrModeWants = ext != 0;
		applyVrrLocked("display mode", false);
		if (fUma && fHdrReady) {
			const Prog *pm = progFind(mode);
			const bool wantHdrMode = pm && ((pm->t.dynamicRange & ~(uint32_t)kIORangeDynamicRangeSDR) != 0u);
			updateHdrOutputLocked(wantHdrMode, fPlaneRgha);
		}
		if (fUma) psrSyncLocked("display mode");
		publishTiming();
		const uint32_t modeLogSeq = ++fModeLogs;
		dispUnlock();
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		(void)modeLogSeq;
		const bool logMode = true;
#else
		const bool logMode = modeLogSeq <= 8 || (modeLogSeq & 63) == 0;
#endif
		if (logMode) {
			const uint32_t r16 = (uint32_t)((pclk << 16) / ((uint64_t)fHT * vt));
			FBLOG("mode 0x%x (depth %d): %ux%u%s, vertical total %u, pixel clock %llu kHz (%u.%02u Hz)%s", (unsigned)mode, (int)depth, w, h,
			      w == fWidth ? "" : " scaled to the panel", vt, pclk / 1000, r16 >> 16, ((r16 & 0xFFFF) * 100) >> 16,
			      ext ? ", variable refresh" : "");
		}
		return kIOReturnSuccess;
	}
	IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
	IOItemCount getConnectionCount() override { return 1; }
	IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **iref) override {
		if (type == kIOFBVBLInterruptType) {
			for (int i = 0; i < kVblSlots; i++) if (!fVbl[i].proc) {
				vblEvent();
				fVbl[i] = { proc, target, ref }; fVblOn[i] = true;
				if (iref) *iref = &fVbl[i];
				FBLOG("vbl: client %d registered (%s)", i, target ? target->getMetaClass()->getClassName() : "no target");
				return kIOReturnSuccess;
			}
			FBLOG("vbl: no free slot"); return kIOReturnNoResources;
		}
		if (type == kIOFBConnectInterruptType) { fConnect = { proc, target, ref }; if (iref) *iref = &fConnect; return kIOReturnSuccess; }
		return kIOReturnUnsupported;
	}
	int vblSlot(void *iref) const { for (int i = 0; i < kVblSlots; i++) if (iref == &fVbl[i]) return i; return -1; }
	IOReturn unregisterInterrupt(void *iref) override {
		int i = vblSlot(iref);
		if (i >= 0) { vblEvent(); fVblOn[i] = false; fVbl[i] = {}; FBLOG("vbl: client %d unregistered", i); }
		return kIOReturnSuccess;
	}
	IOReturn setInterruptState(void *iref, UInt32 state) override {
		int i = vblSlot(iref);
		if (i >= 0) fVblOn[i] = state != 0;
		return kIOReturnSuccess;
	}
	IOReturn setCursorImage(void *cursorImage) override;
	IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override;
	IOReturn setGammaTable(UInt32, UInt32, UInt32, void *) override { return kIOReturnSuccess; }
	IOReturn setCLUTWithEntries(IOColorEntry *, UInt32, UInt32, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn setApertureEnable(IOPixelAperture, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override {
		const IOReturn r = IOFramebuffer::newUserClient(owningTask, securityID, type, handler);
		if (r == kIOReturnSuccess && type == kIOFBServerConnectType) {
			char who[32] = "";
			proc_selfname(who, sizeof who);   // IOServiceOpen runs in the opening process
			if (!strcmp(who, "WindowServer")) {
				fWsOpenAt = mach_absolute_time();
				const uint32_t n = (uint32_t)OSIncrementAtomic((volatile SInt32 *)&fWsOpens) + 1;
				FBLOG("guard: WindowServer opened the framebuffer (server connection %u)", n);
			}
		}
		return r;
	}
	// ---- Power (v10e): IOGraphics' own power protocol, the one IONDRVFramebuffer and AppleIntelFramebuffer use ----
	// IOFramebuffer.h (kIOPowerAttribute): "The IOFramebuffer class implements most power management (IOService)
	// methods. It calls the subclass to carry out the power management state change with this attribute." The path
	// (IOGraphics-599 IOFramebuffer.cpp): IOFramebuffer::setPowerState (:8004) queues the change and acknowledges later;
	// IOFramebuffer::systemWork -> IOFBController::checkPowerWork -> IOFramebuffer::checkPowerWork (:7337) marks its
	// thread as the controller's power thread (setPowerThread, :7351), calls setAttribute(kIOPowerStateAttribute), which
	// IOFramebuffer::setAttribute (:11766) turns into setAttribute(kIOPowerAttribute) -- powerApply below -- and then
	// acknowledgeSetPowerState. IOFramebuffer::handleEvent acts ONLY on that thread (:6540: off it, sendEvent = false and
	// the whole switch is skipped). v2..v10d overrode setPowerState, acknowledged at once and called handleEvent from the
	// PM work thread (v10d also from IntelXe's resume thread call): every one of those calls did nothing. A system sleep
	// clears pagingState (IOFramebuffer::systemWork :6913, after WillSleep(false)/(true) to every client); only
	// handleEvent(DidWake) or (DidPowerOn) on the power thread sets it again (:6580, :6589). So after every system sleep it
	// stayed false, and WindowServer's first framebuffer call after the wake slept for ever in IOFramebuffer::_extEntry
	// (:4176-4191, FBWL(this)->sleepGate(&fServerConnect, THREAD_UNINT)): white/grey screen, watchdogd panic 120 s later
	// (2026-10-30 03:44 v10c, 12:31 v10d; spindump IOGraphicsFamily +56852 = _extEntry+0x108). The 12:31 log has
	// "wake delivered (power state)" from the PM thread: that DidWake was one of the no-ops.
	volatile uint32_t fPowerOrd = 2;      // the power state last carried out (kPowerStates index)
	uint32_t fPmApplied[3] = {}, fPmDirect = 0, fPmOffThread = 0, fPmFallbacks = 0, fPmRecovers = 0, fPmGuardHits = 0;
	// IOGraphics' notifications to this framebuffer as its clients see them ([0] info false, [1] info true; pmTap)
	volatile SInt32 fEvWillSleep[2] = {}, fEvDidWake[2] = {}, fEvDidPowerOn = 0, fEvWillPowerOff = 0;
	IONotifier *fPmTap = nullptr;
	IOCommandGate *fSysGate = nullptr, *fFcGate = nullptr;   // on IOGraphics' system and this controller's work loops
	thread_call_t fPmGuardCall = nullptr, fPmTestCall = nullptr;
	volatile SInt32 fPmGuardSleeps = 0, fPmTestBusy = 0;
	char fPmTest[200] = "not run";
	IOReturn setPowerState(unsigned long ordinal, IOService *device) override {
		const auto path = fLife.powerPath(opened);
		if (path == xelife::Framebuffer::PowerPath::Terminal) return kIOPMAckImplied;
		if (path == xelife::Framebuffer::PowerPath::Family) return IOFramebuffer::setPowerState(ordinal, device);
		// Not opened yet (WindowServer's server connection opens it): IOFramebuffer::open (:9042) is what lists the
		// framebuffer in its controller (fFbs), and the controller's power work walks only that list, so
		// IOFramebuffer::setPowerState would wait 45 s for an acknowledge -- the "acknowledge that never comes" v2 saw.
		// Nothing can wait on pagingState before the open (open sets it, :9177).
		fPmDirect++;
		powerApply((uint32_t)ordinal, false);
		return kIOPMAckImplied;
	}
	// IONDRVFramebuffer's: on while the domain (the GPU's PCI device) has power, sleep state only without it
	unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override { return (domainState & kIOPMPowerOn) ? 2 : 0; }
	unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override { return (domainState & kIOPMPowerOn) ? 2 : 0; }
	// IONDRVFramebuffer::ndrvSetPowerState's order. family: called by IOGraphics' power work, where handleEvent acts.
	//   leaving 2: WillPowerOff, display off, ..., DidPowerOff      entering 2: WillPowerOn, ..., DidPowerOn, display on
	//   entering 0: WillSleep(true) (handleEvent keeps it: IOGraphics sent it at system sleep already)
	//   leaving 0: DidWake(true) = restoreFramebuffer, pagingState, wakeupGate(&fServerConnect), VBL, DidWake(true)+(false)
	void powerApply(uint32_t to, bool family) {
		if (fUma && fLife.shutdown.get()) return;
		if (to > 2) to = 2;
		const uint32_t from = fPowerOrd;
		if (to == from) return;
		IOIndex post = 0;
		if (from == 2) {
			if (family) handleEvent(kIOFBNotifyWillPowerOff);
			post = kIOFBNotifyDidPowerOff;
			blank(true);
		} else if (to == 2) {
			if (family) handleEvent(kIOFBNotifyWillPowerOn);
			post = kIOFBNotifyDidPowerOn;
		}
		if (to == 0 && family) handleEvent(kIOFBNotifyWillSleep, (void *) true);
		fPowerOrd = to;
		fPmApplied[to]++;
		bool fellBack = false;
		if (from == 0 && family) {
			handleEvent(kIOFBNotifyDidWake, (void *) true);
			// Belt and braces: if handleEvent did not act (not IOGraphics' power thread after all), do its wake work here,
			// or WindowServer hangs exactly as before. Inside the gates already (checkPowerWork), so no wait.
			if (!pagingState) { fPmFallbacks++; fellBack = true; (void)familyWake("power state left sleep, handleEvent did not act", -1); }
		}
		if (post) {
			if (family) handleEvent(post);
			if (post == kIOFBNotifyDidPowerOn) blank(false);
		}
		FBLOG("power: %u -> %u (%s)%s", from, to, family ? "IOGraphics' power work" : "before WindowServer's open, acknowledged here",
		      fellBack ? " -- handleEvent did not set pagingState: DidWake fallback used" : "");
	}
	// IOGraphics' notifications to this framebuffer, counted (diagnostics, and how many DidWake(false) a recovery owes:
	// IOGraphicsAccelerator2 counts WillSleep(false) as a mode change in progress until a DidWake(false), NVRMFB 2026)
	static IOReturn pmTap(OSObject *self, void *, IOFramebuffer *, IOIndex event, void *info) {
		IntelXeFramebuffer *me = OSDynamicCast(IntelXeFramebuffer, self);
		if (!me) return kIOReturnSuccess;
		const int i = info ? 1 : 0;
		switch (event) {
		case kIOFBNotifyWillSleep:    OSIncrementAtomic(&me->fEvWillSleep[i]); break;
		case kIOFBNotifyDidWake:      OSIncrementAtomic(&me->fEvDidWake[i]); break;
		case kIOFBNotifyDidPowerOn:   OSIncrementAtomic(&me->fEvDidPowerOn); break;
		case kIOFBNotifyWillPowerOff: OSIncrementAtomic(&me->fEvWillPowerOff); break;
		default: break;
		}
		return kIOReturnSuccess;
	}
	// fn inside IOGraphics' system gate, then this controller's gate (IOGraphics' lock order, the context systemWork
	// delivers in). attemptAction never blocks on a gate someone holds: up to 2 s of retries, then kIOReturnBusy.
	// Re-entrant: inside IOGraphics' power work both gates are this thread's already.
	typedef void (*GatedFn)(IntelXeFramebuffer *, intptr_t);
	static IOReturn gatedFc(OSObject *owner, void *fn, void *arg, void *, void *) {
		((GatedFn)fn)((IntelXeFramebuffer *)owner, (intptr_t)arg);
		return kIOReturnSuccess;
	}
	static IOReturn gatedSys(OSObject *owner, void *fn, void *arg, void *, void *) {
		IntelXeFramebuffer *me = (IntelXeFramebuffer *)owner;
		return me->fFcGate->attemptAction(&IntelXeFramebuffer::gatedFc, fn, arg);
	}
	IOReturn withGates(GatedFn fn, intptr_t arg, const char *why) {
		if (!fSysGate || !fFcGate) return kIOReturnNotReady;
		IOReturn r = kIOReturnCannotLock;
		for (int t = 0; t < 200; t++) {
			r = fSysGate->attemptAction(&IntelXeFramebuffer::gatedSys, (void *)fn, (void *)arg);
			if (r != kIOReturnCannotLock) break;
			IOSleep(10);
		}
		if (r == kIOReturnCannotLock) { FBLOG("pm: %s: IOGraphics' gates stayed taken for 2 s, nothing done", why); r = kIOReturnBusy; }
		return r;
	}
	// What handleEvent(kIOFBNotifyDidWake, true) does on the power thread, for when it was not done: the clients'
	// DidWake(true), DidWake(false) as many times as IOGraphics' WillSleep(false) is unanswered, DidPowerOn if the
	// framebuffer is on, pagingState, and the wakeup of WindowServer's _extEntry waiters (FBWL(this)->wakeupGate, the
	// IOLockWakeup on this controller's gate mutex WindowServer sleeps on). Not restoreFramebuffer/updateVBL
	// (IOFramebuffer-private; no VRAM save here, the VBL is this driver's). sleepsSeen >= 0: only if no new system sleep
	// began since (IOGraphics' WillSleep(true) count unchanged; it delivers and clears pagingState inside the system gate).
	struct WakeReq { const char *why; SInt32 sleepsSeen; IOReturn result; };
	static void familyWakeGated(IntelXeFramebuffer *me, intptr_t arg) {
		WakeReq *q = (WakeReq *)arg;
		if (me->pagingState) { q->result = kIOReturnNoResources; return; }   // nothing waits
		if (me->fPowerOrd == 0) { q->result = kIOReturnNotReady; return; }    // asleep: IOGraphics' own wake will come
		if (q->sleepsSeen >= 0 && me->fEvWillSleep[1] != q->sleepsSeen) { q->result = kIOReturnAborted; return; }
		SInt32 owed = me->fEvWillSleep[0] - me->fEvDidWake[0];
		if (owed < 0) owed = 0; if (owed > 16) owed = 16;
		(void)me->deliverFramebufferNotification(kIOFBNotifyDidWake, (void *) true);
		for (SInt32 i = 0; i < owed; i++) (void)me->deliverFramebufferNotification(kIOFBNotifyDidWake, (void *) false);
		if (me->fPowerOrd == 2) (void)me->deliverFramebufferNotification(kIOFBNotifyDidPowerOn, (void *) false);
		me->pagingState = true;
		me->fFcGate->commandWakeup(&me->fServerConnect, false);
		FBLOG("pm: %s: clients told DidWake(true) and %d x DidWake(false)%s, paging on, WindowServer's waiters woken",
		      q->why, (int)owed, me->fPowerOrd == 2 ? ", DidPowerOn" : "");
		q->result = kIOReturnSuccess;
	}
	IOReturn familyWake(const char *why, SInt32 sleepsSeen) {
		WakeReq q = { why, sleepsSeen, kIOReturnError };
		IOReturn r = withGates(&IntelXeFramebuffer::familyWakeGated, (intptr_t)&q, why);
		return r ? r : q.result;
	}
	// After IntelXe's resume: IOGraphics' wake has had 5 s; if pagingState is still off while the framebuffer is powered,
	// WindowServer is (or will be) stuck in _extEntry -- restore it instead of a watchdog panic. Never during the next
	// sleep: armed with IOGraphics' WillSleep(true) count, cancelled by IntelXe's will-suspend.
	static void pmGuardFire(thread_call_param_t p0, thread_call_param_t epoch) {
		((IntelXeFramebuffer *)p0)->pmGuard((unsigned)(uintptr_t)epoch);
	}
	void pmGuardArm() {
		if (!fPmGuardCall) return;
		fPmGuardSleeps = fEvWillSleep[1];
		uint64_t d; clock_interval_to_deadline(5000, kMillisecondScale, &d);
		thread_call_enter1_delayed(fPmGuardCall, (thread_call_param_t)(uintptr_t)fSleepEpoch, d);
	}
	void pmGuard(unsigned epoch) {
		if (fUma) {
			dispLock();
			if (!xepanel::resumeAllowed(epoch, fSleepEpoch, fSysSuspended, fStopping)) { dispUnlock(); return; }
			if (fGuardRetry && fRestorePending && fResumeCall) {
				fGuardRetry = false;
				queueResumeLocked();
			}
			dispUnlock();
		}
		if (fStopping || !gPmGuard || !opened || pagingState || fPowerOrd == 0) return;
		const IOReturn r = familyWake("guard: pagingState still off 5 s after the resume", fPmGuardSleeps);
		if (r == kIOReturnSuccess) fPmGuardHits++;
		FBLOG("pm guard: 0x%x%s", r, r == kIOReturnSuccess ? " -- IOGraphics' wake did not reach this framebuffer (report this)" : "");
	}
	// debug.intelxefb_pm=2: IOGraphics' system-sleep step for this framebuffer, then a power cycle through 0 driven by
	// IOGraphics' own power work, without a system sleep (pmTest).
	static void pmTestFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->pmTestRun(); }
	static void sleepStepGated(IntelXeFramebuffer *me, intptr_t arg) {
		int *ok = (int *)arg;
		if (!me->pagingState || me->fPowerOrd != 1) { *ok = 0; return; }
		for (uintptr_t a = 0; a < 2; a++) (void)me->deliverFramebufferNotification(kIOFBNotifyWillSleep, (void *) a);
		me->pagingState = false;   // as IOFramebuffer::systemWork at system sleep (:6913)
		*ok = 1;
	}
	void pmTestRun();
public:
	int pmCommand(int cmd);
	int pmInfo(char *b, int n);
	int pagingOn() const { return pagingState ? 1 : 0; }
	// debug.intelxefb_hpd: 1 = a short pulse on the panel's pin, 2 = a long one, handled as if the sink had sent it
	// (intel_hpd_trigger_irq); the interrupt itself is not involved. debug.intelxefb_hpdinfo: counters and the last result.
	int hpdTrigger(int kind) {
		if (!fHpdPin || !fHpdCall || (kind != 1 && kind != 2)) return EINVAL;
		OSBitOrAtomic(fHpdPin, kind == 2 ? &fHpdLong : &fHpdShort);
		thread_call_enter(fHpdCall);
		return 0;
	}
	int hpdInfo(char *b, int n) {
		return snprintf(b, (size_t)n, "panel pin 0x%08x | interrupt %s (irq %d), storm-masked 0x%08x | interrupts %u: long %u short %u, "
		                "storms %u | retrains %u failed %u (streak %u), sink IRQ vectors acked %u | SDEISR 0x%08x SDEIMR 0x%08x SDEIER 0x%08x "
		                "SHOTPLUG_CTL_TC 0x%08x DDI 0x%08x SHPD_FILTER_CNT 0x%x (firmware 0x%x) | last: %s | sink: %s",
		                fHpdPin, hpdPolling() ? "polled" : "driven", (int)fIrqOn, fHpdStormMask, fIrqHpd, fHpdLongs, fHpdShorts,
		                fHpdStorms, fHpdRetrains, fHpdRetrainFails, fHpdFailStreak, fHpdEsi, fRegs ? rd(SDEISR) : 0,
		                fRegs ? rd(SDEIMR) : 0, fRegs ? rd(SDEIER) : 0, fRegs ? rd(SHOTPLUG_CTL_TC) : 0,
		                fRegs ? rd(SHOTPLUG_CTL_DDI) : 0, fRegs ? rd(SHPD_FILTER_CNT) : 0, fShpdFilterBoot, fHpdLast, fSinkLast);
	}
	// debug.intelxefb_edid_reprobe: the EDID re-read, compare, rebuild and connect interrupt of a detection, now (no
	// settle time, no link check, no retries). 0 = unchanged or applied, EIO read failed, EAGAIN reads differ, EBUSY not applied.
	int edidReprobe();
	int edidInfo(char *b, int n);
	IOReturn setAttribute(IOSelect attribute, uintptr_t value) override {
		if (attribute == kIOWindowServerActiveAttribute) { if (value) fWsActive = true; return kIOReturnSuccess; }
		if (attribute == kIOPowerAttribute || attribute == kIODriverPowerAttribute) {
			// From IOFramebuffer::checkPowerWork (kIOPowerStateAttribute) on IOGraphics' system work loop thread, or the
			// mux path's asyncWork (kIODriverPowerAttribute, controller work loop). Never IOFramebuffer::setAttribute
			// here: for kIOPowerAttribute that is setAttributeExt's MUX power change (:12943: pendingPowerState,
			// fPendingMuxPowerChange, a second power pass), which v2..v10d invoked whenever this was called.
			IOWorkLoop *sys = getGraphicsSystemWorkLoop(), *fc = getControllerWorkLoop();
			if (!(sys && sys->onThread()) && !(fc && fc->onThread())) {
				fPmOffThread++;
				FBLOG("power: attribute '%c%c%c%c' = %lu not from IOGraphics' power work (applied anyway)",
				      (char)(attribute >> 24), (char)(attribute >> 16), (char)(attribute >> 8), (char)attribute, (unsigned long)value);
			}
			powerApply((uint32_t)value, true);
			return kIOReturnSuccess;
		}
		return IOFramebuffer::setAttribute(attribute, value);
	}
	IOReturn getAttribute(IOSelect attribute, uintptr_t *value) override {
		if (attribute == kIOWindowServerActiveAttribute) { if (value) *value = 1; return kIOReturnSuccess; }
		if (attribute == kIOHardwareCursorAttribute) {
			if (value) *value = (fCurReady && gHwCursor) ? 1 : 0;
			return kIOReturnSuccess;
		}
		return IOFramebuffer::getAttribute(attribute, value);
	}
	IOReturn getAppleSense(IOIndex idx, UInt32 *senseType, UInt32 *primary,
	                       UInt32 *extended, UInt32 *displayType) override {
		if (!intelxebl::appleSense(fBacklight != nullptr, idx, senseType, primary, extended, displayType))
			return IOFramebuffer::getAppleSense(idx, senseType, primary, extended, displayType);
		gBacklight.sense.add();
		return kIOReturnSuccess;
	}
	IOReturn setAttributeForConnection(IOIndex idx, IOSelect attribute, uintptr_t value) override {
		if (attribute == 'bklt' && fPanel.maximum && !idx) {
			gBacklight.bklt.add();
			gBacklight.requested.set((uint32_t)value);
			if (value > 1024) return kIOReturnBadArgument;
			if (fBacklight) {
				if (fParameters && fParameters->maximum)
					return fParameters->applyAndSync(intelxebl::Key::Brightness, (uint32_t)value) ? kIOReturnSuccess : kIOReturnIOError;
				intelxebl::Target result;
				return panelApply(intelxebl::Key::Brightness, (uint32_t)value, result) ? kIOReturnSuccess : kIOReturnIOError;
			}
			dispLock();
			uint32_t raw = intelxebl::level((uint32_t)value, fPanel.maximum);
			bool ok = panelSetLocked(raw);
			if (ok) {
				fPanel.active = true;
				fPanel.raw = raw;
				fBrightness = (uint32_t)value;
				gBacklight.user.set(fBrightness);
			}
			dispUnlock();
			return ok ? kIOReturnSuccess : kIOReturnIOError;
		}
		switch (attribute) {
		case kConnectionControllerColorDepth:
			if (tenAvailable() || fBpc10.active) {
				if (value != kIODisplayRGBColorComponentBits8 && value != kIODisplayRGBColorComponentBits10)
					return kIOReturnUnsupported;
				fControllerDepth = value;
			}
			return kIOReturnSuccess;
		case kConnectionControllerDitherControl:
			if (fUma && fInternalPanel && fPipe == 0) return kIOReturnSuccess;
			return IOFramebuffer::setAttributeForConnection(idx, attribute, value);
		case kConnectionPower: case kConnectionColorModesSupported: case kConnectionColorDepthsSupported:
		case kConnectionControllerDepthsSupported: case kConnectionColorMode:
		case kConnectionDisplayFlags: case kConnectionFlags:
			return kIOReturnSuccess;
		case kConnectionVBLMultiplier:
			// IOGraphics keeps it (gIOFBVblDeltaMult, 16.16, up to 3.0) and publishes IOFBCurrentPixelCount scaled by it:
			// whoever reads the refresh from that property sees it divided (3.0 at 180 Hz reads 60 Hz). Counted for
			// debug.intelxefb_pacing; IOFramebuffer does what it always did.
			if (fVblmWrites++ < 8 || (uint32_t)value != fVblm)
				FBLOG("VBL multiplier (vblm) = 0x%x (%u.%02u)", (unsigned)value, (unsigned)(value >> 16), (unsigned)(((value & 0xFFFF) * 100) >> 16));
			fVblm = (uint32_t)value;
			return IOFramebuffer::setAttributeForConnection(idx, attribute, value);
		default: return IOFramebuffer::setAttributeForConnection(idx, attribute, value);
		}
	}
	IOReturn getAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t *value) override {
		if (idx != 0) return kIOReturnBadArgument;
		// IODisplay::readFramebufferEDID asks this one with a NULL value: success alone means "use getDDCBlock"
		if (attr == kConnectionSupportsHLDDCSense) return fEdidLen ? kIOReturnSuccess : kIOReturnUnsupported;
		if (!value) return kIOReturnBadArgument;
		switch (attr) {
		case 'bklt':
			if (!fPanel.maximum) return kIOReturnUnsupported;
			dispLock(); *value = fBrightness; dispUnlock();
			return kIOReturnSuccess;
		case kConnectionEnable: case kConnectionCheckEnable: *value = 1; return kIOReturnSuccess;
		case kConnectionFlags: *value = fUma ? kIOConnectionBuiltIn : 0; return kIOReturnSuccess;
		case kConnectionColorModesSupported: case kConnectionColorMode: *value = 0x00000001; return kIOReturnSuccess;
		case kConnectionColorDepthsSupported: case kConnectionControllerDepthsSupported:
			*value = xefbmode::depths(tenAvailable() || fBpc10.active); return kIOReturnSuccess;
		case kConnectionControllerColorDepth:
			*value = (tenAvailable() || fBpc10.active) ? fControllerDepth : kIODisplayRGBColorComponentBits8;
			return kIOReturnSuccess;
		case kConnectionControllerDitherControl:
			if (fUma && fInternalPanel && fPipe == 0 && fRegs) {
				dispLock();
				const uint32_t misc = (!fStopping && !fSysSuspended && !fRestorePending && !fDpmsDown) ? rd(0x70030u) : 0u;
				const bool live10 = fBpc10.active || ((misc & 0xE0u) == 0x20u);
				const bool ditherOn = (misc & 0x10u) != 0u;
				dispUnlock();
				*value = xefbmode::ditherControl(live10, ditherOn);
				return kIOReturnSuccess;
			}
			return IOFramebuffer::getAttributeForConnection(idx, attr, value);
		default: return IOFramebuffer::getAttributeForConnection(idx, attr, value);
		}
	}
	bool hasDDCConnect(IOIndex idx) override { return idx == 0 && fEdidLen; }
	IOReturn getDDCBlock(IOIndex idx, UInt32 block, IOSelect type, IOOptionBits, UInt8 *data, IOByteCount *length) override {
		if (idx != 0 || type != kIODDCBlockTypeEDID || !data || !length || block < 1 || block * 128 > (fEdidAug ? fEdidOutLen : fEdidLen)) return kIOReturnUnsupported;
		IOByteCount n = *length < 128 ? *length : 128;
		bcopy((fEdidAug ? fEdidOut : fEdid) + (block - 1) * 128, data, n); *length = n;
		return kIOReturnSuccess;
	}
	// NMXAccel's display pipe: the CPU mapping (frames are copied into it) and the surface's physical address. Unlike
	// NMIntelFB's answer (phys 0: another GPU's panel), the surface is this GPU's own VRAM behind BAR2, and the family
	// marks a display pipe active only in init_framebuffer_resource, which nullmoth runs only with a physical address:
	// with phys 0 WindowServer composited nothing at all (IOAccelDisplayPipe +0x298 stayed 0, 2026-10-28).
	// intelxefbRunGated: the system gate is held here; the controller gate next, then the caller's function
	static IOReturn runInSysGate(OSObject *owner, void *fn, void *arg, void *fc, void *) {
		return ((IOWorkLoop *)fc)->runAction(&IntelXeFramebuffer::runInFcGate, owner, fn, arg);
	}
	static IOReturn runInFcGate(OSObject *, void *fn, void *arg, void *, void *) {
		((void (*)(void *))fn)(arg);
		return kIOReturnSuccess;
	}
	IOReturn callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4) override {
		if (fn && fn->isEqualTo("nvScanoutInfo")) {
			NVRMVramRequest *r = (NVRMVramRequest *)p1;
			if (!r || r->version != 2) return kIOReturnBadArgument;
			dispLock();
			if (fStopping || fSysSuspended || fRestorePending || fPipe < 0 || !fRegs) { dispUnlock(); return kIOReturnNotReady; }
			IOMemoryMap *hm = homeMap();
			const uint32_t w = fModeW, h = fModeH, rb = fModeRB;
			const auto phys = homePhys();
			if (!hm || !rb || !h || (uint64_t)rb * h > hm->getLength()) { dispUnlock(); return kIOReturnNotReady; }
			fScanouts++;   // asked once per copied frame
			r->kva = (void *)hm->getVirtualAddress();
			r->phys = phys; r->actualSize = (unsigned long long)hm->getLength();
			r->width = w; r->height = h; r->pitch = rb;
			dispUnlock();
			return kIOReturnSuccess;
		}
		// NVVidMemory needs wired, CPU-mappable backing. B580 and legacy callers require
		// a single physical range. Opted-in MTL callers enumerate the descriptor's segments.
		if (fn && fn->isEqualTo("nvAllocVram")) {
			NVRMVramRequest *r = (NVRMVramRequest *)p1;
			if (!r || r->version != 2 || !r->size) return kIOReturnBadArgument;
			const uint64_t len = intelxevram::alignSize(r->size);
			if (!len) return kIOReturnBadArgument;
			r->flags &= ~NVRM_VRAM_RES_DISCRETE_DESC;
			const bool desc = xeuma_desc::requested(fUma, gUmaDiscrete, r->flags);
			intelxevram::Entry entry = {};
			bool hit = false;
			if (fVramPoolLock) {
				IOLockLock(fVramPoolLock);
				if (fVramPool.closed) { IOLockUnlock(fVramPoolLock); return kIOReturnNotReady; }
				if (!desc) hit = fVramPool.take(len, entry);
				IOLockUnlock(fVramPoolLock);
			}
			if (desc) {
				auto *b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
					kIODirectionInOut | kIOMemoryKernelUserShared, (mach_vm_size_t)len, 4096);
				if (!b) return kIOReturnNoMemory;
				if (b->prepare() != kIOReturnSuccess) { b->release(); return kIOReturnNoMemory; }
				entry.handle = b; entry.kva = b->getBytesNoCopy(); entry.len = b->getLength();
				if (!entry.kva || entry.len < len) {
					b->complete(); b->release(); return kIOReturnNoMemory;
				}
				r->flags |= NVRM_VRAM_RES_DISCRETE_DESC;
				OSIncrementAtomic64(&fUmaDescAllocs);
				OSAddAtomic64((SInt64)entry.len, &fUmaDescActiveBytes);
			} else if (!hit) {
				if (!vramAllocFresh(len, entry)) {
					// If memory is tight, drop cached reserves that did not match this size and retry once.
					void *drained[intelxevram::kMaxEntries];
					size_t nDrained = 0;
					if (fVramPoolLock) {
						IOLockLock(fVramPoolLock);
						nDrained = fVramPool.drain(drained, intelxevram::kMaxEntries, true);
						IOLockUnlock(fVramPoolLock);
					}
					vramReleaseHandles(drained, nDrained);
					if (!nDrained || !vramAllocFresh(len, entry)) {
						FBLOG("nvAllocVram: %llu bytes: no contiguous memory", (unsigned long long)len);
						return kIOReturnNoMemory;
					}
				}
			}
			bzero(entry.kva, (size_t)entry.len);
			r->handle = entry.handle; r->kva = entry.kva; r->phys = entry.phys;
			r->actualSize = entry.len; r->allocationCookie = fUma ? nextVramCookie() : 0;
			r->mappedTotal = (unsigned long long)OSAddAtomic64((SInt64)entry.len, &fVramBytes) + entry.len;
			return kIOReturnSuccess;
		}
		// Stage 4: NMXAccel's display pipe hands over pipe CTM (v1 3x3 or v2 3x3 + PREOFF/POSTOFF),
		// Pre-CSC Degamma (129+2 U3.24), and Post-CSC pipe gamma (10-bit 1024-entry LUT).
		if (fn && fn->isEqualTo("nmxPipeCtm")) {
			if (!fCtmAllowed || !fDispLock || !p1) return kIOReturnUnsupported;
			const auto &r = *static_cast<const xectm::Request *>(p1);
			dispLock();
			IOReturn rc = kIOReturnSuccess;
			if (r.version != 1 || r.active > 1) rc = kIOReturnBadArgument;
			else if (fStopping || fPipe != 0) rc = kIOReturnNotReady;
			else {
				const auto ext = xectm::fromBaseRequest(r);
				if (xectm::defer(fCtm, ext, fSysSuspended, fRestorePending)) {
					fCtmV2On = false;
					rc = kIOReturnSuccess;
				} else if (fDpmsDown || !fRegs) rc = kIOReturnNotReady;
				else {
					const auto pll = rd(0x46070);
					const auto trans = pll != ~0u && (pll & (1u<<30)) ? rd(TRANSCONF(0)) : 0;
					if (trans == ~0u || !(trans & kEnable)) rc = kIOReturnNotReady;
					else if (ext.active || fCtm.active) {
						fCtm = ext;
						fCtmV2On = false;
						stageCtm(); // TGL+ noarm, then arm at the next vblank
						wr(PIPE_CSC_MODE(0), xectm::mode(fCscModeSaved, fCtm));
						++fCtmLoads;
					} else {
						++fCtmIdentity;
					}
				}
			}
			if (rc != kIOReturnSuccess) ++fCtmFailures;
			dispUnlock();
			return rc;
		}
		if (fn && (fn->isEqualTo("nmxPipeCtmV2") || fn->isEqualTo("IntelXeFBPipeCtmV2"))) {
			if (!fCtmAllowed || !fDispLock || !p1) return kIOReturnUnsupported;
			const auto &r = *static_cast<const xectm::ExtendedRequest *>(p1);
			dispLock();
			IOReturn rc = kIOReturnSuccess;
			if (!xectm::validExtendedRequest(r)) rc = kIOReturnBadArgument;
			else if (fStopping || fPipe != 0) rc = kIOReturnNotReady;
			else if (xectm::defer(fCtm, r, fSysSuspended, fRestorePending)) {
				fCtmV2On = r.active != 0u;
				rc = kIOReturnSuccess;
			} else if (fDpmsDown || !fRegs) rc = kIOReturnNotReady;
			else {
				const auto pll = rd(0x46070);
				const auto trans = pll != ~0u && (pll & (1u<<30)) ? rd(TRANSCONF(0)) : 0;
				if (trans == ~0u || !(trans & kEnable)) rc = kIOReturnNotReady;
				else if (r.active || fCtm.active) {
					fCtm = r;
					fCtmV2On = r.active != 0u;
					stageCtm(); // PREOFF (0 or preoff), COEFF 0..5, POSTOFF 9..11; armed by PIPE_CSC_MODE
					wr(PIPE_CSC_MODE(0), xectm::mode(fCscModeSaved, fCtm));
					++fCtmLoads;
					++fCtmV2Loads;
				} else {
					++fCtmIdentity;
				}
			}
			if (rc != kIOReturnSuccess) ++fCtmFailures;
			dispUnlock();
			return rc;
		}
		if (fn && (fn->isEqualTo("IntelXeFBPipeDegamma") || fn->isEqualTo("nmxPipeDegamma"))) {
			if (!fHdrReady || !fDispLock || !p1) return kIOReturnUnsupported;
			const auto &req = *static_cast<const xehdr::DegammaRequest *>(p1);
			xehdr::DegammaLut nextLut = {};
			if (!xehdr::packDegammaTable(req, nextLut)) {
				dispLock(); ++fDegammaFails; dispUnlock();
				return kIOReturnBadArgument;
			}
			dispLock();
			IOReturn rc = kIOReturnSuccess;
			if (fStopping || fPipe != 0 || !fHdrReady) rc = kIOReturnNotReady;
			else if (fSysSuspended || fRestorePending) {
				fDegammaLut = nextLut;
				rc = kIOReturnSuccess;
			} else if (fDpmsDown || !fRegs) rc = kIOReturnNotReady;
			else {
				const auto pll = rd(0x46070);
				const auto trans = pll != ~0u && (pll & (1u<<30)) ? rd(TRANSCONF(0)) : 0;
				if (trans == ~0u || !(trans & kEnable)) rc = kIOReturnNotReady;
				else {
					fDegammaLut = nextLut;
					loadDegammaLocked();
					if (fDegammaLut.enabled) ++fDegammaLoads;
				}
			}
			if (rc != kIOReturnSuccess) ++fDegammaFails;
			dispUnlock();
			return rc;
		}
		if (fn && fn->isEqualTo("nmxPipeGamma")) {
			NMXPipeGamma *g = (NMXPipeGamma *)p1;
			if (!g || g->version != 1 || (g->count != kGammaSize && g->count != 0)) return kIOReturnBadArgument;
			if (!fGammaAllowed || fPipe < 0 || !fRegs) return kIOReturnUnsupported;
			dispLock();
			if (g->count) { bcopy(g->lut, fGammaLut, sizeof fGammaLut); fGammaOn = true; } else fGammaOn = false;
			loadGammaLocked();
			dispUnlock();
			return kIOReturnSuccess;
		}
		// NMXAccel registers where VRR frame time stamps go (fn == nullptr unregisters); called from the VBL timer thread
		if (fn && fn->isEqualTo("nmxVrrStamp")) {
			struct Reg { unsigned version, pad; void (*fn)(void *, const uint64_t *, unsigned); void *ctx; };
			Reg *g = (Reg *)p1;
			if (!g || g->version != 1) return kIOReturnBadArgument;
			if (fFlipLock) IOSimpleLockLock(fFlipLock);
			fStampCtx = g->ctx; fStampFn = g->fn;
			if (fFlipLock) IOSimpleLockUnlock(fFlipLock);
			FBLOG("vrr: time stamps %s", g->fn ? "registered" : "unregistered");
			return kIOReturnSuccess;
		}
		if (fn && fn->isEqualTo("nmxScanout")) {
			NMXScanout *r = (NMXScanout *)p1;
			if (!r || r->version < 1 || r->version > 4) return kIOReturnBadArgument;   // NMXScanout 1-4 (4: op 4 also gives the vblank phase)
			fScanouts++;
			return scanout(r);
		}
		// NMXAccel armed the display pipe at boot (its auto-arm): the guard's accelerated stage begins
		if (fn && fn->isEqualTo("intelxefbGuardAccel")) return guardAccel();
		// NMXAccel runs its pipe registration and mode-change delivery here (p1 = void (*)(void *), p2 = its argument):
		// inside IOGraphics' system gate, then this controller's gate, IOGraphics' own lock order (SYS before the
		// controllers, IOGraphicsWorkLoop::closeGate), the context IOGraphics delivers display-mode notifications to the
		// accelerator in. Called bare, IOAccelLegacyDisplayMachine::display_mode_did_change held the accelerator and
		// waited for the controller gate while AppleGPUWrangler held that gate (IOFramebuffer::systemWork) and waited in
		// IOGraphicsAccelerator2::requestProbe for the accelerator: boot 12:48, WindowServer stuck in IOKitWaitQuiet.
		if (fn && fn->isEqualTo("intelxefbRunGated")) {
			if (!p1) return kIOReturnBadArgument;
			IOWorkLoop *sys = getGraphicsSystemWorkLoop(), *fc = getControllerWorkLoop();
			if (!sys || !fc) return kIOReturnNotReady;
			return sys->runAction(&IntelXeFramebuffer::runInSysGate, this, p1, p2, fc);
		}
		if (fn && fn->isEqualTo("nvFreeVram")) {
			NVRMVramRequest *r = (NVRMVramRequest *)p1;
			if (!r || r->version != 2 || !r->handle) return kIOReturnBadArgument;
			IOBufferMemoryDescriptor *b = (IOBufferMemoryDescriptor *)r->handle;
			r->handle = nullptr;
			const uint64_t len = (uint64_t)b->getLength();
			if (xeuma_desc::discrete(r->flags)) {
				OSAddAtomic64(-(SInt64)len, &fVramBytes);
				OSIncrementAtomic64(&fUmaDescFrees);
				OSAddAtomic64(-(SInt64)len, &fUmaDescActiveBytes);
				b->complete(); b->release();
				return kIOReturnSuccess;
			}
			intelxevram::Entry entry = {};
			entry.handle = b;
			entry.kva = b->getBytesNoCopy();
			entry.phys = (uint64_t)b->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
			entry.len = len;
			void *evicted[intelxevram::kMaxEntries];
			size_t nEvicted = 0;
			intelxevram::PutStatus st = intelxevram::PutStatus::kRejected;
			if (fVramPoolLock) {
				IOLockLock(fVramPoolLock);
				st = fVramPool.put(entry, evicted, intelxevram::kMaxEntries, nEvicted, false);
				IOLockUnlock(fVramPoolLock);
			}
			if (st == intelxevram::PutStatus::kDuplicate) {
				FBLOG("nvFreeVram: ignoring duplicate free");
				return kIOReturnSuccess;
			}
			OSAddAtomic64(-(SInt64)len, &fVramBytes);
			vramReleaseHandles(evicted, nEvicted);
			if (st == intelxevram::PutStatus::kRejected) {
				b->complete(); b->release();
			}
			return kIOReturnSuccess;
		}
		return IOFramebuffer::callPlatformFunction(fn, wait, p1, p2, p3, p4);
	}
private:
	// ---- second display pipe (docs/design/DESIGN-second-pipe.md), behind -intelxefb_pipeb / NVRAM intelxefb-pipeb=1,
	// default off. Off, none of this runs: the dry run (debug.intelxefb_pipeb_plan, pipeBPlanText) only reads registers.
	bool fPipeBAllowed = false;
	// A connector found by connScan: every BMG port with its SDE hotplug bit live is asked for its DPCD caps and EDID over
	// its own AUX channel (the panel's port excepted)
	struct Conn {
		int port;                      // enum port
		bool panel, live, dp;          // the panel's port; hotplug live; a DP sink answered (sink count > 0)
		uint8_t dpcd[16];              // receiver caps 0x000-0x00F (the extended ones at 0x2200 if offered)
		uint8_t sinkCount;             // SINK_COUNT of a branch device (0xFF: not a branch)
		uint32_t edidLen;
		uint8_t edid[kEdidMax];
		bool modeOk;                   // a valid EDID mode for the second pipe
		intelxeplan::Timing mode;
		char name[14];                 // the EDID monitor name
		intelxetc::PinAssignment tcPin = intelxetc::PinAssignment::kNone;
		uint8_t tcLaneMask = 0;        // FIA DFLEXDPSP DP lane mask (0x3 / 0xC / 0xF)
		uint8_t tcOwnedLaneMask = 0;   // CX0 owned PHY lane mask (0x1 for Pin D, 0x3 for Pin C/E)
		uint8_t tcMaxLanes = 0;        // 2 (Pin D/F) or 4 (Pin C/E)
		bool tcCableFlipped = false;   // Diagnostic plug orientation (NEVER passed to PHY reversal in DP-Alt)
	};
	Conn fConn[intelxeplan::kNumPorts] = {};
	bool fConnScanned = false;
	int fPipeB = -1;                   // the second pipe while it is lit
	int fPipeBConn = -1;               // the fConn entry it drives
	int fPipeBResult = 0;              // the last enable result (debug.intelxefb_pipeb)
	bool fPipeBWanted = false;         // light it again after a system sleep
	uint32_t fPipeBPw = 0;             // the power well request this driver added (HSW_PWR_WELL_CTL2 bit), 0 = none
	IntelXeLink::NewOutput fPipeBOut = {};
	// the global registers before the second pipe came up, put back when it goes
	struct PipeBSaved {
		uint32_t pmd0, pmd1, mbusCtl, dboxA, dbufCtl[intelxeplan::kNumSlices];
		bool auxRequested;
		bool valid;
		bool pipeADdbShrunk;
		uint32_t pipeAPlaneBufCfg, pipeACurBufCfg;
		uint32_t pipeAPlaneWm[9];
		uint32_t pipeAUmaPlaneDdb, pipeACurDdb;
		intelxeuma::Watermarks pipeALinearWm, pipeATileWm;
		xehdr::Watermarks pipeATileWm8;
		bool tcOwned;
		int tcPort;
	} fPipeBSaved = {};
	// its surface: a zeroed display buffer from IntelXe.kext (BMG VRAM or MTL UMA system memory), at a GGTT range IntelXe.kext hands out
	void *fPipeBBo = nullptr; uint64_t fPipeBDpa = 0, fPipeBSize = 0; uint32_t fPipeBGgtt = 0; IOMemoryMap *fPipeBMap = nullptr;
	IOBufferMemoryDescriptor *fPipeBUma = nullptr;
	thread_call_t fPipeBCall = nullptr;
	IntelXeFramebufferPipe *fSecond = nullptr;
	static void pipeBFire(thread_call_param_t p0, thread_call_param_t) { ((IntelXeFramebuffer *)p0)->pipeBWork(); }
	void pipeBWork();
	void connScan();
	bool connMode(Conn &c, intelxeedid::Result *res);
	void planLive(intelxeplan::LiveState *s, int pipeB) const;
	bool readEdidInto(uint32_t ctl, uint8_t *edid, uint32_t *edidLen, bool *complete = nullptr);
	bool pipeBSurface(uint64_t bytes);
	void pipeBSurfaceFree();
	bool pmdemandProgram(uint32_t r0, uint32_t r1, const char *why);
	void dbufSlicesSet(uint8_t mask);
	bool powerWellOn(int idx);
	void dssPipeGating(int idx, bool disable);   // waaudit: Wa_22021048059
	void pipeBGlobalsBack(int pipeB);
	int pipeBOn(const char *why);
	int pipeBOff(const char *why, bool tellFb = true);
	void pipeBPublish(const Conn &c);
	void pipeBPublishOffline();
	void pipeBDisconnected(const char *why);
	void pipeBStopSecond();
	IOLock *fPipeBLock = nullptr;      // connScan / pipeBOn / pipeBOff: the hotplug work and the sysctl, one at a time
	struct AuxCtx { IntelXeFramebuffer *fb; uint32_t ctl; };
	static int dpcdAtThunk(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len, bool write) {
		const AuxCtx *a = (const AuxCtx *)ctx;
		return a->fb->dpcdAt(a->ctl, addr, buf, len, write);
	}
public:
	int dpcdAt(uint32_t ctl, uint32_t addr, uint8_t *buf, uint32_t len, bool write);
	int pipeBPlanText(char *b, int n);
	int pipeBState() const { return fPipeB >= 0 ? 1 : -fPipeBResult; }
	int pipeBCommand(int v);
	void pipeBBlank(bool off);         // the second framebuffer's display sleep: plane 1 of the second pipe off/on
	uint32_t pipeBFrame() const { return fPipeB >= 0 && fRegs ? rd(FRMCOUNT(fPipeB)) : 0; }
	IOReturn connectFlags(IOIndex, IODisplayModeID mode, IOOptionBits *flags) override {
		if (flags) *flags = modeFlags(mode);
		return kIOReturnSuccess;
	}
};

OSDefineMetaClassAndStructors(IntelXeFramebuffer, IOFramebuffer)

// debug.intelxefb_thumb: a 320x180 XRGB downsample of what the pipe is scanning out, read through the framebuffer's own
// CPU mapping, so the panel can be checked from a remote shell (screencapture shows WindowServer's view, not the panel).
static IntelXeFramebuffer *gThumbFB;
// Every debug.intelxefb_* handler is root-only, reads included: thumb/crop return what is on the screen (a TCC Screen
// Recording bypass otherwise), peek/dpcd/vrrlog/linklog expose hardware state. Writes need root anyway (sysctl(3)
// refuses writes without CTLFLAG_ANYBODY); the plain tunables (SYSCTL_INT/UINT) stay world-readable.
static bool rootOnly() { return kauth_cred_issuser(kauth_cred_get()); }
static int intelxefb_thumb SYSCTL_HANDLER_ARGS;
static uint32_t gCropXY;   // x << 16 | y of debug.intelxefb_crop's window
static int intelxefb_crop SYSCTL_HANDLER_ARGS;
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_cropxy, CTLFLAG_RW | CTLFLAG_LOCKED, &gCropXY, 0, "x << 16 | y of the debug.intelxefb_crop window");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_crop, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_crop, "S",
            "256x128 XRGB8888 window of the live scan-out surface at debug.intelxefb_cropxy, full resolution");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_thumb, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_thumb, "S",
            "320x180 XRGB8888 downsample of the scan-out surface");

// debug.intelxefb_peek: write an MMIO offset, read back the register there (display state for remote debugging).
static int intelxefb_tile4 SYSCTL_HANDLER_ARGS {
	if (!gThumbFB) return ENXIO;
	int value = __atomic_load_n(&gTile4, __ATOMIC_RELAXED);
	int err = SYSCTL_OUT(req, &value, sizeof(value));
	if (err || !req->newptr) return err;
	err = SYSCTL_IN(req, &value, sizeof(value));
	if (err) return err;
	if (value != 0 && value != 1) return EINVAL;
	gThumbFB->tileSwitch(value);
	return 0;
}
static int intelxefb_vrr_trace SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	xepanel::VrrTrace trace{};
	gThumbFB->copyVrrTrace(trace);
	static const char *const names[] = {"pre_inherit_off", "post_inherit_off", "pre_enable", "post_enable",
	    "post_live", "first_fifo_irq", "rollback_start"};
	static_assert(sizeof(names) / sizeof(*names) == xepanel::VrrTrace::Count, "VRR trace stages");
	char row[512];
	for (unsigned i = 0; i < xepanel::VrrTrace::Count; ++i) {
		const auto &s = trace.samples[i];
		if (!trace.has(i)) snprintf(row, sizeof row, "%s pending\n", names[i]);
		else snprintf(row, sizeof row, "%s us=%llu pipe=%u VTOTAL=%08x VBLANK=%08x VSYNC=%08x VRR_VSYNC=%08x "
		    "SET_CONTEXT_LATENCY=%08x WM_LINETIME=%08x PLANE_WM_1_0=%08x PLANE_BUF_CFG_1=%08x "
		    "VRR_CTL=%08x VMIN=%08x VMAX=%08x FLIPLINE=%08x PUSH=%08x STATUS=%08x STATUS2=%08x DSL=%08x FRMTMSTMP=%08x IIR=%08x\n",
		    names[i], (unsigned long long)s.us, s.pipe, s.vtotal, s.vblank, s.vsync, s.vrrVsync, s.latency,
		    s.linetime, s.wm, s.buf, s.ctl, s.vmin, s.vmax, s.flip, s.push, s.status, s.status2, s.dsl, s.frame, s.iir);
		const int err = SYSCTL_OUT(req, row, strlen(row));
		if (err) return err;
	}
	return SYSCTL_OUT(req, "", 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrr_trace, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_vrr_trace, "A", "MTL VRR takeover and FIFO snapshots");
static int intelxefb_panel_snapshot SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	constexpr size_t kCap = 3072;
	char *buf = (char *)IOMalloc(kCap);
	if (!buf) return ENOMEM;
	gThumbFB->panelSnapshot(buf, kCap);
	const int err = SYSCTL_OUT(req, buf, strlen(buf) + 1);
	IOFree(buf, kCap);
	return err;
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_panel_snapshot, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_panel_snapshot, "A", "eDP MMIO and cached receiver capabilities");
static int intelxefb_dmc_stats SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	char buf[768];
	gThumbFB->dmcStats(buf, sizeof buf);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_dmc_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_dmc_stats, "A", "MTL Display 14.00 DMC parser and load status");
static int intelxefb_psr_stats SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	char buf[1024];
	gThumbFB->psrStats(buf, sizeof buf);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_psr_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_psr_stats, "A", "MTL eDP PSR1/PSR2 capabilities and state");
static int intelxefb_hdr_stats SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	char buf[512];
	gThumbFB->hdrStats(buf, sizeof buf);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_hdr_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_hdr_stats, "A", "MTL Display 14.00 HDR/EDR/Degamma/CTMv2/RGhA status");
static int intelxefb_tc_diag SYSCTL_HANDLER_ARGS {
	if (!gThumbFB || req->newptr) return ENXIO;
	char buf[2048];
	gThumbFB->tcDiag(buf, sizeof buf);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_tc_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_tc_diag, "A", "MTL Display 14.00 read-only TCSS/FIA/HPD/HDMI port topology snapshot");
static int intelxefb_backlight_stats SYSCTL_HANDLER_ARGS {
	char buf[512];
	const auto &s = gBacklight;
	snprintf(buf, sizeof(buf), "published=%u sense=%u dsyp=%u brightness=%u linear=%u probe=%u "
	         "bklt=%u aux_ok=%u aux_fail=%u dsyp_state=%u maximum=%u user_slider=%u last_raw=%u "
	         "readback_raw=%u valid=%u integer=%u requested=%u",
	         s.published.get(), s.sense.get(), s.dsyp.get(), s.integer.get(), s.linear.get(), s.probe.get(),
	         s.bklt.get(), s.writes.get(), s.failed.get(), s.state.get(), s.maximum.get(), s.user.get(),
	         s.last.get(), s.readback.get(), s.valid.get(), s.integer.get(), s.requested.get());
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_backlight_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, intelxefb_backlight_stats, "A", "MTL internal panel brightness and AUX writes");
static int intelxefb_tile4_stats SYSCTL_HANDLER_ARGS {
	if (!gThumbFB) return ENXIO;
	char buf[1024];
	gThumbFB->tileStats(buf, sizeof(buf));
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_tile4, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_tile4, "I", "Allow Tile4 scanout");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_tile4_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_tile4_stats, "A", "Tile4 scanout state");
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
static uint32_t gPeekOff = 0x70180;   // PLANE_CTL(A)
static int intelxefb_peek SYSCTL_HANDLER_ARGS;
// debug.intelxefb_poke: write a value to the display register debug.intelxefb_peek last selected (display engine range only)
static int intelxefb_poke SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_poke, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_poke, "IU",
            "write: value for the display register at debug.intelxefb_peek");
// debug.intelxefb_dpcd: write an address to read the sink's DPCD byte there; write 0x40000000 | addr << 8 | byte to write it
static uint32_t gDpcdAddr = 0;
static int intelxefb_dpcd SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_dpcd, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_dpcd, "I",
            "write: DPCD address to read (or 0x40000000|addr<<8|byte to write); read: the byte, -1 on AUX failure");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_peek, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_peek, "IU",
            "write: MMIO offset to read; read: the register at that offset");
#endif

static int intelxefb_mode SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_mode, "I",
            "current display mode; write a mode id to program its plane and scaler (test)");

// debug.intelxefb_link: display link actions (fb/IntelXeLink.cpp), only ever started by a write here. 0 = read-only dump of
// the output (registers, DPCD, C20 PLL context and levels over the PHY message bus), 1 = retrain the link at its rate
// with the PLL kept, 2 = full modeset with Linux's C20 table, 3 = full modeset with the C20 context read back from the
// PHY. Read: the last result (0 success, negative = the failed step, 1 = never run). debug.intelxefb_linklog: its log.
static int gLinkResult = 1;
static volatile UInt32 gLinkBusy = 0;
static int intelxefb_link SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_link, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_link, "I",
            "write 0 dump, 1 retrain, 2 full modeset (table), 3 full modeset (PHY readback), 4 power down (wake: 2), 5 save state, 6 modeset from the saved state; read: last result");
static int intelxefb_linklog SYSCTL_HANDLER_ARGS;
SYSCTL_INT(_debug, OID_AUTO, intelxefb_uma_modes, CTLFLAG_RD | CTLFLAG_LOCKED, &gUmaModeChanges, 0, "UMA mode changes");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_uma_first_flips, CTLFLAG_RD | CTLFLAG_LOCKED, &gUmaFirstFlips, 0, "UMA mode changes followed by a new live flip");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_gpuscale, CTLFLAG_RD | CTLFLAG_LOCKED, &gGpuScale, 0,
           "issue #10: 1 = driver modes smaller than the panel are GPU scaled by WindowServer (plane native), 0 = plane scaler; "
           "set at start by boot-arg intelxefb_gpuscale or NVRAM intelxefb-gpuscale");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_scaler_late_detach, CTLFLAG_RW | CTLFLAG_LOCKED, &gScalerLateDetach, 0,
           "1 = a mode change detaches the plane scaler after the plane arm (Linux order); 0 = before it (default); "
           "always after it with intelxefb_gpuscale 1; boot-arg intelxefb_scaler_late_detach=1 sets it at start");
// DP Adaptive-Sync (VRR). debug.intelxefb_vrr: 1 = on, 0 = off (fixed refresh exactly as before); EPERM with -intelxefb_novrr,
// ENOTSUP when the monitor/port is not capable, EIO when enabling failed (state stays off). Recovery from a dark panel:
// sysctl debug.intelxefb_vrr=0 then debug.intelxefb_link=1 (retrain).
static int intelxefb_vrr SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrr, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vrr, "I",
            "DP Adaptive-Sync: 1 force on, 0 force off, -1 follow the display mode ('Variable' refresh in Displays); read: on/off now");
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_vrr_vbl, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrVbl, 0,
            "VRR: VBL callbacks 0 = per panel frame, 1 = fixed tick (default), 2 = per frame + tick when idle, "
            "3 = tick re-anchored at each frame start (vrrpace)");
static int phaseStats SYSCTL_HANDLER_ARGS {
	using XeSegments::read;
	XeSegments::Output out{req, 0}; out.header();
	char buf[320];
	snprintf(buf, sizeof buf, "op4=%llu unlocked=%llu valid=%llu reread=%llu over_2_periods=%llu no_period=%llu legacy=%llu\n",
		read(gPhase.calls), read(gPhase.unlocked), read(gPhase.valid), read(gPhase.reread), read(gPhase.rejected), read(gPhase.noPeriod), read(gPhase.legacy));
	out.write(buf); out.row("op4", "query", gPhase.query); out.row("vbl", "irq_to_thread", gPhase.irq);
	return out.finish();
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_phase_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY, nullptr, 0, phaseStats, "A", "UMA VBlank phase and latency");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vrr_stamp, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrStamp, 0,
            "VRR time stamps: 0 = none, 1 = every frame start to the display pipe (CoreDisplay; 0.1.7), 2 = one per flip, after its completion, "
            "3 = every frame start to NMXAccel only, carried on the transaction completions (debug.nmxaccel_vrr_txn; default)");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vrr_stamp_late, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrStampLate, 0,
            "VRR: 0 = a frame's time stamp before its flip's completion (default), 1 = after it (vrrpace)");
static int intelxefb_vrr_stats_reset SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrr_stats_reset, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vrr_stats_reset, "I",
            "write 1: start debug.intelxefb_pacing's VRR VBL counters (calls, ages, per-second rates) over");
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_vrr_tick_us, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrTickUs, 0,
            "VRR: tick of VBL modes 1/2 in us, 0 = the panel's minimum frame");
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_vrr_pace_lo_pct, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrPaceLo, 0,
            "VRR cadence pacer: frames no shorter than the content's cadence minus this % (0 = pacer off)");
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_vrr_pace_hi_pct, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrPaceHi, 0,
            "VRR cadence pacer: frames no longer than the cadence plus this %");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vrr_lfc, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrLfc, 0,
            "VRR: 1 = repeat frames below the panel's minimum rate (LFC)");
SYSCTL_UINT(_debug, OID_AUTO, intelxefb_vrr_floor_hz, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrFloorHz, 0,
            "VRR: lowest refresh in Hz (0 = the panel's minimum; a higher floor avoids VA-panel flicker at idle); applied when VRR is switched on");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vrr_window, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrWindow, 0,
           "VRR window in a Variable mode: 0 = fixed [vmin, vmax] (Linux), 1 = CoreDisplay's longest frame only, 2 = CoreDisplay's window and the cadence pacer (until 0.1.8)");
static int intelxefb_irq SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_irq, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_irq, "I",
            "1 = vblank/flip-done/hotplug by display interrupt through IntelXe.kext, 0 = polling timer (-intelxefb_noirq at boot)");
static int intelxefb_vrr_modes SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrr_modes, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vrr_modes, "I",
            "1 = publish IOFBTimingRange (adaptive sync) for CoreDisplay's 'Variable' refresh modes; takes effect when WindowServer starts");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_hwcursor, CTLFLAG_RW | CTLFLAG_LOCKED, &gHwCursor, 0,
            "1 = hardware cursor plane (0: declined at the next cursor image, WindowServer draws it; -intelxefb_nohwcursor: never)");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_wa_skip, CTLFLAG_RW | CTLFLAG_LOCKED, &gDispWaSkip, 0,
            "waaudit: display workarounds to leave out, bit 0 = Wa_22021048059 (DSS clock gating with the second pipe's power well); 0 = all on (Linux, default)");
static int intelxefb_pm SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_pm, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_pm, "I",
            "read: 1 = pagingState on; write 1 = restore a WindowServer stuck after a wake (paging off, framebuffer powered), "
            "2 = power-path test while the display sleeps (result in debug.intelxefb_pminfo)");
static int intelxefb_pminfo SYSCTL_HANDLER_ARGS;
static int intelxefb_hpd SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_hpd, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_hpd, "I",
            "write 1 = handle a short HPD pulse on the panel's port now, 2 = a long one (as if the sink sent it; result in debug.intelxefb_hpdinfo)");
static int intelxefb_hpdinfo SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_hpdinfo, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_hpdinfo, "A",
            "hotplug: panel pin, interrupt/polling, pulses, storms, retrains, registers, last pulse handled");
// edidhpd: the panel's EDID read again at every detection (long pulse + 1 s retries); a stable change rebuilds the mode
// list and raises the connect interrupt. Test knobs (root only, for remote tests without a reboot or the monitor's buttons):
// edid_reprobe runs the re-read/compare/rebuild/notify step now; edid_test_drop_displayid=1 makes every re-read lose its
// DisplayID blocks (the Odyssey G5's standby EDID: no 180 Hz timing) until it is written 0 and the EDID re-read again.
static int intelxefb_edid_reprobe SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_edid_reprobe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_edid_reprobe, "I",
            "test: write 1 = read the panel's EDID again now; rebuild the mode list and raise the connect interrupt if it changed "
            "(0 ok, EIO read failed, EAGAIN two reads differ, EBUSY not applied; result in debug.intelxefb_edidinfo)");
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
static int intelxefb_edid_test_drop_displayid SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_edid_test_drop_displayid, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
            intelxefb_edid_test_drop_displayid, "I",
            "test only: 1 = EDID re-reads drop their DisplayID blocks (the standby EDID), 0 = as read; takes effect at the next re-read");
#endif
static int intelxefb_edidinfo SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_edidinfo, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_edidinfo, "A",
            "EDID re-detection: the EDID in use, mode count, current mode, counters, last re-read, the sink's DPCD at the last detection");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_pminfo, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_pminfo, "A",
            "framebuffer power state, pagingState, IOGraphics' power notifications, recoveries, last test");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_pm_guard, CTLFLAG_RW | CTLFLAG_LOCKED, &gPmGuard, 0,
            "1 = 5 s after a resume, restore pagingState if IOGraphics' wake left it off while the framebuffer is powered");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_dpms, CTLFLAG_RW | CTLFLAG_LOCKED, &gDpms, 0,
            "1 = display sleep turns the output off (sink D3, transcoder/DDI/PLL off) and wakes with a full modeset");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vbl_precise, CTLFLAG_RW | CTLFLAG_LOCKED, &gVblPrecise, 0,
            "1 = the VBL timer wakes in two legs so timer coalescing cannot delay vblank/flip-done handling by ~0.7 ms");
static int frameTraceRead SYSCTL_HANDLER_ARGS {
	static xft::Snapshot snapshot;
	static unsigned busy;
	if (!arg2 && !req->oldptr) return SYSCTL_OUT(req, nullptr, sizeof snapshot);
	if (__atomic_exchange_n(&busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
	const unsigned pipe = __atomic_load_n(&gTracePipe, __ATOMIC_ACQUIRE);
	int err = pipe < 4 ? EAGAIN : ENXIO;
	if (pipe < 4 && gFrameTrace[pipe].snapshot(snapshot)) {
		if (!arg2) err = SYSCTL_OUT(req, &snapshot, sizeof snapshot);
		else {
			const auto &h = snapshot.h;
			char b[640];
			int n = snprintf(b, sizeof b, "pipe=%u epoch=%llu scan_n=%llu scan_dhw1=%llu r_scan_permille=%llu flip_n=%llu flip_dhw1=%llu flip_dhw2=%llu flip_dhw_gt2=%llu r_flip_permille=%llu tile4_n=%llu dpt_n=%llu last_hw_frame=%u flip_p99_us=%u psr_idle_n=%u",
			    h.pipe, h.epoch, h.scanSamples, h.scan1, xft::rate(h.scan1,h.scanSamples), h.presentSamples, h.flip1, h.flip2, h.flipMore,
			    xft::rate(h.flip1,h.presentSamples), h.tile4, h.dpt, h.lastHwFrame, xft::p99(snapshot), xft::psrIdleCount(snapshot));
			err = n < 0 || (size_t)n >= sizeof b ? EOVERFLOW : SYSCTL_OUT(req, b, (size_t)n+1);
		}
	}
	__atomic_store_n(&busy, 0u, __ATOMIC_RELEASE);
	return err;
}
#include "../IntelXe/xe_sleep_diag.hpp"
static XeSleepDiag fbSleep;
static int fbSleepRead SYSCTL_HANDLER_ARGS {
	return fbSleep.read(req, "pipe,cdclk,transconf,ddi_func,well1,well2,reserved,reserved");
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_sleep_diag, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, fbSleepRead, "A", "MTL display transition samples");
static int fbJoinRead SYSCTL_HANDLER_ARGS {
	return gFbJoin.dump([&](void *p, unsigned n) { return SYSCTL_OUT(req, p, n); });
}
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_present_join_v2, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, fbJoinRead, "S,xev2_fb", "Accepted MTL presents");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_frame_trace, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, frameTraceRead, "S,xft_snapshot", "XFT1 hardware frames");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_frame_trace_summary, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 1, frameTraceRead, "A", "hardware scan and flip cadence");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_flip_first, CTLFLAG_RW | CTLFLAG_LOCKED, &gFlipFirst, 0,
            "presentcost: 1 = the VBL thread completes the flip in flight before calling the VBL clients; 0 = after them (default)");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_vrrlog_on, CTLFLAG_RW | CTLFLAG_LOCKED, &gVrrLogOn, 0,
            "1 = record frames, flips, pushes and VBL callbacks in debug.intelxefb_vrrlog");
static int intelxefb_vrrlog SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrrlog, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vrrlog, "S",
            "VRR event ring: uint32 next index, then 8192 x {u32 us, u16 type, u16 x, u32 a, u32 b}");
static int intelxefb_vrrinfo SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vrrinfo, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vrrinfo, "A",
            "VRR state and registers");
// debug.intelxefb_pacing: what paces the display (vblank interrupt, polling, VRR timer), its period, and since the last
// wake (or start) the vblank interrupts per pipe, the VBL thread's runs, the calls per VBL client and when they came, the
// flips, the VBL multiplier IOGraphics was given. Counters and timings only: any user may read it (the report does).
static int intelxefb_pacing SYSCTL_HANDLER_ARGS;
static int intelxefb_lifecycle SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_lifecycle, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_lifecycle, "A",
            "MTL boot and shutdown stage deltas in us from the corresponding start (-1 if not reached)");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_pacing, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_pacing, "A",
            "display pacing: source, period, and per-pipe vblank interrupts, VBL client calls and flips since the last wake");
SYSCTL_INT(_debug, OID_AUTO, intelxefb_uma_discrete, CTLFLAG_RW | CTLFLAG_LOCKED, &gUmaDiscrete, 0, "Use non-contiguous UMA descriptors for opted-in clients");
static int intelxefb_vram_pool SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_vram_pool, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_vram_pool, "A",
            "bounded contiguous nvAllocVram reuse pool counters and cached bytes");
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_linklog, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_linklog, "A",
            "log of the last debug.intelxefb_link action");
// The second display pipe (docs/design/DESIGN-second-pipe.md). _mode and _plan are registered always: the plan only
// reads registers (a dry run on the one-monitor machine). debug.intelxefb_pipeb only with -intelxefb_pipeb.
static char gPipeBMode[40] = "";
SYSCTL_STRING(_debug, OID_AUTO, intelxefb_pipeb_mode, CTLFLAG_RW | CTLFLAG_LOCKED, gPipeBMode, sizeof gPipeBMode,
              "the second pipe's mode for debug.intelxefb_pipeb_plan: empty = pipe A's timing, WxH@Hz (CVT-RB), WxH@Hzn "
              "(CVT), edid (the scanned sink's); optional :a / :tc1..:tc4 for the port");
static int intelxefb_pipeb_plan SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_pipeb_plan, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, intelxefb_pipeb_plan, "A",
            "dry run: pipe A recomputed next to its live registers, and what a second pipe would be programmed with");
static int intelxefb_pipeb SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, intelxefb_pipeb, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, intelxefb_pipeb, "I",
            "second pipe (-intelxefb_pipeb): read 1 lit, 0 off, < 0 the last error; write 1 scan + light, 0 off, 2 scan");

// Stage 3 of the frame path: scan-out slots and flips for NMXAccel (struct NMXScanout above). Every register change
// is under the display lock, so a flip, a mode change, display sleep and the link actions never interleave; a flip
// arms PLANE_SURF only (PLANE_CTL keeps linear XRGB8888, PLANE_STRIDE stays, since a slot must have the mode's pitch),
// which is Linux's skl_plane_update_arm minus the registers that do not change.
IOReturn IntelXeFramebuffer::scanout(NMXScanout *r)
{
	if (!fRegs || fPipe < 0 || !fFlipLock || (fStopping && r->op != 1)) return kIOReturnNotReady;
	r->immediate = 0;
	switch (r->op) {
	case 0: {   // map
		const uint64_t need = (uint64_t)r->pitch * r->height;
		// linear surfaces: 64-byte stride units, 4 KB-aligned base (tgl_plane_min_alignment for linear on Xe2)
		const bool runs = r->version >= 3 && r->runs && r->nRuns;
		const bool tile4 = fUma && runs && (r->memoryFlags & 2);
		const uint32_t mapFmt = r->version >= 2 ? r->pad2 : 0u;
		if (mapFmt && (!fUma || !fHdrReady || mapFmt != xehdr::kFourccRgha)) return kIOReturnUnsupported;
		const uint32_t slotCpp = (fUma && fHdrReady && (mapFmt == xehdr::kFourccRgha ||
		    (r->pitch >= (uint64_t)r->width * 8ull && fModeRB && r->pitch != fModeRB))) ? 8u : 4u;
		const bool umaGeomOk = intelxeuma::fitsSurface(tile4, r->width, r->height, r->pitch, slotCpp, r->size);
		if (!r->width || !r->height || (r->pitch & 63) || r->pitch < (uint64_t)r->width * slotCpp || r->size < need || r->size > kSlotSpan ||
		    (!runs && (r->dpa & 0xFFF)) || (runs && r->nRuns > (fUma ? 16384u : 4096u)) ||
		    (fUma && (!runs || (r->memoryFlags & ~2u) != 1 || !umaGeomOk)))
			return kIOReturnBadArgument;
		NMXDpaRun *copy = nullptr;
		if (runs) {   // validate and keep a copy: 4 KB aligned runs that cover the buffer
			uint64_t total = 0;
			for (uint32_t k = 0; k < r->nRuns; k++) {
				if ((r->runs[k].dpa & 0xFFF) || (r->runs[k].len & 0xFFF) || !r->runs[k].len) return kIOReturnBadArgument;
				if (fUma && !intelxeuma::dmaRange(r->runs[k].dpa, r->runs[k].len)) return kIOReturnBadArgument;
				total += r->runs[k].len;
			}
			if (total < ((r->size + 0xFFF) & ~0xFFFull)) return kIOReturnBadArgument;
			copy = (NMXDpaRun *)IOMalloc(r->nRuns * sizeof(NMXDpaRun));
			if (!copy) return kIOReturnNoMemory;
			bcopy(r->runs, copy, r->nRuns * sizeof(NMXDpaRun));
		}
		if (!fSlotsOk) { if (copy) IOFree(copy, r->nRuns * sizeof(NMXDpaRun)); return kIOReturnNoResources; }   // the slot window belongs to someone else: frames are copied
		dispLock();
		if (fStopping || (fUma && (fSysSuspended || fRestorePending))) {
			const IOReturn error = fStopping ? kIOReturnNotReady : kIOReturnBusy;
			dispUnlock();
			if (copy) IOFree(copy, r->nRuns * sizeof(NMXDpaRun));
			return error;
		}
		// next fit: a slot just unmapped is the last to be reused, so no translation the display may still hold for it
		// meets a new buffer (xe invalidates only the GT's GGTT TLBs on a GGTT update, not the display's)
		int i = -1;
		const uint64_t surfEnd = (uint64_t)fSurf + (uint64_t)fRowBytes * fHeight;
		for (uint32_t k = 0; k < (uint32_t)kSlots && i < 0; k++) {
			const uint32_t c = (fSlotNext + k) % (uint32_t)kSlots;
			const uint64_t g0 = kSlotGgtt + (uint64_t)c * kSlotSpan;
			// never over the firmware's surface, nor over PTEs something else wrote (a free slot's first PTE is 0)
			if (fSlot[c].used || fSlot[c].quarantined || (g0 < surfEnd && g0 + kSlotSpan > fSurf)) continue;
			// the firmware leaves unused GGTT entries all ones (read on the B580, 2026-10-28): no real mapping looks so
			// (with the window reserved in IntelXe.kext's allocator it is ours whatever a stale PTE says: after a warm reboot
			// they hold the last boot's mappings, or firmware fill such as 0xfffffff3ffffffff)
			const uint64_t p0 = pte((uint32_t)g0);
			if (fSlotsOwned < 1 && (p0 & 1) && p0 != ~0ull) {
				static uint32_t said;
				if (said++ < 4) FBLOG("scan-out slot %u: GGTT 0x%llx already mapped (pte 0x%llx) -- not used", c, g0, p0);
				continue;
			}
			i = (int)c;
		}
		if (i < 0) { dispUnlock(); if (copy) IOFree(copy, r->nRuns * sizeof(NMXDpaRun)); return kIOReturnNoResources; }
		fSlotNext = (uint32_t)(i + 1) % (uint32_t)kSlots;
		const uint32_t g = kSlotGgtt + (uint32_t)i * kSlotSpan;
		const uint64_t size = (r->size + 0xFFF) & ~0xFFFull;
		Slot &sl = fSlot[i];
		if (tile4 && !tileReady()) {
			dispUnlock();
			IOFree(copy, r->nRuns * sizeof(NMXDpaRun));
			return kIOReturnUnsupported;
		}
		sl.used = true; sl.tile4 = tile4; sl.cpp = (uint8_t)slotCpp; sl.gen = ++fSlotGen; sl.dpa = runs ? copy[0].dpa : r->dpa; sl.size = size; sl.w = r->width; sl.h = r->height; sl.pitch = r->pitch;
		sl.runs = copy; sl.nRuns = runs ? r->nRuns : 0;
		if (sl.nRuns == 1) { IOFree(sl.runs, sizeof(NMXDpaRun)); sl.runs = nullptr; sl.nRuns = 0; }   // one run: contiguous
		if (intelxeuma::usesDpt(fUma, tile4, fChicken) && !sl.allocateTable()) {
			if (fTen) disablePackedLocked("dpt-allocation");
			if (fHdrReady) disableHdrLocked("dpt-allocation");
			sl.releaseTable();
			if (sl.runs) IOFree(sl.runs, sl.nRuns * sizeof(NMXDpaRun));
			sl = {};
			dispUnlock();
			return kIOReturnNoResources;
		}
		slotPtes(sl, g);
		(void)pte(g + sl.mappedBytes() - 4096);   // posting read: the PTEs are in before the plane can be armed with them
		if (fUma && !systemMap()) {
			if (fTen && tile4) disablePackedLocked("slot-map");
			if (fHdrReady && tile4) disableHdrLocked("slot-map");
			if (!slotClearLocked(i)) r->ggtt = g; // caller must retain the pin
			dispUnlock();
			return kIOReturnIOError;
		}
		// the thumbnail's view (contiguous buffers inside the BAR2 window only; otherwise it shows the firmware surface)
		if (!fUma && !sl.nRuns && sl.dpa + size <= fBarLen)
			if (IODeviceMemory *m = IODeviceMemory::withRange(fBarBase + sl.dpa, (IOPhysicalLength)size)) { sl.cpu = m->map(kIOMapWriteCombineCache); m->release(); }
		r->ggtt = g; r->gen = sl.gen;
		if (fUma) {
			static unsigned reports;
			if (reports++ < 12) FBLOG("slot %d g=0x%x %s GGTT flags=0x%llx DPT pages=%u dst_stride=%u dpt_entries=%u pixel pages=%u pixel flags=0x%llx", i, g,
			    sl.dpt ? "Tile4 DPT" : tile4 ? "Tile4 direct" : "Linear direct", intelxeuma::displayPte(true, 0, 0),
			    sl.dpt ? sl.mappedBytes() >> 12 : 0, sl.dptDstStride, sl.dptEntries, (unsigned)(size >> 12), sl.dpt ? (2ull << 52) | 1 : intelxeuma::displayPte(true, 0, 0));
			dispUnlock();
			return kIOReturnSuccess;
		}
		const uint32_t nr = sl.nRuns ? sl.nRuns : 1;
		dispUnlock();
		static uint32_t logs;
		if (logs++ < 12) FBLOG("scan-out slot %d: GGTT 0x%x -> VRAM 0x%llx (%llu KB in %u run%s) %ux%u pitch %u, PTE bits 0x%llx", i, g, sl.dpa,
		                       size >> 10, nr, nr == 1 ? "" : "s", r->width, r->height, r->pitch, fPteFlags);
		return kIOReturnSuccess;
	}
	case 1: {   // unmap
		dispLock();
		for (int t = 0; ; ++t) {
			if (!fRegs || fPipe < 0 || !fFlipLock) { dispUnlock(); return kIOReturnNotReady; }
			if (fUma && (fSysSuspended || fRestorePending || fLife.shutdown.get())) { dispUnlock(); return kIOReturnBusy; }
			// A failed clear invalidates the generation, but is never proof of retirement.
			const uint32_t index = (r->ggtt - kSlotGgtt) / kSlotSpan;
			if (fUma && index < kSlots && fSlot[index].quarantined) { dispUnlock(); return kIOReturnBusy; }
			int i = slotOf(r->ggtt, r->gen);
			if (i < 0) { dispUnlock(); return kIOReturnNotFound; }
			const bool live = surfLive() == r->ggtt;
			if (!t && (live || surfArmed() == r->ggtt || pendOn(r->ggtt))) {
				if (!r->force) { dispUnlock(); return kIOReturnBusy; }
				homeLocked();
			}
			if (!live || t == 100) {
				if (fUma && (live || surfArmed() == r->ggtt)) { dispUnlock(); return kIOReturnBusy; }
				if (live) FBLOG("scan-out slot %d still live after 100 ms -- unmapped anyway", i);
				const bool cleared = slotClearLocked(i);
				dispUnlock();
				return cleared ? kIOReturnSuccess : kIOReturnBusy;
			}
			dispUnlock();
			IOSleep(1);
			dispLock();
		}
	}
	case 2:     // flip
	case 3: {   // home
		dispLock();
		if (fStopping) { dispUnlock(); return kIOReturnNotReady; }
		uint32_t traceFlags = r->op == 3 ? xft::Home : 0u;
		if (intelxepace::completeWithoutLatch(fUma, fBlanked, fSysSuspended, fRestorePending, r->op)) {
			// No new hardware ownership: preserve the last armed mapping and do
			// not touch plane layout, DPT, colour or VRR while powered down.
			traceFrame(traceFlags | xft::Immediate);
			r->immediate = 1;
			dispUnlock();
			return kIOReturnSuccess;
		}
		uint32_t target = homeGgtt();
		bool tile4 = false;
		uint32_t flipFmt = 0u;
		uint32_t flipPitch = fModeRB;
		bool flipRgha = false;
		if (r->op == 2) {
			const uint32_t reqFmt = r->version >= 2 ? r->pad2 : 0u;
			int i = slotOf(r->ggtt, r->gen);
			if (i < 0 || fSlot[i].w != fModeW || fSlot[i].h != fModeH) { dispUnlock(); return kIOReturnNotFound; }
			if (reqFmt == xehdr::kFourccRgha) {
				if (!fUma || !fHdrReady || !fSlot[i].tile4 || fSlot[i].cpp != 8u ||
				    !xehdr::fitsSurface(true, fModeW, fModeH, fSlot[i].pitch, 8u, fSlot[i].size)) {
					dispUnlock(); return kIOReturnUnsupported;
				}
				xehdr::Watermarks wm8 = {};
				if (!computeTile4Wm8Locked(fSlot[i].pitch, wm8)) {
					fHdrFailReason = "wm8-ddb";
					dispUnlock(); return kIOReturnUnsupported;
				}
				fTileWm8 = wm8;
				flipFmt = xehdr::kFourccRgha;
				flipPitch = fSlot[i].pitch;
				flipRgha = true;
			} else {
				if (reqFmt && !(fTen && reqFmt == xehdr::kFourccL10r)) { dispUnlock(); return kIOReturnUnsupported; }
				if (fSlot[i].cpp != 4u || fSlot[i].pitch != fModeRB) { dispUnlock(); return kIOReturnNotFound; }
				flipFmt = reqFmt;
			}
			target = r->ggtt; tile4 = fSlot[i].tile4;
			if (tile4) traceFlags |= xft::Tile4;
			if (fSlot[i].dpt) traceFlags |= xft::DPT;
			if (tile4) {
				if (!tileReady() || fBlanked || intelxeuma::usesDpt(true, true, rd(0x7026c + (uint32_t)fPipe * 4096)) != (fSlot[i].dpt != nullptr)) {
					dispUnlock(); return kIOReturnUnsupported;
				}
				if (fSlot[i].dpt) target = intelxeuma::dptSurf(target, 0);
			}
		}
		if (pendOn(0)) { dispUnlock(); return kIOReturnBusy; }   // NMXAccel keeps one flip in flight
		if (r->op == 3 && (!fUma || (fLayoutKnown && !fLayoutTile4 && !fPlaneTen && !fPlaneRgha)) && surfArmed() == homeGgtt() && surfLive() == homeGgtt()) { if (fUma) traceFrame(xft::Home | xft::Immediate); dispUnlock(); r->immediate = 1; return kIOReturnSuccess; }
		// Adaptive-Sync window (debug.intelxefb_vrr_window, IntelXeFBVrrWindow.h). In a Variable mode it stays the mode's
		// [vmin, vmax] by default, as Linux never rewrites FLIPLINE/VMAX on a running VRR timing generator and ends every
		// frame at the first decision line past vmin after the push; CoreDisplay's per-transaction window (vmin + minExt
		// .. vmin + maxExt, as Apple's Intel driver programs it) is counted and logged. Policy 1 takes its longest frame
		// only, policy 2 (and a fixed mode with VRR forced on) both bounds, or the cadence pacer's window without one.
		if (fVrrOn && r->op == 2) {
			const intelxevrr::Request q = { r->version >= 2 && (r->vrrFlags & 1) != 0, r->vrrMinExt, r->vrrMaxExt };
			if (q.valid) {
				fVrrReqs++; fVrrReqMin = q.minExt; fVrrReqMax = q.maxExt;
				if (q.minExt > fVrrReqMinHi) fVrrReqMinHi = q.minExt;
				evLog(kEvWin, (uint16_t)gVrrWindow, q.minExt, q.maxExt);
			}
			const bool pacer = gVrrPaceLo && intelxevrr::pacerRuns(gVrrWindow, fVrrModeWants);
			// fVrrWin: the window is CoreDisplay's (the pacer and LFC stay out); with policy 0 it is the mode's
			fVrrWin = q.valid && (!fVrrModeWants || gVrrWindow > intelxevrr::kFixed);
			const intelxevrr::Window w = intelxevrr::flipWindow(gVrrWindow, fVrrModeWants, fVrrVmin, fVrrVmax, q, pacer, { fVrrFl, fVrrVm });
			setWindow(w.fl, w.vm);   // writes only what changed: nothing in a Variable mode with policy 0
		}
		// where the frame stands before the arm: the push below may end it at once, after which FRMTMSTMP is the new one
		const uint32_t now0 = usNow(), since0 = now0 - rd(FRMTMSTMP(fPipe));
		const bool wantTen = !flipRgha && (flipFmt == xehdr::kFourccL10r);
		const bool wasRgha = fPlaneRgha;
		const bool rearmPsr = fUma && fPsrState.active && (r->op == 3 || flipRgha != wasRgha);
		if (fUma && (r->op == 3 || flipRgha != wasRgha) && !psrDisableLocked("plane change")) {
			dispUnlock(); return kIOReturnBusy;
		}
		if (fUma) psrNotifyActivity();
		if (fUma && (r->op == 3 || !fLayoutKnown || fLayoutTile4 != tile4 || fPlaneTen != wantTen ||
		             fPlaneRgha != flipRgha || fPlanePitch != flipPitch)) {
			fPlaneTen = wantTen;
			fPlaneRgha = flipRgha;
			planeLayout(tile4, flipPitch);
		}
		if (fUma && fHdrReady && (flipRgha != wasRgha))
			updateHdrOutputLocked(fHdrModeActive, flipRgha);
		wr(PLANE_SURF(fPipe), tile4 ? target : target | (rd(PLANE_SURF(fPipe)) & 0xFFFu));
		if (tile4) ++fTileFlips;
		if (flipRgha) ++fHdrRghaFlips;
		// VRR: push right behind the arm, so the frame ends at the next decision line (at once when the panel is already
		// waiting past its minimum frame length) and the flip latches there, then wake the timer just after it
		push((uint16_t)r->op);
		evLog(kEvFlip, (uint16_t)r->op, target, rd(PIPEDSL(fPipe)) & 0xFFFFF);
		if (fBlanked || !r->done) {
			if (fUma) traceFrame(traceFlags | xft::Immediate);
			r->immediate = 1;   // asleep: the plane is off and no picture is waited for
		} else {
			IOSimpleLockLock(fFlipLock);
			fPend.on = true; fPend.aborted = false; fPend.ggtt = target; fPend.done = r->done; fPend.ctx = r->ctx; fPend.cookie = r->cookie;
			fPend.t0 = mach_absolute_time();
			fPend.traceFlags = traceFlags;
			IOSimpleLockUnlock(fFlipLock);
		}
		if (fVrrOn) {
			if (r->op == 2) lfcOnFlip(now0);
			// the flip latches at the decision line: the minimum frame length after the last start of vblank, or now
			const uint32_t in = (since0 < fVrrFlUs ? fVrrFlUs - since0 : 0) + 60;
			if (!fIrqOn) rearm(absIn(early(in)), false);   // with interrupts the vblank wakes the VBL thread
		}
		if (rearmPsr) psrSyncLocked("plane change");
		dispUnlock();
		return kIOReturnSuccess;
	}
	case 4: {
		const auto start = fUma ? mach_absolute_time() : 0;
		auto *lock = fUma ? fDispLock : nullptr;
		if (fUma && !intelxepace::beginQuery([lock] { return lock && IOLockTryLock(lock); },
			[this] { return intelxepace::queryAccessible(fStopping, fSysSuspended || fRestorePending, fRegs != nullptr, fPipe); },
			[lock] { IOLockUnlock(lock); })) return kIOReturnNotReady;
		r->armed = surfArmed(); r->live = surfLive();
		if (r->version >= 4) {
			uint32_t since = ~0u;
			if (!fUma) { if (fVblLocked) since = usSinceVblank(); r->frameNs = fFrameNs; }
			else {
				r->frameNs = fFrameNs;
				r->pad = ~0u;
				if (!fVblLocked) XeSegments::count(gPhase.unlocked);
				else if (!r->frameNs) XeSegments::count(gPhase.noPeriod);
				else {
					const auto sample = intelxepace::queryPhase([this] { return rd(FRMCOUNT(fPipe)); },
						[this] { return rd(FRMTMSTMP(fPipe)); }, [this] { return rd(TIMESTAMP_CTR); },
						r->frameNs, r->pad);
					since = sample.us;
					if (sample.reread) XeSegments::count(gPhase.reread);
					XeSegments::count(since == ~0u ? gPhase.rejected : gPhase.valid);
				}
			}
			r->vblAgoNs = since == ~0u ? ~0ull : (unsigned long long)since * 1000;
		} else if (fUma) XeSegments::count(gPhase.legacy);
		if (lock) IOLockUnlock(lock);
		if (fUma) { XeSegments::count(gPhase.calls); phaseLatency(gPhase.query, start); }
		return kIOReturnSuccess;
	}
	}
	return kIOReturnBadArgument;
}

// ---- DP Adaptive-Sync (VRR) ----------------------------------------------------------------------------------------
// Linux 7.2 drivers/gpu/drm/i915/display/intel_vrr.c for display 14 (BMG is 14.01), as it switches VRR on a running pipe
// (fastset): intel_vrr_set_transcoder_timings (fixed vmin = vmax = flipline, VRR_CTL guardband without enable,
// TRANS_VRR_VSYNC, EMP_AS_SDP_TL on 14.01), then intel_vrr_enable (vmin/vmax/flipline, TRANS_PUSH_EN, VRR_CTL enable);
// intel_vrr_disable undoes it (VRR_CTL without enable, wait for VRR_EN_LIVE to clear, PUSH_EN off, fixed timings).
// Each flip is followed by intel_vrr_send_push. The sink's MSA_TIMING_PAR_IGNORE_EN (DPCD 0x107 bit 7) is what Linux
// sets during link training when the mode is in the VRR range; Apple's Intel driver flips it at runtime
// (AppleIntelPort::enableVRR / disableVRR read-modify-write 0x107), which is what happens here.

void IntelXeFramebuffer::vrrProbeCaps()
{
	fVrrCapable = false;
	if (fUma) {
		fVrrAllowed = false;
		fProbedLo = fEdidParse ? (uint32_t)fEdidParse->minVfreq : 0;
		fProbedHi = fEdidParse ? (uint32_t)fEdidParse->maxVfreq : 0;
		fNativeRange = {};
		if (fInternalPanel && fPipe >= 0 && fRegs)
			fNativeRange = xepanel::timing(fPclk, fHT, fVT, fHeight, rd(TRANS_SET_CONTEXT_LATENCY(fPipe)) & 0xffff,
			    VRR_CTL_GUARDBAND_MASK, gVrrFloorHz > 48 ? gVrrFloorHz : 48);
		fVrrReason = !fInternalPanel ? "not-edp" : !fEdidParse ? "no-edid" :
		    fProbedLo != 48 || fProbedHi != 120 ? "edid-range" : (fRxValid & 12) != 12 ? "aux" :
		    fRx[2] & 1 ? "branch" : !(fRx[3] & 64) ? "msa" :
		    !fNativeRange.min || fVSS <= fHeight || fVSE <= fVSS || fVSE > fVT ? "timing" : nullptr;
		fVrrCapable = !fVrrReason;
		fVrrAllowed = fVrrCapable && fPanelVrr;
		fVrrMinHz = fVrrAllowed ? fProbedLo : 0;
		fVrrMaxHz = fVrrAllowed ? fProbedHi : 0;
		if (!fVrrReason) fVrrReason = fPanelVrr ? "ok" : "boot-disabled";
		return;
	}
	if (!fEdidParse) { FBLOG("vrr: no EDID, not capable"); return; }
	// drm_edid.c:6504 drm_get_monitor_range (v10m, fb/IntelXeEdid.cpp): EDID 1.4, continuous frequency, a range limits
	// descriptor of the "range limits only" kind; min/max vertical rate with the 1.4 offset flags. v10l read the first
	// range descriptor of any kind and any EDID version.
	const uint32_t lo = (uint32_t)fEdidParse->minVfreq, hi = (uint32_t)fEdidParse->maxVfreq;
	uint8_t dsp = 0xFF, msa = 0;
	const bool ok5 = dpcd(0x005, &dsp, 1, false) == 0, ok7 = dpcd(0x007, &msa, 1, false) == 0;
	fVrrMinHz = lo; fVrrMaxHz = hi;
	// intel_vrr_is_capable: DP, not a branch device, drm_dp_sink_can_do_video_without_timing_msa, range wider than 10 Hz
	fVrrCapable = lo && hi && lo < hi && hi - lo > 10 && ok5 && !(dsp & 1) && ok7 && (msa & 0x40);
	FBLOG("vrr: EDID range %u-%u Hz, DPCD 005 0x%02x 007 0x%02x (MSA ignore %s) -> %s", lo, hi, dsp, msa,
	      (msa & 0x40) ? "supported" : "not supported", fVrrCapable ? "capable" : "not capable");
	if (fVrrCapable) {
		char r[24]; snprintf(r, sizeof r, "%u-%u", lo, hi);
		setProperty("IntelXeFBVRRRange", r);
	}
}

// vmin = the mode's vertical total (intel_vrr_compute_vmin: fixed and variable timings share the guardband), vmax = the
// longest total at the panel's lowest rate (intel_vrr_compute_vmax), guardband = vmin - vdisplay - set context latency
// (the full vblank, intel_vrr_max_vblank_guardband; it keeps the vsync pulse inside the guardband for every mode).
bool IntelXeFramebuffer::vrrCompute(uint32_t vt)
{
	if (!fPclkCur || !fHT || !fVrrMinHz || !vt) return false;
	if (fUma) {
		const auto t = xepanel::timing(fPclkCur, fHT, vt, fHeight, rd(TRANS_SET_CONTEXT_LATENCY(fPipe)) & 0xffff,
		    VRR_CTL_GUARDBAND_MASK, gVrrFloorHz > 48 ? gVrrFloorHz : 48);
		if (vt != fVT || fPclkCur != fPclk || !t.accepts(fVrrModeExt)) return false;
		fVrrVmin = t.min; fVrrVmax = fVrrModeExt ? vt + fVrrModeExt : t.max; fVrrGuard = t.guard;
		fVrrVminUs = (uint32_t)((uint64_t)fHT * fVrrVmin * 1000000ull / fPclkCur);
		fVrrVmaxUs = (uint32_t)((uint64_t)fHT * fVrrVmax * 1000000ull / fPclkCur);
		return true;
	}
	const uint32_t hz = (uint32_t)(fPclkCur / ((uint64_t)fHT * vt));
	if (hz + 1 < fVrrMinHz || hz > fVrrMaxHz + 1) { FBLOG("vrr: mode at %u Hz is outside the panel's %u-%u Hz", hz, fVrrMinHz, fVrrMaxHz); return false; }
	const uint32_t floorHz = gVrrFloorHz > fVrrMinHz && gVrrFloorHz < hz ? gVrrFloorHz : fVrrMinHz;
	uint64_t vmax = fPclkCur / ((uint64_t)fHT * floorHz);
	// a variable timing from CoreDisplay names its own longest frame; never past the panel's lowest rate
	if (fVrrModeExt && vt + fVrrModeExt < vmax) vmax = vt + fVrrModeExt;
	if (vmax < vt) vmax = vt;
	if (vmax > 0xFFFFF) vmax = 0xFFFFF;
	const uint32_t scl = rd(TRANS_SET_CONTEXT_LATENCY(fPipe)) & 0xFFFF;
	if (vt > 0xFFFF || vt <= fHeight + scl + 1) return false;
	fVrrVmin = vt; fVrrVmax = (uint32_t)vmax;
	fVrrGuard = vt - fHeight - scl;
	if (fVrrGuard > VRR_CTL_GUARDBAND_MASK) fVrrGuard = VRR_CTL_GUARDBAND_MASK;
	fVrrVminUs = (uint32_t)((uint64_t)fHT * fVrrVmin * 1000000ull / fPclkCur);
	fVrrVmaxUs = (uint32_t)((uint64_t)fHT * fVrrVmax * 1000000ull / fPclkCur);
	return true;
}

bool IntelXeFramebuffer::vrrEnableLocked()
{
	if (fVrrOn) return true;
	if (fUma && !psrBusReadyLocked("vrr-enable")) return false;
	if (fRollback.pending && !vrrDisableLocked("retry before enable")) return false;
	if (!fVrrCapable || !fVrrAllowed || fPipe < 0 || !fRegs || !fFlipLock) return false;
	if (fUma && fFifo.blocked) return false; // latched for this framebuffer lifetime
	const int t = fPipe;
	if (!fVblLocked) { FBLOG("vrr: the pipe's frame timestamps are not live, not enabled"); return false; }
	if (!(rd(TRANS_DDI_FUNC_CTL(t)) & kEnable) || !(rd(TRANSCONF(t)) & kEnable)) { FBLOG("vrr: transcoder not running"); return false; }
	if (rd(TRANS_VRR_CTL(t)) & VRR_CTL_VRR_ENABLE) FBLOG("vrr: VRR_CTL 0x%08x already enabled (firmware?)", rd(TRANS_VRR_CTL(t)));
	if (!vrrCompute(fModeVT)) { FBLOG("vrr: no timings for vertical total %u", fModeVT); return false; }
	uint8_t ds = 0;
	if (vrrAux(DP_DOWNSPREAD_CTRL, &ds, false)) { FBLOG("vrr: DPCD 0x107 read failed, not enabled"); return false; }
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	if (fUma) FBLOG("vrr: pre-takeover VRR_CTL=%08x VRR_VMIN=%08x VRR_VMAX=%08x VRR_FLIPLINE=%08x VRR_PUSH=%08x VRR_VSTATUS=%08x STATUS2=%08x DPCD 0x107=%02x",
	    rd(TRANS_VRR_CTL(t)), rd(TRANS_VRR_VMIN(t)), rd(TRANS_VRR_VMAX(t)), rd(TRANS_VRR_FLIPLINE(t)),
	    rd(TRANS_PUSH(t)), rd(TRANS_VRR_STATUS(t)), rd(TRANS_VRR_STATUS(t) + 0x10), ds);
#endif
	if (fUma) {
		IOSimpleLockLock(fFlipLock);
		fVrrTrace.valid = 0;
		sampleVrr(Trace::PreOff);
		IOSimpleLockUnlock(fFlipLock);
	}
	const uint32_t enable = VRR_CTL_VRR_ENABLE | VRR_CTL_FLIP_LINE_EN | fVrrGuard;
	const bool inPlace = fUma && xepanel::canTakeoverLiveTg(
	    rd(TRANS_VRR_CTL(t)), enable, rd(TRANS_VRR_STATUS(t)), VRR_STATUS_VRR_EN_LIVE,
	    rd(TRANS_PUSH(t)), TRANS_PUSH_EN, rd(TRANS_VRR_VMIN(t)), rd(TRANS_VRR_VMAX(t)),
	    rd(TRANS_VRR_FLIPLINE(t)), fModeVT);
	if (fUma && inPlace) {
		fVrrKeepTg = true;
		if (!fRollback.begin(ds)) return false;
	} else {
		fVrrKeepTg = false;
		// A warm boot can inherit an enabled TG. Establish a confirmed fixed baseline
		// before taking a new rollback snapshot, without ever saving ENABLE as fixed.
		if (fUma && (rd(TRANS_VRR_CTL(t)) & VRR_CTL_VRR_ENABLE)) {
			if (!vrrDisableLocked("inherited panel timing") || vrrAux(DP_DOWNSPREAD_CTRL, &ds, false)) return false;
		}
		if (fUma && ((rd(TRANS_VRR_CTL(t)) & VRR_CTL_VRR_ENABLE) ||
		             (rd(TRANS_VRR_STATUS(t)) & VRR_STATUS_VRR_EN_LIVE) || !fRollback.begin(ds))) return false;
		if (fUma) {
			IOSimpleLockLock(fFlipLock);
			sampleVrr(Trace::PostOff); // also covers an already fixed TG
			IOSimpleLockUnlock(fFlipLock);
		}
	}
	if (!fVrrSaved || fUma) {
		fVrrSaved = true; fMsaBoot = ds;
		fVrrCtlBoot = rd(TRANS_VRR_CTL(t)); fVrrVsyncBoot = rd(TRANS_VRR_VSYNC(t));
		if (intelxeuma::hasEmpSdp(fUma)) fSdpTlBoot = rd(EMP_AS_SDP_TL(t));
	}
	if (!(ds & DP_MSA_TIMING_PAR_IGNORE_EN)) {
		ds |= DP_MSA_TIMING_PAR_IGNORE_EN;
		if (vrrAux(DP_DOWNSPREAD_CTRL, &ds, true)) {
			++fVrrFailures;
			if (fUma) vrrDisableLocked("DPCD write failed");
			FBLOG("vrr: DPCD 0x107 write failed, not enabled"); return false;
		}
	}
	if (fUma) {
		uint8_t verify = 0;
		const int err = vrrAux(DP_DOWNSPREAD_CTRL, &verify, false);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		FBLOG("vrr: DPCD 0x107 before=%02x requested=%02x readback=%02x err=%d", fMsaBoot, ds, verify, err);
#endif
		if (err || !(verify & DP_MSA_TIMING_PAR_IGNORE_EN)) {
			FBLOG("vrr: DPCD 0x107 readback failed before=%02x requested=%02x readback=%02x err=%d", fMsaBoot, ds, verify, err);
			++fVrrFailures;
			vrrDisableLocked("DPCD readback failed");
			return false;
		}
	}
	if (!inPlace) {
		// intel_vrr_set_transcoder_timings
		const uint32_t vt = fModeVT;
		const uint32_t vsS = vt - fVSS, vsE = vt - fVSE;   // lines from the vsync edges to the end of the frame
		wr(TRANS_VRR_VMIN(t), vt - 1); wr(TRANS_VRR_VMAX(t), vt - 1); wr(TRANS_VRR_FLIPLINE(t), vt - 1);
		wr(TRANS_VRR_CTL(t), VRR_CTL_FLIP_LINE_EN | fVrrGuard);
		wr(TRANS_VRR_VSYNC(t), (vsE & 0x1FFF) << 16 | (vsS & 0x1FFF));
		if (intelxeuma::hasEmpSdp(fUma)) wr(EMP_AS_SDP_TL(t), vsS & 0x1FFF);
	}
	// intel_vrr_enable -> intel_vrr_set_vrr_timings (+ intel_vrr_tg_enable unless in-place)
	uint32_t st = 0;
	if (fUma) {
		// A successful attempt retains the lock through arming below. Never delay under it.
		const bool armed = xepanel::waitScan(traceUs, [&] {
			auto safe = [&] { return xepanel::safeScan(rd(PIPEDSL(t)), fHeight, fVrrVmin, fVrrGuard); };
			if (!safe()) return false;
			IOSimpleLockLock(fFlipLock);
			sampleVrr(Trace::PreEnable);
			if (!safe()) {
				fVrrTrace.valid &= ~(1u << Trace::PreEnable);
				IOSimpleLockUnlock(fFlipLock);
				return false;
			}
			const xepanel::ArmRegs regs = {TRANS_VRR_VMIN(t), TRANS_VRR_VMAX(t), TRANS_VRR_FLIPLINE(t), TRANS_PUSH(t), TRANS_VRR_CTL(t)};
			if (inPlace)
				xepanel::armLiveTg(regs, fVrrVmin, fVrrVmax, TRANS_PUSH_EN, TRANS_PUSH_SEND, [this](uint32_t reg, uint32_t val) { wr(reg, val); });
			else
				xepanel::armPanel(regs, fVrrVmin, fVrrVmax, enable, TRANS_PUSH_EN, TRANS_PUSH_SEND, [this](uint32_t reg, uint32_t val) { wr(reg, val); });
			++fVrrPushes;
			sampleVrr(Trace::PostEnable);
			st = fVrrTrace.samples[Trace::PostEnable].status;
			return true;
		}, [] { IODelay(20); });
		if (!armed) {
			++fVrrFailures;
			vrrDisableLocked("unsafe scanline timeout");
			return false;
		}
	} else {
		wr(TRANS_VRR_VMIN(t), fVrrVmin - 1); wr(TRANS_VRR_VMAX(t), fVrrVmax - 1); wr(TRANS_VRR_FLIPLINE(t), fVrrVmin - 1);
		IOSimpleLockLock(fFlipLock);
		wr(TRANS_PUSH(t), TRANS_PUSH_EN);
		wr(TRANS_VRR_CTL(t), enable);
	}
	fLastVblUs = rd(FRMTMSTMP(t)); fLastCbUs = usNow(); fLfcLeft = 0; fLastFlipUs = 0; fFlipIvUs = 0;
	intelxevbl::reset(fVblClock, fLastCbUs, gVrrTickUs ? gVrrTickUs : fVrrVminUs);
	fVrrFl = fVrrVmin; fVrrVm = fVrrVmax; fVrrFlUs = fVrrVminUs; fVrrVmUs = fVrrVmaxUs;
	fVrrArming = true;
	IOSimpleLockUnlock(fFlipLock);
	int ms = 0;
	if (fUma) {
		while (!(st & VRR_STATUS_VRR_EN_LIVE) && ms < 100) {
			st = rd(TRANS_VRR_STATUS(t));
			if (st & VRR_STATUS_VRR_EN_LIVE) break;
			IOSleep(1);
			++ms;
		}
		if (ms == 100) st = rd(TRANS_VRR_STATUS(t));
		IOSimpleLockLock(fFlipLock);
		sampleVrr(Trace::PostLive);
		fVrrTrace.samples[Trace::PostLive].status = st; // preserve the deciding read
		IOSimpleLockUnlock(fFlipLock);
	} else {
		for (; ms < 100 && !(rd(TRANS_VRR_STATUS(t)) & VRR_STATUS_VRR_EN_LIVE); ms++) IOSleep(1);
		st = rd(TRANS_VRR_STATUS(t));
	}
	if (!xepanel::confirm(st != ~0u && (st & VRR_STATUS_VRR_EN_LIVE), [this] {
		++fVrrFailures;
		vrrDisableLocked("LIVE timeout");
	})) return false;
	IOSimpleLockLock(fFlipLock);
	fVrrOn = true; fVrrArming = false;
	IOSimpleLockUnlock(fFlipLock);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	FBLOG("vrr: ON%s, vmin %u vmax %u flipline %u guardband %u (%u-%u us per frame), DPCD 0x107 0x%02x, status 0x%08x after %d ms",
	      inPlace ? " (in-place live TG)" : "", fVrrVmin, fVrrVmax, fVrrVmin, fVrrGuard, fVrrVminUs, fVrrVmaxUs, ds, st, ms);
#else
	if (fVrrLogs++ < 8)
		FBLOG("vrr: ON%s, vmin %u vmax %u flipline %u guardband %u (%u-%u us per frame), DPCD 0x107 0x%02x, status 0x%08x after %d ms",
		      inPlace ? " (in-place live TG)" : "", fVrrVmin, fVrrVmax, fVrrVmin, fVrrGuard, fVrrVminUs, fVrrVmaxUs, ds, st, ms);
#endif
	evLog(kEvState, 1, fVrrVmin, fVrrVmax);
	setProperty("intelxefb_vrr", kOSBooleanTrue);
	if (fUma) evLog(kEvPush, 0, 0, 0); // already sent with ENABLE
	else push(0);
	rearm(absIn(200), false);
	return true;
}

bool IntelXeFramebuffer::vrrDisableLocked(const char *why)
{
	if (fPipe < 0 || !fRegs || !fFlipLock) return false;
	const int t = fPipe;
	if (!fVrrArming && !fVrrOn && !fRollback.pending) {
		if (fUma && fVrrKeepTg && xepanel::fixedLiveTg(rd(TRANS_VRR_CTL(t)), fVrrCtlBoot,
		        rd(TRANS_VRR_VMIN(t)), rd(TRANS_VRR_VMAX(t)), rd(TRANS_VRR_FLIPLINE(t)), fModeVT)) return true;
		if (!(rd(TRANS_VRR_CTL(t)) & VRR_CTL_VRR_ENABLE)) return true;
	}
	// PSR requires both TG ENABLE and LIVE to clear. Return to the legacy
	// fixed timing generator instead of leaving a fixed-window VRR TG live.
	if (fUma && fPsrOptIn && fVrrKeepTg && fRollback.pending) {
		fVrrKeepTg = false;
		fVrrCtlBoot &= ~VRR_CTL_VRR_ENABLE;
	}
	if (fUma && fVrrKeepTg) {
		IOSimpleLockLock(fFlipLock);
		if (fVrrTrace.has(Trace::PreEnable)) sampleVrr(Trace::Rollback);
		fVrrArming = false;
		fVrrOn = false;
		fLfcLeft = 0;
		const xepanel::ArmRegs regs = {TRANS_VRR_VMIN(t), TRANS_VRR_VMAX(t), TRANS_VRR_FLIPLINE(t), TRANS_PUSH(t), TRANS_VRR_CTL(t)};
		if (rd(TRANS_VRR_CTL(t)) & VRR_CTL_VRR_ENABLE)
			xepanel::disarmLiveTg(regs, fModeVT, TRANS_PUSH_EN, TRANS_PUSH_SEND, [this](uint32_t reg, uint32_t val) { wr(reg, val); });
		IOSimpleLockUnlock(fFlipLock);
		const bool msa = restoreMsa();
		const uint32_t ctl = rd(TRANS_VRR_CTL(t)), status = rd(TRANS_VRR_STATUS(t));
		const bool fixed = xepanel::fixedLiveTg(ctl, fVrrCtlBoot, rd(TRANS_VRR_VMIN(t)),
		        rd(TRANS_VRR_VMAX(t)), rd(TRANS_VRR_FLIPLINE(t)), fModeVT) ||
		    (!(ctl & VRR_CTL_VRR_ENABLE) && !(status & VRR_STATUS_VRR_EN_LIVE));
		if (!(ctl & VRR_CTL_VRR_ENABLE)) fVrrKeepTg = false;
		if (!fRollback.finish(fixed, msa)) {
			++fVrrRollbackFailures;
			removeProperty("intelxefb_vrr");
			FBLOG("vrr: rollback pending (%s, in-place) ctl=0x%x status=0x%x vmax=0x%x MSA restored=%d boot=0x%x",
			      why, ctl, status, rd(TRANS_VRR_VMAX(t)), msa, fRollback.boot);
			return false;
		}
		IOSimpleLockLock(fFlipLock);
		if (fFifo.finishRollback(true, fFaultTracker.tripped)) {
			fFaultTracker.resetFifo();
			wr(DE_PIPE_IIR(t), PIPE_FIFO_UNDERRUN);
			if (fIrqOn) {
				wr(DE_PIPE_IER(t), fFifo.fifoIer(rd(DE_PIPE_IER(t))));
				wr(DE_PIPE_IMR(t), fFifo.fifoImr(rd(DE_PIPE_IMR(t))));
			}
		}
		IOSimpleLockUnlock(fFlipLock);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		FBLOG("vrr: OFF (%s, in-place fixed TG), %u pushes, %u LFC repeats", why, fVrrPushes, fLfcPushes);
#else
		if (fVrrLogs++ < 8)
			FBLOG("vrr: OFF (%s, in-place fixed TG), %u pushes, %u LFC repeats", why, fVrrPushes, fLfcPushes);
#endif
		evLog(kEvState, 0, 0, 0);
		setProperty("intelxefb_vrr", kOSBooleanFalse);
		rearm(absIn(200), false);
		return true;
	}
	if (fUma && !fRollback.pending) {
		const uint32_t ctl = rd(TRANS_VRR_CTL(t));
		if (!fVrrAllowed || !fVrrCapable || fModeVT != fVT || fPclkCur != fPclk ||
		    ctl != (VRR_CTL_VRR_ENABLE | VRR_CTL_FLIP_LINE_EN | fNativeRange.guard) ||
		    rd(TRANS_VRR_STATUS(t)) == ~0u || !xefbmode::inheritedRange(fNativeRange,
		        rd(TRANS_VRR_VMIN(t)), rd(TRANS_VRR_VMAX(t)), rd(TRANS_VRR_FLIPLINE(t)))) return false;
		const uint32_t vsync = rd(TRANS_VRR_VSYNC(t));
		uint8_t ds = 0;
		if (vsync == ~0u || vrrAux(DP_DOWNSPREAD_CTRL, &ds, false) || !fRollback.begin(ds)) return false;
		fVrrGuard = fNativeRange.guard;
		fVrrCtlBoot = ctl & ~VRR_CTL_VRR_ENABLE;
		fVrrVsyncBoot = vsync;
	}
	// intel_vrr_tg_disable
	IOSimpleLockLock(fFlipLock);
	if (fUma && (fVrrTrace.has(Trace::PostOff) || fVrrTrace.has(Trace::PreEnable))) sampleVrr(Trace::Rollback);
	fVrrArming = false;
	fVrrOn = false;
	fLfcLeft = 0;
	wr(TRANS_VRR_CTL(t), VRR_CTL_FLIP_LINE_EN | fVrrGuard);
	IOSimpleLockUnlock(fFlipLock);
	int ms = 0;
	for (; ms < 250 && (rd(TRANS_VRR_STATUS(t)) & VRR_STATUS_VRR_EN_LIVE); ms++) IOSleep(1);
	if (rd(TRANS_VRR_STATUS(t)) & VRR_STATUS_VRR_EN_LIVE) {
		FBLOG("vrr: VRR live status still set after 250 ms (0x%08x)", rd(TRANS_VRR_STATUS(t)));
		if (fUma) { ++fVrrRollbackFailures; removeProperty("intelxefb_vrr"); return false; }
	}
	IOSimpleLockLock(fFlipLock);
	if (fUma && fVrrTrace.has(Trace::PreOff)) sampleVrr(Trace::PostOff);
	wr(TRANS_PUSH(t), rd(TRANS_PUSH(t)) & ~(TRANS_PUSH_EN | TRANS_PUSH_SEND));
	IOSimpleLockUnlock(fFlipLock);
	// intel_vrr_set_fixed_rr_timings, then the transcoder's VRR registers as the firmware left them: the legacy timing
	// generator scans out exactly as before VRR was first switched on
	wr(TRANS_VRR_VMIN(t), fModeVT - 1); wr(TRANS_VRR_VMAX(t), fModeVT - 1); wr(TRANS_VRR_FLIPLINE(t), fModeVT - 1);
	wr(TRANS_VRR_CTL(t), fVrrCtlBoot);
	wr(TRANS_VRR_VSYNC(t), fVrrVsyncBoot);
	if (intelxeuma::hasEmpSdp(fUma)) wr(EMP_AS_SDP_TL(t), fSdpTlBoot);
	const bool msa = restoreMsa();
	if (fUma) {
		const uint32_t ctl = rd(TRANS_VRR_CTL(t)), status = rd(TRANS_VRR_STATUS(t));
		const bool fixed = !(ctl & VRR_CTL_VRR_ENABLE) && !(status & VRR_STATUS_VRR_EN_LIVE);
		if (!fRollback.finish(fixed, msa)) {
			++fVrrRollbackFailures;
			removeProperty("intelxefb_vrr"); // unknown, never advertise confirmed OFF
			FBLOG("vrr: rollback pending (%s) ctl=0x%x status=0x%x MSA restored=%d boot=0x%x", why, ctl, status, msa, fRollback.boot);
			return false;
		}
		// A later modeset or sleep can complete a failed FIFO rollback.
		if (fFlipLock) {
			IOSimpleLockLock(fFlipLock);
			if (fFifo.finishRollback(true, fFaultTracker.tripped)) {
				fFaultTracker.resetFifo();
				wr(DE_PIPE_IIR(t), PIPE_FIFO_UNDERRUN);
				if (fIrqOn) {
					wr(DE_PIPE_IER(t), fFifo.fifoIer(rd(DE_PIPE_IER(t))));
					wr(DE_PIPE_IMR(t), fFifo.fifoImr(rd(DE_PIPE_IMR(t))));
				}
			}
			IOSimpleLockUnlock(fFlipLock);
		}
	}
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	FBLOG("vrr: OFF (%s), live cleared after %d ms, %u pushes, %u LFC repeats", why, ms, fVrrPushes, fLfcPushes);
#else
	if (fVrrLogs++ < 8)
		FBLOG("vrr: OFF (%s), live cleared after %d ms, %u pushes, %u LFC repeats", why, ms, fVrrPushes, fLfcPushes);
#endif
	evLog(kEvState, 0, 0, 0);
	setProperty("intelxefb_vrr", kOSBooleanFalse);
	rearm(absIn(200), false);
	return true;
}

int IntelXeFramebuffer::vrrSet(int on)
{
	if (!fRegs || fPipe < 0) return ENODEV;
	if (on == 1 && !fVrrAllowed) return EPERM;
	if (on == 1 && !fVrrCapable) return ENOTSUP;
	dispLock();
	if (fUma && (fSysSuspended || fRestorePending || fStopping)) { dispUnlock(); return EBUSY; }
	const int oldForce = fVrrForce;
	fVrrForce = on;
	const bool ok = applyVrrLocked("sysctl");
	if (!ok) fVrrForce = oldForce;
	dispUnlock();
	return ok ? 0 : EIO;
}

// LFC (low framerate compensation, AMD's below-the-range): content slower than the panel's lowest rate meets a forced
// vmax refresh, and a frame flipped within a minimum frame length after it waits for that (up to 5.6 ms of judder).
// From a smoothed flip interval (WindowServer's presents of such content still jitter by its own refresh grid, so the
// tolerance is 25 %), the timer pushes repeats so that the last one has passed its minimum length before the earliest
// expected next flip, with no gap longer than vmax: the panel runs at a multiple of the content rate inside its range.
void IntelXeFramebuffer::lfcOnFlip(uint32_t now)
{
	if (!fVrrOn) return;   // v10l: LFC only with Adaptive-Sync on (a fixed mode has neither pushes nor repeats)
	const uint32_t iv = fLastFlipUs ? now - fLastFlipUs : 0;
	fLastFlipUs = now;
	if (!iv || iv > 200000) { fFlipIvUs = 0; fLfcActive = false; fLfcEnter = 0; }   // a pause: start over
	else fFlipIvUs = fFlipIvUs ? (fFlipIvUs * 3 + iv) / 4 : iv;    // EMA of the content's frame interval
	uint32_t left = 0, step = 0;
	const uint32_t est = fFlipIvUs;
	// Hysteresis (amdgpu's below-the-range entry/exit margins): engage after three intervals in a row longer than vmax
	// with the average 5 % past it; leave when the average drops 5 % below vmax or one interval is clearly in range.
	if (!fLfcActive) {
		fLfcEnter = (iv > fVrrVmaxUs && est > fVrrVmaxUs * 105 / 100) ? fLfcEnter + 1 : 0;
		if (fLfcEnter >= 3) fLfcActive = true;
	} else if (est < fVrrVmaxUs * 95 / 100 || iv < fVrrVmaxUs * 80 / 100) { fLfcActive = false; fLfcEnter = 0; }
	if (gVrrLfc && !gVrrPaceLo && fLfcActive && !fVrrWin && est > fVrrVmaxUs && est <= 4 * fVrrVmaxUs && iv * 10 > fVrrVmaxUs * 9) {
		const uint32_t lastRep = est * 3 / 4 - fVrrVminUs - 300;   // ends its minimum frame before est - 25 %
		const uint32_t gap = fVrrVmaxUs * 95 / 100;
		const uint32_t n = (lastRep + gap - 1) / gap;              // repeats, no gap above vmax
		if (n && lastRep / n >= fVrrVminUs + 200) { left = n; step = lastRep / n; }
	}
	IOSimpleLockLock(fFlipLock);   // the timer counts the repeats down under the same lock
	fLfcStepUs = step; fLfcLeft = left; fLfcNextUs = now + step;
	IOSimpleLockUnlock(fFlipLock);
}

// The VBL timer under VRR. Frames end when a push meets a decision line or at vmax, so the timer sleeps until the
// earliest point the next start of vblank can come (FRMTMSTMP + vmin with a push pending, + vmax without), polls briefly
// past it, and is brought forward by every flip (scanout). The VBL clients (IOFramebuffer, the accelerator's display
// pipe that paces WindowServer) are called per debug.intelxefb_vrr_vbl (IntelXeFBVrrVbl.h): 0 on every frame the panel
// shows, 1 at a fixed tick, 2 on every frame plus a tick whenever no frame came for a tick, 3 (vrrpace) at every frame
// start with the tick re-anchored there. Neither client takes a time stamp from here: each stamps the time of the call.
void IntelXeFramebuffer::vblFireVrr()
{
	const int p = fPipe;
	uint32_t now = usNow();
	const uint32_t frame = rd(FRMCOUNT(p));
	const bool hw = frame != fLastFrame;
	fVblRuns++;
	irqWatch(hw);
	const int stampMode = gVrrStamp, stampLateKnob = gVrrStampLate;
	const bool stamping = fVrrModeWants && fStampFn;
	const uint32_t flips0 = fFlips;   // a flip completed in this run latched at this frame start (debug.intelxefb_vrr_stamp 2)
	if (hw) {
		const uint32_t stamp = rd(FRMTMSTMP(p));
		evLog(kEvFrame, (uint16_t)(frame - fLastFrame), frame, rd(TRANS_VRR_VTOTAL_PREV(p)), stamp);
		if (fUma && !fBlanked && !fSysSuspended) { notePeriod(stamp); traceFrame(xft::Scan, frame, stamp); }
		fLastFrame = frame; fLastVblUs = stamp; fVrrFrames++;
		fVblStats.frames.add(now);
		vrrPace(stamp);
		if (stamping && intelxevbl::stampEarly(stampMode, stampLateKnob, true)) vrrStamp(stamp);
	}
	if (gVrrLogOn >= 2) evLog(8, hw, rd(PLANE_SURFLIVE(p)), rd(TRANS_PUSH(p)), now);
	if (gFlipFirst) flipCheck();   // presentcost: the flip's completion before the VBL clients (debug.intelxefb_flip_first)
	if (fStopping) return;
	// vrrpace: the VBL clock (IntelXeFBVrrVbl.h); modes 0-2 exactly as before, 3 re-anchors the tick at frame starts
	const uint32_t tick = gVrrTickUs ? gVrrTickUs : fVrrVminUs;
	bool fromHw = false;
	const bool cb = intelxevbl::decide(gVrrVbl, fVblClock, now, hw, fLastVblUs, tick, &fromHw);
	fLastCbUs = fVblClock.lastCbUs;
	if (hw && !(cb && fromHw)) fVblStats.frameSkipped++;
	if (cb) {
		intelxevbl::called(fVblClock, fVblStats, now, fLastVblUs, tick, fromHw);
		evLog(kEvVbl, hw ? 1 : 2, 0, 0, now);
		vblCallClients(fromHw);
	}
	if (fStopping) return;
	if (hpdPolling() && ++fHpdFrames >= 256) { fHpdFrames = 0; pollHpd(); }
	flipCheck();
	if (fStopping) return;
	// debug.intelxefb_vrr_stamp 2 / _stamp_late 1: the frame's time stamp after the flip that latched at it was completed
	if (hw && stamping) {
		if (intelxevbl::stampAfter(stampMode, stampLateKnob, true, fFlips != flips0)) { if (fStampFn) { vrrStamp(fLastVblUs); fStampsLate++; } }
		else if (!intelxevbl::stampEarly(stampMode, stampLateKnob, true)) fStampsSkipped++;
	}
	now = usNow();
	bool repeat = false;
	uint32_t left = 0;
	IOSimpleLockLock(fFlipLock);
	if (fLfcLeft && (int32_t)(now - fLfcNextUs) >= 0) {
		repeat = !fPend.on && !(rd(TRANS_PUSH(p)) & TRANS_PUSH_SEND);
		left = fLfcLeft--; fLfcNextUs += fLfcStepUs;
	}
	IOSimpleLockUnlock(fFlipLock);
	if (repeat) { push(7); fLfcPushes++; evLog(kEvLfc, (uint16_t)left, fFlipIvUs, fLfcStepUs, now); }
	IOSimpleLockLock(fFlipLock);
	if (fVrrOn && !fStopping && fVblTimer) {
		now = usNow();
		const bool pushed = rd(TRANS_PUSH(p)) & TRANS_PUSH_SEND;
		const uint32_t since = now - rd(FRMTMSTMP(p)), len = pushed ? fVrrFlUs : fVrrVmUs;
		uint32_t in = since < len ? len - since + 60 : (pushed ? 100 : 250);   // past it: the frame is due, poll
		if (fIrqOn) in = (since < len ? len - since : 0) + 1500;   // the vblank interrupt wakes us; this is the fallback
		uint32_t tickAt = 0;
		if (intelxevbl::nextTick(gVrrVbl, fVblClock, tick, &tickAt)) { int32_t tin = (int32_t)(tickAt - now); uint32_t u = tin > 50 ? (uint32_t)tin : 50; if (u < in) in = u; }
		if (fLfcLeft) { int32_t tin = (int32_t)(fLfcNextUs - now); uint32_t u = tin > 20 ? (uint32_t)tin : 20; if (u < in) in = u; }
		// a flip in flight whose push has been taken: it latched at that start of vblank, look again shortly
		if (fPend.on && !fIrqOn) { const uint32_t cap = (!pushed && since < 2000) ? 100 : 1000; if (in > cap) in = cap; }
		rearmLocked(absIn(early(in)));
		IOSimpleLockUnlock(fFlipLock);
		return;
	}
	IOSimpleLockUnlock(fFlipLock);
	rearm(absIn(1000), true);   // VRR went off meanwhile: the fixed-refresh timer takes over
}

// On IntelXe.kext's work loop thread under its display lock: acknowledge as gen11_display_irq_handler does (master off,
// pipe/SDE/misc/port/HPD IIRs, master on), then wake the VBL thread call. Nothing here blocks.
void IntelXeFramebuffer::irqHandle(uint32_t master)
{
	if (!fRegs || fPipe < 0) return;
	fIrqCalls++;
	const uint32_t ctl = rd(GEN11_DISPLAY_INT_CTL);
	if (!(ctl & ~DISPLAY_IRQ_ENABLE)) return;
	wr(GEN11_DISPLAY_INT_CTL, 0);
	bool kick = false;
	uint64_t vblAt = 0;
	for (int p = 0; p < 4; p++) {
		if (!(ctl & (1u << (16 + p)))) continue;
		const bool locked = fUma && p == fPipe && fFlipLock;
		if (locked) IOSimpleLockLock(fFlipLock);
		const uint32_t iir = rd(DE_PIPE_IIR(p));
		if (!iir || (locked && iir == ~0u)) {
			if (locked) IOSimpleLockUnlock(fFlipLock);
			continue;
		}
		if (fUma && p == fPipe && (iir & (intelxeuma::faults | PIPE_VBLANK))) {
			const uint32_t frame = rd(FRMTMSTMP(p));
			if (locked && (iir & intelxeuma::fifo) && (fVrrArming || fVrrOn)) sampleVrr(Trace::FirstIrq, iir);
			if (captureFault(iir, frame) || (iir & intelxeuma::faults)) kick = true;
		}
		const uint32_t ack = fUma && p == fPipe ? iir & ~intelxeuma::faults : iir;
		if (ack) wr(DE_PIPE_IIR(p), ack);
		if (locked) IOSimpleLockUnlock(fFlipLock);
		if (iir & PIPE_VBLANK) fIrqVblPipe[p]++;
		if (p != fPipe) continue;
		if (iir & PIPE_VBLANK) { if (fUma) vblAt = mach_absolute_time(); fIrqVbl++; kick = true; }
		if (iir & PIPE_FIFO_UNDERRUN) fIrqUnderruns++;
	}
	if (ctl & DE_PCH_IRQ) {
		// gen8_read_and_ack_pch_irqs, then icp_irq_handler: SDEIIR acked first; the pins' long/short status latched in
		// SHOTPLUG_CTL_TC/_DDI is read and written back (intel_de_rmw(.., 0, 0)), which clears it
		const uint32_t sde = rd(SDEIIR);
		if (sde) {
			wr(SDEIIR, sde);
			const uint32_t tcTrig = sde & SDE_TC_HOTPLUG_MASK, ddiTrig = sde & SDE_DDI_HOTPLUG_MASK;
			uint32_t longs = 0;
			if (tcTrig) {
				const uint32_t v = rd(SHOTPLUG_CTL_TC);
				wr(SHOTPLUG_CTL_TC, v);
				for (int i = 0; i < 4; i++) if ((tcTrig & (1u << (24 + i))) && (v >> (4 * i)) & HPD_LONG) longs |= 1u << (24 + i);
			}
			if (ddiTrig) {
				const uint32_t v = rd(SHOTPLUG_CTL_DDI);
				wr(SHOTPLUG_CTL_DDI, v);
				for (int i = 0; i < 2; i++) if ((ddiTrig & (1u << (16 + i))) && (v >> (4 * i)) & HPD_LONG) longs |= 1u << (16 + i);
			}
			if (!fUma && (tcTrig | ddiTrig)) { fIrqHpd++; hpdIrq(tcTrig | ddiTrig, longs); }
		}
	}
	if (ctl & DE_MISC_IRQ) { const uint32_t v = rd(DE_MISC_IIR); if (v) wr(DE_MISC_IIR, v); }
	if (ctl & DE_PORT_IRQ) { const uint32_t v = rd(DE_PORT_IIR); if (v) wr(DE_PORT_IIR, v); }
	if (ctl & DE_HPD_IRQ)  { const uint32_t v = rd(DE_HPD_IIR);  if (v) wr(DE_HPD_IIR, v); }
	if (!fUma || !fLife.shutdown.get()) wr(GEN11_DISPLAY_INT_CTL, DISPLAY_IRQ_ENABLE);
	if (kick && fIrqOn && fVblTimer && !fStopping) {
		if (fUma) {
			IOSimpleLockLock(fFlipLock);
			if (fIrqOn && !fStopping && fVblWake.kick(vblAt)) {
				thread_call_enter(fVblTimer);
			}
			IOSimpleLockUnlock(fFlipLock);
		} else { fIrqKicks++; thread_call_enter(fVblTimer); }
	}
}

// ---- hotplug, interrupt driven (v10f) ---------------------------------------------------------------------------------
// intel_hpd_irq_handler on IntelXe's interrupt thread (under its gDispLock, nothing may block): per pin, storm detection
// (intel_hpd_irq_storm_detect: long +10, threshold 50 per second; a stormy pin is masked in SDEIMR and polled until
// hpdReenable, intel_hpd_irq_storm_switch_to_polling / _reenable_work), then the pulses go to hpdWork (dig_port_work).
void IntelXeFramebuffer::hpdIrq(uint32_t pins, uint32_t longs)
{
	const uint64_t now = mach_absolute_time();
	uint64_t period; nanoseconds_to_absolutetime((uint64_t)kHpdStormPeriodMs * 1000000ull, &period);
	uint32_t storm = 0;
	for (int b = 16; b < 28; b++) {
		const uint32_t bit = 1u << b;
		if (!(pins & bit) || !(longs & bit)) continue;   // short pulses are not counted (DP MST capable, as Linux)
		if (now - fHpdStormT0[b] > period) { fHpdStormT0[b] = now; fHpdStormCount[b] = 0; }
		fHpdStormCount[b] += 10;
		if (fHpdStormCount[b] > kHpdStormThreshold) storm |= bit;
	}
	if (storm) {
		if (fHpdImrLock) IOSimpleLockLock(fHpdImrLock);
		fHpdStormMask |= storm;
		wr(SDEIMR, rd(SDEIMR) | storm);
		if (fHpdImrLock) IOSimpleLockUnlock(fHpdImrLock);
		fHpdStorms++;
		if (fHpdReenableCall) {
			uint64_t d; clock_interval_to_deadline(kHpdStormReenableMs, kMillisecondScale, &d);
			thread_call_enter_delayed(fHpdReenableCall, d);
		}
	}
	pins &= ~storm;
	if (!pins) return;
	OSBitOrAtomic(pins & longs, &fHpdLong);
	OSBitOrAtomic(pins & ~longs, &fHpdShort);
	if (fHpdCall && !fStopping) thread_call_enter(fHpdCall);
}

void IntelXeFramebuffer::hpdReenable()
{
	if (fStopping) return;
	uint32_t was = 0;
	if (fHpdImrLock) IOSimpleLockLock(fHpdImrLock);
	was = fHpdStormMask;
	fHpdStormMask = 0;
	if (fIrqOn) wr(SDEIMR, rd(SDEIMR) & ~(was & rd(SDEIER)));
	if (fHpdImrLock) IOSimpleLockUnlock(fHpdImrLock);
	for (int b = 0; b < 32; b++) fHpdStormCount[b] = 0;
	FBLOG("hotplug: storm pins 0x%08x back on their interrupt", was);
}

// drm_dp_channel_eq_ok on the sink's link status (DPCD 0x202-0x204) for the lanes in use (LANE_COUNT_SET 0x101).
// Caller holds fDispLock (the AUX channel is shared with IntelXeLink and VRR). *checked = false if the AUX did not answer.
bool IntelXeFramebuffer::hpdLinkOk(bool *checked)
{
	uint8_t lanes = 0, st[3] = {};
	*checked = dpcd(0x101, &lanes, 1, false) == 0 && dpcd(0x202, st, 3, false) == 0;
	if (!*checked) return false;
	const int n = lanes & 0x0F;
	if (n < 1 || n > 4) { *checked = false; return false; }
	if (!(st[2] & 0x01)) return false;   // DP_INTERLANE_ALIGN_DONE
	for (int l = 0; l < n; l++) if (((st[l >> 1] >> ((l & 1) * 4)) & 0x7) != 0x7) return false;   // CR, EQ, symbol lock
	return true;
}

// intel_dp_retrain_link at the current mode (IntelXeLink, as debug.intelxefb_link=1), a full modeset if that fails (=2)
int IntelXeFramebuffer::hpdRetrain(const char *why)
{
	if (fStopping || hpdOutputDown()) { FBLOG("hotplug: %s: output down meanwhile, no retrain", why); return 0; }
	int r = linkAction(IntelXeLink::kRetrain);
	if (r && !fStopping) r = linkAction(IntelXeLink::kModeset);
	if (!r && !fStopping) reloadGamma();
	if (r) { fHpdRetrainFails++; fHpdFailStreak++; } else { fHpdRetrains++; fHpdFailStreak = 0; }
	FBLOG("hotplug: %s: link %s (%d)%s", why, r ? "NOT restored" : "retrained", r,
	      fHpdFailStreak >= 3 ? " -- 3 failures in a row: short pulses no longer retrain until a long pulse" : "");
	return r;
}

// intel_dp_short_pulse (SST): the sink's IRQ_HPD. SINK_COUNT and DEVICE_SERVICE_IRQ_VECTOR (0x200-0x201), with DPCD 1.2+
// LINK_SERVICE_IRQ_VECTOR_ESI0 (0x2005); the masked vectors are written back to ack them; a changed sink count or
// RX_CAP_CHANGED wants a full detect (handled as a long pulse); the link status is always checked (Linux forces
// LINK_STATUS_CHANGED) and the link retrained if channel EQ is lost. Automated test / CP_IRQ / sink-specific: logged.
void IntelXeFramebuffer::hpdShortPulse()
{
	uint8_t esi[4] = {}, rev = 0, dsp = 0;
	bool full = false, checked = false, ok = true, readOk;
	dispLock();
	readOk = dpcd(0x000, &rev, 1, false) == 0 && dpcd(0x005, &dsp, 1, false) == 0 && dpcd(0x200, esi, 2, false) == 0;
	if (readOk && rev >= 0x12) readOk = dpcd(0x2005, &esi[3], 1, false) == 0;
	if (readOk) {
		esi[1] &= (1u << 1) | (1u << 2) | (1u << 6);                         // AUTOMATED_TEST, CP_IRQ, SINK_SPECIFIC
		esi[3] &= (1u << 0) | (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5);   // RX_CAP, LINK_STATUS, HDMI_LINK, OFF_ENTRY, TUNNELING
		if (esi[1]) (void)dpcd(0x201, &esi[1], 1, true);
		if (esi[3] && rev >= 0x12) (void)dpcd(0x2005, &esi[3], 1, true);
		if (esi[1] || esi[3]) fHpdEsi++;
		if (dsp & 1) {   // a branch device: its sink count is part of the detection (intel_dp_has_sink_count)
			const uint8_t sc = (uint8_t)(((esi[0] & 0x80) >> 1) | (esi[0] & 0x3F));
			if (fSinkCount != 0xFF && sc != fSinkCount) full = true;
			fSinkCount = sc;
		}
		if (esi[3] & 1) full = true;
		ok = hpdLinkOk(&checked);
	}
	dispUnlock();
	snprintf(fHpdLast, sizeof fHpdLast, "short: esi %02x %02x .. %02x, link %s%s", esi[0], esi[1], esi[3],
	         !readOk ? "AUX did not answer" : !checked ? "status unreadable" : ok ? "ok" : "LOST", full ? ", full detect" : "");
	FBLOG("hotplug: panel short pulse: %s", fHpdLast);
	// intel_dp_short_pulse returning false (RX_CAP_CHANGED, a new sink count) sends the port to the full detection
	// (intel_dp_hpd_pulse -> IRQ_NONE -> i915_hotplug_work_func): link state and EDID, with its retries (edidhpd)
	if (readOk && full) { hpdDetect("short pulse wants a full detect", false); return; }
	// a sink whose link cannot be trained keeps sending IRQ_HPD: after 3 failed retrains only a long pulse retries
	if (readOk && checked && !ok && fHpdFailStreak < 3)
		(void)hpdRetrain("short pulse, link lost");
}

// i915_digport_work_func + intel_dp_hpd_pulse for the panel's port; other ports are reported only (lighting another
// connector needs a modeset this driver does not do). Long pulse with the port live: the sink re-plugged or power
// cycled; after 500 ms for its AUX the full detection runs (hpdDetect, intel_dp_detect: the sink's DPCD, the link
// checked and retrained if needed, the EDID read again and the mode list rebuilt if it changed), then its retries.
// Long pulse with the port down: unplugged, logged; its return is the next long pulse.
void IntelXeFramebuffer::hpdWork()
{
	if (fStopping) return;
	const uint32_t longs = __atomic_exchange_n(&fHpdLong, 0u, __ATOMIC_ACQ_REL);
	const uint32_t shorts = __atomic_exchange_n(&fHpdShort, 0u, __ATOMIC_ACQ_REL) & ~longs;   // a long pulse covers it
	if (!(longs | shorts)) return;
	fHpdLongs += (uint32_t)__builtin_popcount(longs); fHpdShorts += (uint32_t)__builtin_popcount(shorts);
	const uint32_t live = rd(SDEISR) & kHpdPins;
	FBLOG("hotplug: long 0x%08x short 0x%08x, live 0x%08x (panel pin 0x%08x)", longs, shorts, live, fHpdPin);
	if (live != fHpd) { fHpd = live; setProperty("IntelXeFBHotplugLive", live, 32); }
	if (fPipeBAllowed && fPipeBCall && ((longs | shorts) & kHpdPins & ~fHpdPin)) thread_call_enter(fPipeBCall);   // another connector
	if (!fHpdPin || !((longs | shorts) & fHpdPin)) return;
	// resume and the DPMS wake do a full modeset anyway; without an AUX channel only a long pulse is handled (the late
	// AUX discovery: a monitor that was off at start)
	if (hpdOutputDown() || (!fAux && !(longs & fHpdPin))) {
		snprintf(fHpdLast, sizeof fHpdLast, "%s: not handled (%s)", (longs & fHpdPin) ? "long" : "short",
		         fSysSuspended ? "system sleep" : !fAux ? "no AUX" : "output powered down");
		FBLOG("hotplug: panel %s", fHpdLast);
		return;
	}
	if (shorts & fHpdPin) { hpdShortPulse(); return; }
	if (!(live & fHpdPin)) {
		snprintf(fHpdLast, sizeof fHpdLast, "long: panel port down (unplugged or powered off)");
		FBLOG("hotplug: %s", fHpdLast);
		return;
	}
	fHpdFailStreak = 0;   // a new detection may retrain again
	IOSleep(500);   // the sink's AUX after its hotplug pulse (also the EDID's settle time: a sink just awake answers late)
	if (fStopping) return;
	hpdDetect("long pulse", true);
}

// ---- edidhpd: the full detection of the panel's port ----------------------------------------------------------------
// Late AUX: no AUX channel answered at start (the monitor was off: "edid: no reply on any AUX channel", the fixed mode
// table). The port's own channel (the one probeEdid tries first, from the pipe's DDI select) is asked for its DPCD
// receiver caps, as probeEdid asks it for the EDID: with the AUX power request on for the transfer and put back after.
// Once DPCD_REV answers, the channel is the panel's (fAux): the detection then reads the sink, wakes it (D0), checks
// the link and retrains only if that check says so (the firmware trained it before the driver started), and the EDID
// read that follows replaces the fixed table (a change from no EDID). Caller holds fEdidLock, not fDispLock.
bool IntelXeFramebuffer::auxLateLocked(const char *why)
{
	if (fAux) return true;
	if (fAuxPort < 0 || fAuxPort >= 6 || !fRegs || fStopping || fEdidStopping) return false;
	const uint32_t ctl = kAuxCtl[fAuxPort];
	uint8_t caps[3] = {};
	dispLock();
	const uint32_t before = rd(ctl);
	if (!(before & AUX_POWER_REQUEST)) { wr(ctl, before | AUX_POWER_REQUEST); IODelay(1200); }   // 600 us + margin
	const bool ok = dpcdAt(ctl, 0x000, caps, 3, false) == 0 && caps[0] != 0;
	if (!(before & AUX_POWER_REQUEST)) wr(ctl, rd(ctl) & ~AUX_POWER_REQUEST);
	if (ok) fAux = ctl;
	dispUnlock();
	fAuxLateTries++;
	if (!ok) { FBLOG("hotplug: %s: AUX %s does not answer yet (try %u)", why, kAuxName[fAuxPort], fAuxLateTries); return false; }
	setProperty("IntelXeFBEdidAux", kAuxName[fAuxPort]);
	FBLOG("hotplug: %s: AUX %s answers now (DPCD rev %02x, max link rate %02x, lanes %02x): the panel's channel, found late",
	      why, kAuxName[fAuxPort], caps[0], caps[1], caps[2]);
	return true;
}

// Black-panel diagnostic: what intel_dp_detect reads of the sink, logged at every detection: DPCD_REV (0x000),
// DOWN_STREAM_PORT_PRESENT (0x005), LINK_BW_SET / LANE_COUNT_SET (0x100-0x101: 0 once the sink lost its link
// configuration, e.g. in its own power cycle), SINK_COUNT (0x200), lane/align/sink status (0x202-0x205), SET_POWER (0x600).
// Caller holds fDispLock (the AUX channel).
void IntelXeFramebuffer::sinkDiagLocked(SinkDiag *d)
{
	*d = {};
	uint8_t ls[2] = {};
	d->ok = dpcd(0x000, &d->rev, 1, false) == 0 && dpcd(0x005, &d->dsp, 1, false) == 0 && dpcd(0x100, ls, 2, false) == 0 &&
	        dpcd(0x200, &d->sinkCount, 1, false) == 0 && dpcd(0x202, d->st, 4, false) == 0 && dpcd(0x600, &d->power, 1, false) == 0;
	d->bw = ls[0]; d->lanes = ls[1];
}

// Caller holds fEdidLock. Why a detection cannot run now (nullptr: it can).
const char *IntelXeFramebuffer::detectSkip() const
{
	if (fEdidStopping || fStopping) return "stopping";
	if (hpdOutputDown()) return fSysSuspended ? "system sleep" : "output powered down";
	if (!fHpdPin) return "no hotplug pin";
	if (!fAux) return "no AUX channel answered (the sink is off or not awake yet)";
	if (!(rd(SDEISR) & fHpdPin)) return "panel port not live";
	return nullptr;
}

// Linux 7.4 intel_dp.c intel_dp_detect for the panel's (external DP) port, minus what this driver has not (MST, PSR,
// DSC, tunnels): the sink's DPCD (intel_dp_detect_dpcd), the link state (intel_dp_check_link_state: a retrain when
// channel EQ is lost), the EDID (intel_dp_set_edid). Caller holds fEdidLock; longPulse: the first detection after a
// long pulse (a new sink count, the retrain fail streak ignored).
void IntelXeFramebuffer::detectLocked(const char *why, bool longPulse)
{
	bool checked = false, ok;
	SinkDiag sd;
	dispLock();
	if (longPulse) fSinkCount = 0xFF;   // a new detection
	sinkDiagLocked(&sd);
	ok = hpdLinkOk(&checked);
	// ---- black panel after the monitor's own standby (a separate change from the EDID re-detection) ----
	// Linux retrains with a full modeset (intel_dp_link_training.c intel_dp_retrain_link ->
	// intel_modeset_commit_pipes_for_atomic_state), whose DDI enable puts the sink in D0 before training
	// (intel_ddi.c -> intel_dp.c intel_dp_set_power(DP_SET_POWER_D0): 3 tries 1 ms apart). IntelXeLink's retrain keeps
	// the PLL and skips the D0 write. A sink that answers but is not in D0 is put in D0 here and the link retrained.
	bool d0 = false;
	if (sd.ok && sd.rev >= 0x11 && (sd.power & 0x7) != 0x1) {
		uint8_t on = 0x1, back = 0xFF;
		int r = -1;
		for (int i = 0; i < 3 && r; i++) { r = dpcd(0x600, &on, 1, true); if (r) IOSleep(1); }
		(void)dpcd(0x600, &back, 1, false);
		fEdidD0Writes++;
		d0 = true;
		FBLOG("hotplug: %s: sink power state 0x%02x is not D0: D0 written (%s, reads back 0x%02x), link retrained next", why, sd.power,
		      r ? "write failed" : "ok", back);
	}
	dispUnlock();
	snprintf(fSinkLast, sizeof fSinkLast, "%s: %s rev %02x dsp %02x bw/lanes %02x/%02x sink count %02x status %02x %02x %02x %02x "
	         "power %02x%s", why, sd.ok ? "DPCD" : "DPCD not (fully) read:", sd.rev, sd.dsp, sd.bw, sd.lanes, sd.sinkCount, sd.st[0],
	         sd.st[1], sd.st[2], sd.st[3], sd.power, d0 ? " -> D0" : "");
	FBLOG("hotplug: sink %s", fSinkLast);
	snprintf(fHpdLast, sizeof fHpdLast, "%s: panel port live, link %s%s", why, !checked ? "status unreadable" : ok ? "ok" : "LOST",
	         d0 ? ", sink put in D0" : "");
	FBLOG("hotplug: %s", fHpdLast);
	// a retry after 3 failed retrains in a row leaves the link alone (link.retrain_disabled) until the next long pulse
	if ((!checked || !ok || d0) && (longPulse || fHpdFailStreak < 3)) (void)hpdRetrain(why);
	// intel_dp_set_edid: the EDID again; a stable change rebuilds the mode list and tells IOGraphics
	(void)edidRecheckLocked(why);
}

void IntelXeFramebuffer::hpdDetect(const char *why, bool longPulse)
{
	if (!fEdidLock || fEdidStopping || fStopping) return;
	IOLockLock(fEdidLock);
	(void)auxLateLocked(why);
	if (const char *skip = detectSkip()) {
		FBLOG("hotplug: %s: no detection (%s)", why, skip);
		const bool waitAux = !fAux && !fEdidStopping && !fStopping && !hpdOutputDown() && fHpdPin && (rd(SDEISR) & fHpdPin);
		IOLockUnlock(fEdidLock);
		if (waitAux) edidRetriesArm(why);   // the sink may answer on its AUX a moment later
		return;
	}
	detectLocked(why, longPulse);
	IOLockUnlock(fEdidLock);
	edidRetriesArm(why);
}

// intel_ddi_hotplug's retries (intel_hotplug.c HPD_RETRY_DELAY, 1 s): a TC port 5 times, a combo port once. Linux
// retries only while nothing changed; these run their count whatever the result, since a sink waking from standby may
// serve a partial EDID first (the G5: no DisplayID block) and the complete one a moment later. A new pulse starts over.
void IntelXeFramebuffer::edidRetriesArm(const char *why)
{
	if (!fEdidRetryCall || fEdidStopping || fStopping) return;
	const int n = intelxehpd::retriesFor(fHpdPin);
	if (n <= 0) return;
	fEdidRetriesLeft = n; fEdidRetryNo = 0;
	uint64_t d; clock_interval_to_deadline(1000, kMillisecondScale, &d);
	thread_call_enter_delayed(fEdidRetryCall, d);
	FBLOG("hotplug: %s: %d more detections, 1 s apart (intel_ddi_hotplug's retries)", why, n);
}

void IntelXeFramebuffer::edidRetry()
{
	if (!fEdidLock || fEdidStopping || fStopping || fEdidRetriesLeft <= 0) return;
	const int left = (int)OSDecrementAtomic(&fEdidRetriesLeft) - 1;
	const int no = (int)OSIncrementAtomic(&fEdidRetryNo) + 1;
	char why[24]; snprintf(why, sizeof why, "retry %d", no);
	IOLockLock(fEdidLock);
	(void)auxLateLocked(why);
	if (const char *skip = detectSkip()) {
		const bool waitAux = !fAux && !fEdidStopping && !fStopping && !hpdOutputDown() && fHpdPin && (rd(SDEISR) & fHpdPin);
		FBLOG("hotplug: %s: no detection (%s)%s", why, skip, waitAux ? "" : ", no more retries");
		if (!waitAux) { fEdidRetriesLeft = 0; IOLockUnlock(fEdidLock); return; }
	} else detectLocked(why, false);
	IOLockUnlock(fEdidLock);
	if (left > 0 && fEdidRetriesLeft > 0 && !fEdidStopping && !fStopping) {
		uint64_t d; clock_interval_to_deadline(1000, kMillisecondScale, &d);
		thread_call_enter_delayed(fEdidRetryCall, d);
	} else FBLOG("hotplug: detection retries done (%s)", why);
}

// intel_dp_set_edid for the panel: two complete reads 100 ms apart (after the caller's settle time), compared with each
// other and with the EDID in use (intelxehpd::verdict). Changed: parsed, then applied inside IOGraphics' gates
// (edidApplyGated: no mode set, mode-list query or EDID read by IODisplay runs meanwhile), then the connect interrupt
// (IOFramebuffer::connectChangeInterrupt: IOGraphics processes a connection change, IODisplay is created again and reads
// the EDID through getDDCBlock, WindowServer reads the mode list again and sets a mode). Anything else keeps the old
// list. Caller holds fEdidLock.
int IntelXeFramebuffer::edidRecheckLocked(const char *why)
{
	if (!fAux || fEdidStopping || fStopping) return -1;
	fEdidChecks++;
	uint32_t l1 = 0, l2 = 0;
	bool c1 = false, c2 = false;
	dispLock(); bool r1 = readEdidInto(fAux, fEdidRd1, &l1, &c1); dispUnlock();
	IOSleep(100);
	if (fEdidStopping || fStopping) return -1;
	dispLock(); bool r2 = readEdidInto(fAux, fEdidRd2, &l2, &c2); dispUnlock();
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	const bool drop = gEdidDropDisplayId != 0;
	if (drop) {   // test knob: the standby EDID, as if the sink served no DisplayID block
		uint8_t *tmp = (uint8_t *)IOMalloc(kEdidMax);
		if (tmp) {
			if (r1) { l1 = intelxehpd::edidStripDisplayId(fEdidRd1, l1, tmp, kEdidMax); bcopy(tmp, fEdidRd1, l1); r1 = l1 != 0; }
			if (r2) { l2 = intelxehpd::edidStripDisplayId(fEdidRd2, l2, tmp, kEdidMax); bcopy(tmp, fEdidRd2, l2); r2 = l2 != 0; }
			IOFree(tmp, kEdidMax);
		} else r1 = r2 = false;
	}
#else
	const bool drop = false;
#endif
	const intelxehpd::Verdict v = intelxehpd::verdict(r1 && c1, r2 && c2, intelxehpd::edidSame(fEdidRd1, l1, fEdidRd2, l2),
	                                                  intelxehpd::edidSame(fEdidRd1, l1, fEdid, fEdidLen));
	if (v == intelxehpd::kReadFailed) fEdidFails++;
	if (v == intelxehpd::kUnstable) fEdidUnstable++;
	snprintf(fEdidLast, sizeof fEdidLast, "%s: %s (reads %u%s / %u%s bytes, in use %u%s%s)", why, intelxehpd::verdictName(v), l1,
	         r1 ? (c1 ? "" : " partial") : " failed", l2, r2 ? (c2 ? "" : " partial") : " failed", fEdidLen,
	         intelxehpd::hasDisplayIdBlock(fEdid, fEdidLen) ? " with DisplayID" : "", drop ? ", test: DisplayID dropped" : "");
	FBLOG("edid: re-read %s", fEdidLast);
	if (v != intelxehpd::kChanged) return v;
	// a new EDID: parsed first (outside the gates; the parser's scratch is shared with connScan, fPipeBLock)
	intelxeedid::Result *res = (intelxeedid::Result *)IOMallocZero(sizeof(intelxeedid::Result));
	if (!res) { FBLOG("edid: no memory for the new parse: old mode list kept"); return -1; }
	if (fPipeBLock) IOLockLock(fPipeBLock);
	const bool parsed = intelxeedid::parse(fEdidRd1, l1, res);
	if (fPipeBLock) IOLockUnlock(fPipeBLock);
	if (!parsed) {
		IOFree(res, sizeof(*res));
		snprintf(fEdidLast, sizeof fEdidLast, "%s: new EDID (%u bytes) not usable (header, checksum or version): old mode list kept", why, l1);
		FBLOG("edid: %s", fEdidLast);
		return -1;
	}
	FBLOG("edid: new EDID 1.%d, %u valid blocks (%u dropped), CTA %d, DisplayID %d, monitor range %d-%d Hz, %d modes", res->revision,
	      (unsigned)res->blocks, (unsigned)res->badBlocks, res->hasCta, res->hasDisplayId, res->minVfreq, res->maxVfreq, res->count);
	const bool firstEdid = fEdidLen == 0;
	EdidApply a = { this, fEdidRd1, l1, res, false };
	const IOReturn g = withGates(&IntelXeFramebuffer::edidApplyGated, (intptr_t)&a, "edid: mode list rebuild");
	if (!a.done) {   // the parse was not taken over
		IOFree(res, sizeof(*res));
		snprintf(fEdidLast, sizeof fEdidLast, "%s: changed, NOT applied (IOGraphics' gates: 0x%x): old mode list kept", why, (unsigned)g);
		FBLOG("edid: %s", fEdidLast);
		return -1;
	}
	fEdidChanges++;
	if (firstEdid) {   // what start does after the EDID when the monitor answered then (the name, VRR by boot-arg)
		char name[14] = "";
		for (int d = 54; d <= 108; d += 18)
			if (!fEdid[d] && !fEdid[d + 1] && fEdid[d + 3] == 0xFC) {
				for (int i = 0; i < 13 && fEdid[d + 5 + i] != 0x0A; i++) name[i] = (char)fEdid[d + 5 + i];
				break;
			}
		FBLOG("edid: the first EDID since start (the monitor was off then): monitor \"%s\", the fixed mode table replaced", name);
		if (fVrrBoot == 1 && fVrrAllowed && fVrrCapable && vrrSet(1)) FBLOG("vrr: could not be enabled (intelxefb_vrr=1)");
		else if (fVrrBoot == 0) (void)vrrSet(0);
	}
	// the connect interrupt IOFramebuffer registered at its open (registerForInterruptType(kIOFBConnectInterruptType)):
	// IOFramebuffer::connectChangeInterrupt, as the second framebuffer reports a monitor (setConnected)
	if (fConnect.proc) {
		fEdidNotifies++;
		fConnect.proc(fConnect.target, fConnect.ref);
		FBLOG("edid: connect interrupt raised: IOGraphics reprocesses the connection, WindowServer reads the modes again");
	} else FBLOG("edid: no connect interrupt registered yet (IOGraphics has not opened the framebuffer): read at its open");
	snprintf(fEdidLast, sizeof fEdidLast, "%s: changed and applied: %u bytes%s, %d driver modes, current mode %d%s", why, fEdidLen,
	         intelxehpd::hasDisplayIdBlock(fEdid, fEdidLen) ? " with DisplayID" : " without DisplayID", fNumModes, (int)fMode,
	         fConnect.proc ? ", connect interrupt raised" : "");
	return intelxehpd::kChanged;
}

// Inside IOGraphics' system and controller gates (withGates), then fDispLock: the new EDID, its parse, the VRR caps, the
// mode list (buildModes), the current mode mapped onto it, the EDID for IODisplay and IOFBTimingRange (vrrModesInit).
// The running timing stays valid: the same entry if the new list has it; else the firmware's timing at the same size,
// programmed here as setDisplayMode would (M/N and vertical total, no plane change); else it is kept as an extra entry
// (a size the new EDID lacks: WindowServer moves off it after the connect interrupt). A CoreDisplay timing
// (programmable mode) stays current; CoreDisplay installs its timings again after the connection change.
void IntelXeFramebuffer::edidApplyGated(IntelXeFramebuffer *me, intptr_t arg)
{
	EdidApply *a = (EdidApply *)arg;
	if (me->fEdidStopping || me->fStopping || a->len > kEdidMax) return;
	me->dispLock();
	const IODisplayModeID oldMode = me->fMode;
	const bool oldProg = me->progFind(oldMode) != nullptr;
	uint32_t ow = 0, oh = 0, ovt = 0, oext = 0; uint64_t opclk = 0;
	const bool had = me->modeLookup(oldMode, &ow, &oh, &ovt, &opclk, &oext);
	const int oldCount = me->fNumModes;
	bcopy(a->edid, me->fEdid, a->len);
	me->fEdidLen = a->len;
	if (me->fEdidParse) IOFree(me->fEdidParse, sizeof(*me->fEdidParse));
	me->fEdidParse = a->parse;
	a->done = true;
	const bool vrrWas = me->fVrrCapable;
	me->vrrProbeCaps();
	if (me->fVrrOn && !me->fVrrCapable) me->vrrDisableLocked("EDID changed: no longer capable");
	me->buildModes();   // sets fMode to the firmware's entry; the running mode is mapped below
	const char *how = "";
	if (oldProg) { me->fMode = oldMode; how = "a CoreDisplay timing, kept"; }
	else if (had) {
		const intelxehpd::MapResult m = intelxehpd::mapMode(me->fModes, me->fNumModes, ow, oh, ovt, opclk, me->fPclk);
		if (m.index >= 0 && m.exact) { me->fMode = (IODisplayModeID)(m.index + 1); how = "the same timing in the new list"; }
		else if (m.index >= 0) {
			// the running rate is gone (the 179.95 Hz EDID timing without the DisplayID block): the firmware's timing at
			// the same size, what setDisplayMode would program for that entry
			const intelxeedid::DriverMode &d = me->fModes[m.index];
			const uint64_t pclk = intelxehpd::modePclkHz(d, me->fPclk);
			if (me->fVrrOn && (pclk != me->fPclkCur || d.vt != me->fModeVT)) me->vrrDisableLocked("EDID changed: mode change");
			if (pclk != me->fPclkCur) me->programPixelClock(pclk);
			if (d.vt != me->fModeVT) me->programVTotalFixed(d.vt);
			me->fMode = (IODisplayModeID)(m.index + 1);
			me->fVrrModeExt = 0; me->fVrrModeWants = false;
			me->applyVrrLocked("EDID changed");
			me->publishTiming();
			how = "rate gone: the firmware's timing at the same size, programmed";
		} else if (me->fNumModes < intelxeedid::kMaxDriverModes) {
			intelxeedid::DriverMode &k = me->fModes[me->fNumModes++];
			k = {};
			k.w = (uint16_t)ow; k.h = (uint16_t)oh; k.vt = ovt; k.why = intelxeedid::kWhyEdid;
			k.pclkKhz = opclk != me->fPclk ? (uint32_t)(opclk / 1000) : 0;
			k.milliHz = k.nominalMilliHz = (me->fHT && ovt) ? (uint32_t)(opclk * 1000 / ((uint64_t)me->fHT * ovt)) : 0;
			const uint64_t x = (uint64_t)ow * me->fHeight, y = (uint64_t)oh * me->fWidth;
			k.stretched = (x > y ? x - y : y - x) * 100 > y;
			me->fMode = (IODisplayModeID)me->fNumModes;
			how = "size gone: the running timing kept as an extra entry";
		} else how = "NOT in the new list and no room to keep it";
	} else how = "the old current mode was not valid";
	me->fEdidAug = false; me->fEdidOutLen = 0;   // vrrModesInit builds the EDID for IODisplay again
	me->vrrModesInit();
	me->dispUnlock();
	FBLOG("edid: applied: %u bytes, VRR %s -> %s, %d -> %d driver modes, current mode %d -> %d (%s)", me->fEdidLen,
	      vrrWas ? "capable" : "not capable", me->fVrrCapable ? "capable" : "not capable", oldCount, me->fNumModes, (int)oldMode,
	      (int)me->fMode, how);
}

int IntelXeFramebuffer::edidReprobe()
{
	if (!fEdidLock) return ENODEV;
	IOLockLock(fEdidLock);
	if (fEdidStopping || fStopping) { IOLockUnlock(fEdidLock); return ENODEV; }
	if (!auxLateLocked("debug.intelxefb_edid_reprobe")) {
		snprintf(fEdidLast, sizeof fEdidLast, "debug.intelxefb_edid_reprobe: no AUX channel answers (the sink is off?)");
		IOLockUnlock(fEdidLock);
		return ENODEV;
	}
	const int v = edidRecheckLocked("debug.intelxefb_edid_reprobe");
	IOLockUnlock(fEdidLock);
	switch (v) {
	case intelxehpd::kSame: case intelxehpd::kChanged: return 0;
	case intelxehpd::kReadFailed: return EIO;
	case intelxehpd::kUnstable: return EAGAIN;
	default: return EBUSY;
	}
}

int IntelXeFramebuffer::edidInfo(char *b, int n)
{
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	const int dropDisplayId = gEdidDropDisplayId;
#else
	const int dropDisplayId = 0;
#endif
	return snprintf(b, (size_t)n, "AUX %s (late tries %u) | EDID in use %u bytes%s (handed to IODisplay: %u bytes%s) | %d driver modes, current %d | VRR %s | "
	                "detections %u: changed %u, read failed %u, unstable %u; connect interrupts %u; sink D0 writes %u | retries left %d | "
	                "test drop DisplayID %d | last: %s | sink: %s", fAux ? "found" : "NONE (the monitor was off at start)",
	                fAuxLateTries, fEdidLen,
	                intelxehpd::hasDisplayIdBlock(fEdid, fEdidLen) ? " with DisplayID" : " without DisplayID",
	                fEdidAug ? fEdidOutLen : fEdidLen, fEdidAug ? ", augmented" : ", as read", fNumModes, (int)fMode,
	                fVrrCapable ? "capable" : "not capable", fEdidChecks, fEdidChanges, fEdidFails, fEdidUnstable, fEdidNotifies,
	                fEdidD0Writes, (int)fEdidRetriesLeft, dropDisplayId, fEdidLast, fSinkLast);
}

// Register with IntelXe.kext and unmask this pipe's vblank (and FIFO underrun, counted) and the TC hotplug pins whose
// detection the firmware enabled (SHOTPLUG_CTL_TC 0x8888), in the gen8_de_pipe / mtp_hpd order: IIR clear, IER, IMR.
bool IntelXeFramebuffer::irqRegister(bool on)
{
	if (fPipe < 0 || !fRegs) return false;
	const int p = fPipe;
	struct { uint32_t version; void (*handler)(void *, uint32_t); void *ctx; } r = { 1, on ? irqThunk : nullptr, this };
	const OSSymbol *sym = OSSymbol::withCString("intelxeDisplayIrq");
	if (on) {
		if (fIrqOn) return true;
		(void)intelxe();
		const IOReturn rr = (fIntelXe && sym) ? fIntelXe->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnNotFound;
		if (sym) sym->release();
		if (rr != kIOReturnSuccess) { FBLOG("display irq: IntelXe.kext did not take the handler (0x%x): polling", (unsigned)rr); return false; }
		if (fUma && fFlipLock) IOSimpleLockLock(fFlipLock);
		if (fUma) captureFault(rd(DE_PIPE_IIR(p)), rd(FRMTMSTMP(p)));
		const uint32_t bits = PIPE_VBLANK | (fUma ? intelxeuma::faults : PIPE_FIFO_UNDERRUN);
		wr(DE_PIPE_IIR(p), fUma ? PIPE_VBLANK : bits);
		const uint32_t ier = rd(DE_PIPE_IER(p)) | bits;
		wr(DE_PIPE_IER(p), fUma ? fFifo.fifoIer(ier) : ier);
		wr(DE_PIPE_IMR(p), rd(DE_PIPE_IMR(p)) & ~bits);
		if (fUma && fFlipLock) IOSimpleLockUnlock(fFlipLock);
		uint32_t tc = 0;
		if (fUma) {
			if (!fSdeSaved) {
				fSdeImrBoot = rd(SDEIMR);
				fSdeIerBoot = rd(SDEIER);
				fSdeSaved = true;
			}
			wr(SDEIMR, ~0u);
			wr(SDEIER, 0);
			const uint32_t sde = rd(SDEIIR);
			if (sde) wr(SDEIIR, sde);
		} else {
			uint32_t hctl = rd(SHOTPLUG_CTL_TC), dctl = rd(SHOTPLUG_CTL_DDI);
			if (!fHpdEnSaved) {   // the firmware's choice of pins, kept for every later registration (the wakes)
				fHpdEnTc = hctl & 0x8888u; fHpdEnDdi = dctl & 0x88u; fSouthChicken1Boot = rd(SOUTH_CHICKEN1); fHpdEnSaved = true;
			} else {
				if ((hctl & 0x8888u) != fHpdEnTc || (dctl & 0x88u) != fHpdEnDdi)
					FBLOG("hotplug: detection enables TC 0x%04x DDI 0x%02x (firmware's TC 0x%04x DDI 0x%02x, cleared by system sleep): set "
					      "again (mtp_ddi/tc_hpd_detection_setup)", hctl & 0x8888u, dctl & 0x88u, fHpdEnTc, fHpdEnDdi);
				const uint32_t sc = rd(SOUTH_CHICKEN1);
				if (sc != fSouthChicken1Boot) {   // HPD inversion lives here (mtp_hpd_invert): back to what the firmware had
					FBLOG("hotplug: SOUTH_CHICKEN1 0x%08x, firmware's 0x%08x: put back", sc, fSouthChicken1Boot);
					wr(SOUTH_CHICKEN1, fSouthChicken1Boot);
				}
			}
			hctl |= fHpdEnTc; dctl |= fHpdEnDdi;
			for (int pin = 0; pin < 4; pin++) if (hctl & (0x8u << (4 * pin))) tc |= 1u << (24 + pin);   // TC1-4 detection enabled
			// mtp_hpd_irq_setup: the 250 us HPD filter (the firmware leaves a longer one, which can swallow a short pulse),
			// then the detection enables (writing the sticky pulse status back clears it) and SDEIIR cleared before the
			// pins are unmasked
			if (fShpdFilterBoot == ~0u) fShpdFilterBoot = rd(SHPD_FILTER_CNT);
			wr(SHPD_FILTER_CNT, SHPD_FILTER_CNT_250);
			wr(SHOTPLUG_CTL_TC, hctl);
			wr(SHOTPLUG_CTL_DDI, dctl);
			wr(SDEIIR, rd(SDEIIR) & (tc | SDE_DDI_HOTPLUG_MASK));
			wr(SDEIER, rd(SDEIER) | tc);
			if (fHpdImrLock) IOSimpleLockLock(fHpdImrLock);
			wr(SDEIMR, rd(SDEIMR) & ~(tc & ~fHpdStormMask));
			if (fHpdImrLock) IOSimpleLockUnlock(fHpdImrLock);
		}
		fIrqVblLast = fIrqVbl; fIrqMiss = 0;
		fIrqOn = true;
		wr(GEN11_DISPLAY_INT_CTL, DISPLAY_IRQ_ENABLE);
		FBLOG("display irq: vblank (pipe %c) and hotplug (SDE 0x%08x, panel pin 0x%08x, filter 0x%x -> 0x%x) interrupts on",
		      'A' + p, tc, fHpdPin, fShpdFilterBoot, SHPD_FILTER_CNT_250);
		return true;
	}
	if (fUma && fFlipLock) IOSimpleLockLock(fFlipLock);
	fIrqOn = false;
	wr(GEN11_DISPLAY_INT_CTL, 0);
	wr(DE_PIPE_IMR(p), rd(DE_PIPE_IMR(p)) | (fUma ? intelxeuma::faults : PIPE_FIFO_UNDERRUN));   // as the firmware left it: vblank unmasked, nothing enabled
	wr(DE_PIPE_IER(p), rd(DE_PIPE_IER(p)) & ~(PIPE_VBLANK | (fUma ? intelxeuma::faults : PIPE_FIFO_UNDERRUN)));
	if (fUma && fFlipLock) IOSimpleLockUnlock(fFlipLock);
	if (fUma && fSdeSaved) {
		wr(SDEIER, fSdeIerBoot);
		wr(SDEIMR, fSdeImrBoot);
	}
	if (!fUma) wr(SDEIER, rd(SDEIER) & ~SDE_TC_HOTPLUG_MASK);
	if (!fUma) wr(SDEIMR, rd(SDEIMR) | SDE_TC_HOTPLUG_MASK);
	if (fIntelXe && sym) (void)fIntelXe->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr);   // none in flight after this
	if (sym) sym->release();
	FBLOG("display irq: off (%u vblank, %u hotplug, %u underrun interrupts)", fIrqVbl, fIrqHpd, fIrqUnderruns);
	return false;
}

// Cadence pacer, at the start of each frame. Panels shift brightness with the refresh rate. Under forced VRR the flips
// come on WindowServer's 180 Hz grid, so 100 fps content alternates 5.6 and 11.1 ms frames: a refresh that jumps
// between 180 and 90 Hz frame to frame, seen as pulsing (G50D, 2026-10-29). The pacer learns the content's cadence
// (the interval between new frames on the panel) and holds each frame inside [cadence - lo %, cadence + hi %]: an early
// flip waits for FLIPLINE, so frames come at the content's rate instead of the grid's. Replayed against the logged
// flips this took frame-to-frame changes above 25 % from 44 % to 2 % and the shown-frame jitter from 1.9 to 0.7 ms;
// content that already flips at its own cadence (CoreDisplay's "Variable" mode) passes untouched. Below the panel's
// range LFC does the work; when the screen goes idle the longest frame grows 10 % per frame toward vmax (amdgpu's
// static-screen ramp) instead of dropping to 48 Hz at once.
void IntelXeFramebuffer::vrrPace(uint32_t stampUs)
{
	if (!fVrrOn) return;   // v10l: the cadence pacer only with Adaptive-Sync on
	if (fVrrWin) return;                                   // CoreDisplay sends the window
	const uint32_t live = surfLive();
	if (live != fPaceLastSurf) {                           // a new frame went out at this start of vblank
		const uint32_t iv = fPaceLastUs ? stampUs - fPaceLastUs : 0;
		fPaceLastUs = stampUs; fPaceLastSurf = live;
		if (!iv || iv > 100000) { fPaceUs = 0; fPaceN = 0; }   // after a pause: learn again
		else {
			// the first eight intervals as a plain running mean (one grid-quantised sample must not set the cadence:
			// that showed as a short pulse right after VRR came on), then the 1/8 moving average
			const int32_t div = fPaceN < 8 ? (int32_t)fPaceN + 1 : 8;
			fPaceUs = fPaceN ? (uint32_t)((int32_t)fPaceUs + ((int32_t)iv - (int32_t)fPaceUs) / div) : iv;
			fPaceN++;
		}
	} else if (fPaceLastUs && stampUs - fPaceLastUs > 100000) { fPaceUs = 0; fPaceN = 0; }
	// in a Variable mode CoreDisplay paces: the pacer only learns (vrrinfo's cadence) unless debug.intelxefb_vrr_window=2
	if (!intelxevrr::pacerRuns(gVrrWindow, fVrrModeWants)) return;
	if (!gVrrPaceLo || !fPclkCur) { setWindow(fVrrVmin, fVrrVmax); return; }
	const uint64_t lineNs = (uint64_t)fHT * 1000000000ull / fPclkCur;
	uint32_t fl = fVrrVmin, vm = fVrrVmax;
	if (fPaceUs && fPaceN < 3) return;                     // still learning: keep the window as it is
	if (fPaceUs && fPaceUs <= 4 * fVrrVmaxUs) {
		// Below the panel's range (with hysteresis) the frame length is the cadence divided by the smallest whole
		// number that brings it under 90 % of vmax (amdgpu's below-the-range frame multiplier): 30 fps content is shown
		// as 2 x 16.7 ms frames. The repeats come from VMAX (the window is tight), not from timed pushes, so they stay
		// on the content's cadence instead of WindowServer's 180 Hz grid.
		if (!fPaceLfc && fPaceUs * 100 > fVrrVmaxUs * 95) fPaceLfc = true;
		else if (fPaceLfc && fPaceUs * 100 < fVrrVmaxUs * 85) fPaceLfc = false;
		uint32_t tgt = fPaceUs, hiPct = gVrrPaceHi;
		if (fPaceLfc) {
			uint32_t m = (fPaceUs + fVrrVmaxUs * 9 / 10 - 1) / (fVrrVmaxUs * 9 / 10);
			while (m > 1 && fPaceUs / m < fVrrVminUs * 105 / 100) m--;
			tgt = fPaceUs / m; hiPct = gVrrPaceLo;
			fPaceLfcFrames++;
		}
		// the window's centre moves toward the target by at most 12 % a frame: no jump when the content's rate
		// changes, when LFC starts or ends, or when content resumes after idle (it starts from the idle frame length)
		if (!fPaceC) fPaceC = fVrrVmUs ? fVrrVmUs : tgt;
		const uint32_t up = fPaceC + fPaceC * 12 / 100, down = fPaceC - fPaceC * 12 / 100;
		fPaceC = tgt > up ? up : tgt < down ? down : tgt;
		const uint64_t lo = (uint64_t)fPaceC * (100 - (gVrrPaceLo > 50 ? 50 : gVrrPaceLo)) / 100, hi = (uint64_t)fPaceC * (100 + hiPct) / 100;
		fl = (uint32_t)(lo * 1000 / lineNs); vm = (uint32_t)(hi * 1000 / lineNs);
		if (fl < fVrrVmin) fl = fVrrVmin;
		if (vm > fVrrVmax) vm = fVrrVmax;
		if (vm < fl) vm = fl;
		fPaceFrames++;
	} else {                                               // idle: ramp the refresh down instead of a jump to vmax
		fPaceC = 0; fPaceLfc = false;
		if (fVrrVm < fVrrVmax) { vm = fVrrVm + fVrrVm / 10 + 1; if (vm > fVrrVmax) vm = fVrrVmax; }
	}
	setWindow(fl, vm);
}

void IntelXeFramebuffer::vrrStamp(uint32_t stampUs)
{
	if (!fPclkCur) return;
	const uint64_t lineNs = (uint64_t)fHT * 1000000000ull / fPclkCur;
	uint64_t ago = 0, abs = 0;
	nanoseconds_to_absolutetime((uint64_t)(usNow() - stampUs) * 1000, &ago);
	// FRMTMSTMP is the start of vblank (the decision line); the frame's active start follows the guardband
	nanoseconds_to_absolutetime(fVrrGuard * lineNs, &abs);
	const uint64_t start = mach_absolute_time() - ago + abs;
	uint64_t lo = 0, hi = 0;
	nanoseconds_to_absolutetime(fVrrFl * lineNs, &lo);
	nanoseconds_to_absolutetime(fVrrVm * lineNs, &hi);
	// debug.intelxefb_vrr_stamp 3: a sixth word marks the stamp for NMXAccel's transaction completions only
	const bool pipe = intelxevbl::stampToPipe(gVrrStamp);
	const uint64_t info[6] = { start, start + lo, start + hi, 0, 0, pipe ? 0 : 1ull };
	void (*fn)(void *, const uint64_t *, unsigned) = fStampFn;
	if (fn) { fn(fStampCtx, info, pipe ? 5u : 6u); fStamps++; }
}

// debug.intelxefb_pacing (IntelXeFBPacing.h): the counters now, and a baseline of them taken at start and at the end
// of every resume (resumeDisplay, after the interrupts are registered again). The latency samples start over with it.
void IntelXeFramebuffer::paceCounters(intelxepace::Counters &c) const
{
	c = {};
	absolutetime_to_nanoseconds(mach_absolute_time(), &c.ns);
	c.frame = (fRegs && fPipe >= 0) ? rd(FRMCOUNT(fPipe)) : 0;
	for (int p = 0; p < intelxepace::kPipes; p++) c.irqVbl[p] = fIrqVblPipe[p];
	c.irqCalls = fIrqCalls;
	for (int i = 0; i < intelxepace::kSlots && i < kVblSlots; i++) c.vblCalls[i] = fVblCalls[i];
	c.runs = fVblRuns; c.kicks = fIrqKicks;
	c.flips = fFlips; c.flipLate = fFlipLate;
}

void IntelXeFramebuffer::paceBaseline(const char *why)
{
	paceCounters(fPaceBase);
	fPaceBaseWhy = why;
	if (fUma) IOSimpleLockLock(fFlipLock);
	fLatCb = {};
	fVblWake.merged = fVblWake.protectedIrqs = 0;
	if (fUma) IOSimpleLockUnlock(fFlipLock);
	fLatFlip = {};
	fVblStats = {}; fStampsLate = 0; fStampsSkipped = 0;   // vrrpace: the VRR VBL counters start over with the baseline too
}

int IntelXeFramebuffer::pacingInfo(char *b, int n)
{
	if (fPipe < 0 || !fRegs) return snprintf(b, (size_t)n, "no pipe");
	intelxepace::Snapshot s = {};
	s.src = intelxepace::source(fVrrOn, fIrqOn);
	s.pipe = fPipe;
	s.frameNs = fFrameNs;
	s.modeMilliHz = (fPclkCur && fHT && fModeVT) ? (uint32_t)(fPclkCur * 1000 / ((uint64_t)fHT * fModeVT)) : 0;
	s.flipWaitUs = (uint32_t)(fFrameNs * 5 / 4 / 1000);
	s.vblLocked = fVblLocked;
	s.usSinceVbl = usSinceVblank();
	s.baseWhy = fPaceBaseWhy;
	s.resumes = fResumes; s.suspends = fSuspends;
	s.base = fPaceBase;
	paceCounters(s.now);
	for (int i = 0; i < intelxepace::kSlots && i < kVblSlots; i++) {
		s.slot[i].registered = fVbl[i].proc != nullptr;
		s.slot[i].on = fVblOn[i];
		s.slot[i].cls = fVbl[i].target ? fVbl[i].target->getMetaClass()->getClassName() : "no target";
	}
	if (fUma) IOSimpleLockLock(fFlipLock);
	s.cbLate = fLatCb;
	s.serialized = fUma;
	s.merged = fVblWake.merged;
	s.protectedIrqs = fVblWake.protectedIrqs;
	if (fUma) IOSimpleLockUnlock(fFlipLock);
	s.flipSeen = fLatFlip;
	s.irqFallbacks = fIrqFallbacks;
	if (fIrqFallbackAt) { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - fIrqFallbackAt, &ns); s.irqFallbackAgoMs = ns / 1000000; }
	s.vblmWrites = fVblmWrites; s.vblm = fVblm;
	s.evDidPowerOn = (uint32_t)fEvDidPowerOn; s.evWillPowerOff = (uint32_t)fEvWillPowerOff;
	s.evDidWake = (uint32_t)(fEvDidWake[0] + fEvDidWake[1]); s.evWillSleep = (uint32_t)(fEvWillSleep[0] + fEvWillSleep[1]);
	int at = intelxepace::format(b, (size_t)n, s);
	if (fVrrOn && at >= 0 && at < n - 1) {   // vrrpace: the VRR VBL clock (IntelXeFBVrrVbl.h)
		intelxevbl::Report r = {};
		r.mode = gVrrVbl; r.tickUs = gVrrTickUs ? gVrrTickUs : fVrrVminUs; r.vminUs = fVrrVminUs; r.vmaxUs = fVrrVmaxUs;
		uint64_t pc = 0, clk = 0;
		if (OSNumber *o = OSDynamicCast(OSNumber, getProperty("IOFBCurrentPixelCount"))) pc = o->unsigned64BitValue();
		if (OSNumber *o = OSDynamicCast(OSNumber, getProperty("IOFBCurrentPixelClock"))) clk = o->unsigned64BitValue();
		r.pipePeriodUs = intelxevbl::pipePeriodUs(pc, clk);
		r.stamps = fStamps; r.stampsLate = fStampsLate; r.stampLate = gVrrStampLate;
		r.stampMode = gVrrStamp; r.stampsSkipped = fStampsSkipped;
		const intelxevbl::Stats st = fVblStats;   // a copy: the VBL thread keeps counting
		r.s = &st;
		b[at++] = '\n';
		at += intelxevbl::format(b + at, (size_t)(n - at), r);
	}
	return at;
}

int IntelXeFramebuffer::vrrInfo(char *b, int n)
{
	const int t = fPipe;
	if (t < 0 || !fRegs) return snprintf(b, (size_t)n, "no pipe");
	if (fUma) {
		dispLock();
		if (!fDispLock || fStopping || fSysSuspended || fRestorePending || !fRegs) {
			dispUnlock();
			return snprintf(b, (size_t)n, "display unavailable");
		}
	}
	uint8_t ds = 0xFF;
	if (fUma && fDpcd107 >= 0) ds = (uint8_t)fDpcd107;
	else if (!fUma || !fPsrState.engaged()) (void)vrrAux(DP_DOWNSPREAD_CTRL, &ds, false);
	const int count = snprintf(b, (size_t)n, "allowed %d capable %d on %d range %u-%u Hz vmin %u vmax %u guardband %u (%u-%u us) vbl %u tick %u lfc %d | "
	                "VRR_CTL 0x%08x VMIN %u VMAX %u FLIPLINE %u STATUS 0x%08x STATUS2 %u VTOTAL_PREV 0x%08x PUSH 0x%08x VSYNC 0x%08x SDP_TL 0x%08x "
	                "DPCD107 0x%02x | sleep %u resume %u failed %u | irq %d calls %u vblank %u hotplug %u underrun %u | frames %u pushes %u lfc %u flips %u late %u window %u-%u (%u requests, %u stamps) pace %u-%u%% cadence %u us centre %u us %u frames (%u lfc) lfc-active %d | cursor ready %d image %d visible %d %ux%u images %u moves %u CURCNTR 0x%08x CURPOS 0x%08x | window policy %d (%s mode), CoreDisplay asked vmin+%u..vmin+%u lines last, shortest up to vmin+%u",
	                fVrrAllowed, fVrrCapable, fVrrOn ? 1 : (fRollback.pending ? -1 : 0), fVrrMinHz, fVrrMaxHz, fVrrVmin, fVrrVmax, fVrrGuard, fVrrVminUs, fVrrVmaxUs,
	                gVrrVbl, gVrrTickUs, gVrrLfc, rd(TRANS_VRR_CTL(t)), rd(TRANS_VRR_VMIN(t)) + 1, rd(TRANS_VRR_VMAX(t)) + 1,
	                rd(TRANS_VRR_FLIPLINE(t)) + 1, rd(TRANS_VRR_STATUS(t)), rd(TRANS_VRR_STATUS(t) + 0x10) & 0xFFFFF,
	                rd(TRANS_VRR_VTOTAL_PREV(t)), rd(TRANS_PUSH(t)), rd(TRANS_VRR_VSYNC(t)), intelxeuma::hasEmpSdp(fUma) ? rd(EMP_AS_SDP_TL(t)) : 0u, ds,
	                fSuspends, fResumes, fResumeFails, (int)fIrqOn, fIrqCalls, fIrqVbl, fIrqHpd, fIrqUnderruns,
	                fVrrFrames, fVrrPushes, fLfcPushes, fFlips, fFlipLate, fVrrFl, fVrrVm, fVrrReqs, fStamps, gVrrPaceLo, gVrrPaceHi, fPaceUs, fPaceC, fPaceFrames, fPaceLfcFrames, (int)(fLfcActive || fPaceLfc), fCurReady, fCurHave, fCurVisible, fCurSrcW, fCurSrcH,
	                fCurImages, fCurMoves, rd(CURCNTR(t)), rd(CURPOS(t)), gVrrWindow, fVrrModeWants ? "variable" : "fixed",
	                fVrrReqMin, fVrrReqMax, fVrrReqMinHi);
	if (fUma) dispUnlock();
	return count;
}

// ---- hardware cursor ------------------------------------------------------------------------------------------
// The image goes to a fixed 256x256 ARGB buffer (MCURSOR_MODE_256_ARGB_AX, the size Linux uses on skl+, stride 1 KB),
// premultiplied as the cursor plane blends. The pipe scaler stretches plane 1 only; the cursor is at the panel's
// resolution, so in a scaled mode the image is resampled by the same factor and positions are scaled.
// Plane 1 must release the cursor blocks before CURBASE can arm them.
bool IntelXeFramebuffer::latchUmaPlaneDdb()
{
	const int p = fPipe;
	wr(PLANE_BUF_CFG1(p), fUmaPlaneDdb);
	wr(PLANE_SURF(p), rd(PLANE_SURF(p)));
	const uint32_t frame = rd(FRMCOUNT(p));
	const uint64_t deadline = absIn(60000);
	while (mach_absolute_time() < deadline) {
		const uint32_t next = rd(FRMCOUNT(p));
		if (next != ~0u && next != frame) return true;
		IOSleep(1);
	}
	FBLOG("cursor: timed out waiting for plane 1 DDB to latch");
	return false;
}

bool IntelXeFramebuffer::cursorInit()
{
	if (!fCurAllowed || fPipe < 0 || !fRegs || !fBarLen) return false;
	const int p = fPipe;
	if (!fUma && kCurDpa + kCurBytes > fBarLen) { FBLOG("cursor: VRAM 0x%llx is past the BAR2 window", kCurDpa); return false; }
	if (rd(CURCNTR(p)) & 0x27) { FBLOG("cursor: CURCNTR 0x%08x already on (firmware?), not taken", rd(CURCNTR(p))); return false; }
	for (uint32_t off = 0; off < kCurBytes; off += 0x1000) {
		const uint64_t e = pte(kCurGgtt + off);
		// our own mapping from before a warm reboot (the GGTT lives in VRAM and survives it) is not someone else's
		if (fCurOwned < 1 && (e & 1) && e != ~0ull && (e & kPteAddr) != kCurDpa + off) { FBLOG("cursor: GGTT 0x%x already mapped (pte 0x%llx)", kCurGgtt + off, e); return false; }
	}
	// DDB: right after plane 1's blocks (the GOP's allocation), inside the first DBUF slice (1024 blocks on BMG)
	const uint32_t buf = rd(PLANE_BUF_CFG1(p)), end = (buf >> 16) & 0xFFF;
	const uint32_t cur = rd(CUR_BUF_CFG(p));
	if (fUma) {
		if (!intelxeuma::cursorDdbSplit(buf, cur, kCurDdbBlocks, fUmaPlaneDdb, fCurDdb)) {
			FBLOG("cursor: no DDB room (plane 1 0x%08x, cursor 0x%08x)", buf, cur);
			return false;
		}
	} else {
		if (cur || end + 1 + kCurDdbBlocks > 1024) { FBLOG("cursor: no DDB room (plane 1 0x%08x, cursor 0x%08x)", buf, cur); return false; }
		fCurDdb = end + 1;
	}
	fCurLock = IOSimpleLockAlloc();
	fCurImgLock = IOLockAlloc();
	fCurSrc = (uint32_t *)IOMalloc(kCurBytes);
	const bool own = fUma ? systemAlloc(kCurGgtt, kCurBytes, fUmaCur, fCurMap) : cursorBufferAlloc(&fCurDpa, &fCurBo, &fCurMap);
	if (!own && !fUma) {
		fCurDpa = kCurDpa;
		if (IODeviceMemory *m = IODeviceMemory::withRange(fBarBase + kCurDpa, kCurBytes)) { fCurMap = m->map(kIOMapWriteCombineCache); m->release(); }
	}
	if (!fCurLock || !fCurImgLock || !fCurSrc || !fCurMap) { FBLOG("cursor: no memory"); return false; }   // stop() frees what exists
	if (fUma) {
		if (fUmaPlaneDdb != buf && !latchUmaPlaneDdb()) return false;
		fCurDpa = 0; fCurReady = true; return true;
	}
	bzero((void *)fCurMap->getVirtualAddress(), kCurBytes);
	__asm__ __volatile__("sfence" ::: "memory");
	l2Flush();
	for (uint32_t off = 0; off < kCurBytes; off += 0x1000) pteW(kCurGgtt + off, (fCurDpa + off) | fPteFlags);
	(void)pte(kCurGgtt + kCurBytes - 0x1000);
	fCurReady = true;
	FBLOG("cursor: hardware cursor ready, 256x256 ARGB at GGTT 0x%x -> VRAM 0x%llx (%s), DDB %u-%u", kCurGgtt, fCurDpa,
	      own ? "IntelXe.kext display buffer" : "fixed fallback, IntelXe.kext display buffer asked again later", fCurDdb, fCurDdb + kCurDdbBlocks - 1);
	return true;
}

// A zeroed display buffer from IntelXe.kext inside the BAR2 window, mapped write-combined for the CPU. false (nothing
// held) if IntelXe.kext has no allocator, is not up yet, or the buffer is outside the window.
bool IntelXeFramebuffer::cursorBufferAlloc(uint64_t *dpa, void **cookie, IOMemoryMap **map)
{
	IOService *b = intelxe();
	const OSSymbol *sym = OSSymbol::withCString("intelxeDispVramAlloc");
	struct { uint32_t version, flags; uint64_t size, dpa; void *cookie; } r = { 1, 1, kCurBytes, 0, nullptr };   // IntelXeDispVram, zeroed
	const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
	if (sym) sym->release();
	if (rr != kIOReturnSuccess || !r.cookie) {
		FBLOG("cursor: no display buffer from IntelXe.kext (0x%x)", (unsigned)rr);
		return false;
	}
	IOMemoryMap *m = nullptr;
	if ((r.dpa & 0xFFF) == 0 && r.dpa + kCurBytes <= fBarLen)
		if (IODeviceMemory *d = IODeviceMemory::withRange(fBarBase + r.dpa, kCurBytes)) { m = d->map(kIOMapWriteCombineCache); d->release(); }
	if (!m) {
		FBLOG("cursor: display buffer at VRAM 0x%llx not mappable through BAR2 -- returned", r.dpa);
		if (const OSSymbol *f = OSSymbol::withCString("intelxeDispVramFree")) { b->callPlatformFunction(f, false, r.cookie, nullptr, nullptr, nullptr); f->release(); }
		return false;
	}
	*dpa = r.dpa; *cookie = r.cookie; *map = m;
	return true;
}

// The cursor still on the fixed fallback (IntelXe.kext was not up when the framebuffer started): move it into a display
// buffer, at most 3 attempts. Caller holds fCurImgLock and renders the image right after, then the PTEs follow
// (cursorRender points the GGTT window at fCurDpa once the new buffer holds the image).
void IntelXeFramebuffer::cursorBufferUpgrade()
{
	if (fUma || fCurBo || fCurBoTries >= 3 || !fCurReady) return;
	fCurBoTries++;
	uint64_t dpa = 0; void *cookie = nullptr; IOMemoryMap *map = nullptr;
	if (!cursorBufferAlloc(&dpa, &cookie, &map)) return;
	IOMemoryMap *old = fCurMap;
	fCurMap = map; fCurDpa = dpa; fCurBo = cookie;
	OSSafeReleaseNULL(old);
	FBLOG("cursor: image moved to IntelXe.kext's display buffer at VRAM 0x%llx", dpa);
}

void IntelXeFramebuffer::l2Flush()
{
	if (fUma) return;
	IOService *b = intelxe();
	const OSSymbol *sym = OSSymbol::withCString("intelxeL2Flush");
	const IOReturn r = (b && sym) ? b->callPlatformFunction(sym, false, nullptr, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
	if (sym) sym->release();
	if (r == kIOReturnSuccess) fL2Flushes++;
	else if (fL2Fails++ < 4) FBLOG("display buffer written by the CPU: IntelXe.kext L2 flush failed (0x%x)", (unsigned)r);
}

static inline uint32_t premul(uint32_t p)
{
	const uint32_t a = p >> 24;
	return a << 24 | ((((p >> 16) & 255) * a + 127) / 255) << 16 | ((((p >> 8) & 255) * a + 127) / 255) << 8 | ((p & 255) * a + 127) / 255;
}

// fCurSrc (fCurSrcW x fCurSrcH) into the VRAM buffer, scaled by panel/mode size (bilinear on premultiplied pixels)
void IntelXeFramebuffer::cursorRender()
{
	if (!fCurReady || !fCurMap || !fCurSrc) return;
	volatile uint32_t *dst = (volatile uint32_t *)fCurMap->getVirtualAddress();
	const uint32_t mw = fCurSpaceW ? fCurSpaceW : fWidth, mh = fCurSpaceH ? fCurSpaceH : fHeight;
	const bool same = mw == fWidth && mh == fHeight;
	uint32_t w = (uint32_t)(((uint64_t)fCurSrcW * fWidth + mw - 1) / mw), h = (uint32_t)(((uint64_t)fCurSrcH * fHeight + mh - 1) / mh);
	if (w > kCurDim) w = kCurDim;
	if (h > kCurDim) h = kCurDim;
	uint32_t row[kCurDim];
	uint32_t fnv = 2166136261u;
	for (uint32_t y = 0; y < kCurDim; y++) {
		for (uint32_t x = 0; x < kCurDim; x++) {
			uint32_t v = 0;
			if (x < w && y < h && fCurSrcW && fCurSrcH) {
				if (same) v = premul(fCurSrc[y * fCurSrcW + x]);
				else {
					// source position of the pixel centre, 16.16
					int32_t u = (int32_t)(((2 * (int64_t)x + 1) * mw << 16) / (2 * (int64_t)fWidth)) - 0x8000;
					int32_t t = (int32_t)(((2 * (int64_t)y + 1) * mh << 16) / (2 * (int64_t)fHeight)) - 0x8000;
					if (u < 0) u = 0;
					if (t < 0) t = 0;
					uint32_t x0 = (uint32_t)u >> 16, y0 = (uint32_t)t >> 16, fx = ((uint32_t)u >> 8) & 255, fy = ((uint32_t)t >> 8) & 255;
					if (x0 >= fCurSrcW) x0 = fCurSrcW - 1;
					if (y0 >= fCurSrcH) y0 = fCurSrcH - 1;
					const uint32_t x1 = x0 + 1 < fCurSrcW ? x0 + 1 : x0, y1 = y0 + 1 < fCurSrcH ? y0 + 1 : y0;
					const uint32_t p00 = premul(fCurSrc[y0 * fCurSrcW + x0]), p01 = premul(fCurSrc[y0 * fCurSrcW + x1]);
					const uint32_t p10 = premul(fCurSrc[y1 * fCurSrcW + x0]), p11 = premul(fCurSrc[y1 * fCurSrcW + x1]);
					for (int c = 0; c < 32; c += 8) {
						const uint32_t a = (p00 >> c) & 255, b = (p01 >> c) & 255, d = (p10 >> c) & 255, e = (p11 >> c) & 255;
						const uint32_t top = a * (256 - fx) + b * fx, bot = d * (256 - fx) + e * fx;
						v |= (((top * (256 - fy) + bot * fy) + 32768) >> 16 & 255) << c;
					}
				}
			}
			row[x] = v;
		}
		for (uint32_t x = 0; x < kCurDim; x++) { dst[y * kCurDim + x] = row[x]; fnv = (fnv ^ row[x]) * 16777619u; }
		if (!y) for (int k = 0; k < 4; k++) fCurW[k] = row[k];
	}
	__asm__ __volatile__("sfence" ::: "memory");
	fCurFnv = fnv; fCurRenders++;
	if (fUma) {
		for (uint32_t i = 0; i < kCurBytes / 4; i += 16)
			__asm__ volatile("clflush (%0)" :: "r"(dst + i) : "memory");
		__asm__ volatile("mfence" ::: "memory");
		return;
	}
	l2Flush();   // the image is in VRAM, not only in the GPU's L2, before the cursor plane reads it
	// the GGTT window follows the buffer (after a move to IntelXe.kext's display buffer; a no-op compare otherwise)
	if ((pte(kCurGgtt) & kPteAddr) != fCurDpa) {
		for (uint32_t off = 0; off < kCurBytes; off += 0x1000) pteW(kCurGgtt + off, (fCurDpa + off) | fPteFlags);
		(void)pte(kCurGgtt + kCurBytes - 0x1000);
	}
}

// Caller holds fCurLock. i9xx_cursor_update_arm: watermarks and DDB, CUR_FBC_CTL (0 on display 14) and CURCNTR when
// they change, then CURPOS and CURBASE, whose write arms all of it. Under VRR the push brings it out at the next
// decision line instead of at vmax (Linux leaves legacy cursor moves to the next refresh; at 48 Hz idle that is a
// 21 ms cursor).
void IntelXeFramebuffer::cursorWriteLocked()
{
	if (!fCurReady || fPipe < 0 || !fRegs) return;
	const int p = fPipe;
	int32_t x = fCurX, y = fCurY;
	if (fCurSpaceW && fCurSpaceW != fWidth) x = (int32_t)((int64_t)x * (int64_t)fWidth / (int64_t)fCurSpaceW);
	if (fCurSpaceH && fCurSpaceH != fHeight) y = (int32_t)((int64_t)y * (int64_t)fHeight / (int64_t)fCurSpaceH);
	const bool show = gHwCursor && fCurHave && fCurVisible && !fCurParked && !fBlanked &&
	                  x > -(int32_t)kCurDim && y > -(int32_t)kCurDim && x < (int32_t)fWidth && y < (int32_t)fHeight;
	const uint32_t ctl = show ? MCURSOR_MODE_256_ARGB_AX : 0;
	if (fUma && (show || fCurCtl)) psrNotifyActivity();
	if (show && !fCurWm) {
		// level 0 like the GOP programmed plane 1 (lines 3, deeper levels, transition and SAGV off); 16 blocks of the
		// cursor's 32 hold 8 lines of a 1 KB-per-line cursor
		wr(CUR_WM(p, 0), CUR_WM_EN | 4u << 14 | 16u);
		wr(CUR_BUF_CFG(p), (fCurDdb + kCurDdbBlocks - 1) << 16 | fCurDdb);
		fCurWm = true;
	}
	if (!show && !fCurCtl) return;   // off and staying off
	uint32_t pos = 0;
	if (x < 0) { pos |= CURSOR_POS_X_SIGN; x = -x; }
	if (y < 0) { pos |= CURSOR_POS_Y_SIGN; y = -y; }
	pos |= ((uint32_t)y & 0x7FFF) << 16 | ((uint32_t)x & 0x7FFF);
	if (ctl != fCurCtl) { wr(CUR_FBC_CTL(p), 0); wr(CURCNTR(p), ctl); fCurCtl = ctl; }
	wr(CURPOS(p), pos);
	wr(CURBASE(p), kCurGgtt);
	if (fVrrOn) push(9);
}

IOReturn IntelXeFramebuffer::setCursorImage(void *cursorImage)
{
	if (!fCurReady || !gHwCursor) {
		if (fCurLock) { IOSimpleLockLock(fCurLock); fCurHave = false; cursorWriteLocked(); IOSimpleLockUnlock(fCurLock); }
		return kIOReturnUnsupported;
	}
	if (!fCurImgLock || !fCurLock) return kIOReturnUnsupported;
	IOLockLock(fCurImgLock);
	if (fStopping || !fCurReady) { IOLockUnlock(fCurImgLock); return kIOReturnNotReady; }
	IOHardwareCursorDescriptor d;
	IOHardwareCursorInfo ci;
	cursorBufferUpgrade();
	// cursorImage is a frame index. Frame zero is valid.
	const bool ok = xefbmode::cursor(d, ci, fCurSrc, kCurBytes, fCurSpaceW, fCurSpaceH, fWidth, fHeight) &&
	                convertCursorImage(cursorImage, &d, &ci) && ci.cursorWidth && ci.cursorHeight &&
	                ci.cursorWidth <= d.width && ci.cursorHeight <= d.height;
	if (ok) { fCurSrcW = ci.cursorWidth; fCurSrcH = ci.cursorHeight; cursorRender(); }
	else fCurSrcW = fCurSrcH = 0;
	IOSimpleLockLock(fCurLock);
	fCurHave = ok;
	cursorWriteLocked();
	IOSimpleLockUnlock(fCurLock);
	IOLockUnlock(fCurImgLock);
	if (fCurImages++ < 4) FBLOG("cursor image %u: %s %ux%u (hot %u,%u)", fCurImages, ok ? "hardware" : "declined", (unsigned)ci.cursorWidth,
	                            (unsigned)ci.cursorHeight, (unsigned)ci.cursorHotSpotX, (unsigned)ci.cursorHotSpotY);
	return ok ? kIOReturnSuccess : kIOReturnUnsupported;
}

IOReturn IntelXeFramebuffer::setCursorState(SInt32 x, SInt32 y, bool visible)
{
	if (!fCurReady || !fCurLock) return kIOReturnUnsupported;
	IOSimpleLockLock(fCurLock);
	fCurX = x; fCurY = y; fCurVisible = visible; fCurMoves++;
	cursorWriteLocked();
	IOSimpleLockUnlock(fCurLock);
	return gHwCursor ? kIOReturnSuccess : kIOReturnUnsupported;
}

// ---- macOS Adaptive-Sync: programmable timings (v4) ----------------------------------------------------------------
// CoreDisplay (macOS 15 x86) marks a display adaptive-sync capable when its preference enableAdaptiveSync is on (the
// default), the EDID says DisplayPort + continuous frequency, and the framebuffer's IOFBTimingRange has
// supportedSyncFlags bit 0x10 (IODisplayInstallTimings). It then installs each EDID timing twice through
// IOFBInstallMode/InstallTimingImpl: fixed, and "variable" with verticalBlankingExtension = the lines up to the lowest
// rate; the mode id is in detailedInfo.v2.__reservedA[0]. Apple's Intel framebuffer validates the extension
// (validateDetailedTiming) and enables VRR when such a timing is set (hwSetMode -> hwEnableVRR); this does the same.
#include "IntelXeTimingCheck.h"

const char *IntelXeFramebuffer::progCheckHdr(const IODetailedTimingInformationV2 &t) const
{
	if (!fHdrReady) return progCheck(t);
	const uint32_t linkRateKhz = (fRxValid & 1u) ? (uint32_t)fRx[0] * 27000u : 0u;
	const uint32_t linkLanes = (fRxValid & 2u) ? (uint32_t)(fRx[1] & 31u) : 0u;
	const xetiming::Config cfg = {
		fUma, fScalerPublished, fVrrAllowed, fVrrCapable,
		fNativeRange, fHomeOwned,
		fWidth, fHeight, fHT, fVT, fVrrMinHz, fVrrMaxHz,
		fPclk, fPclkMax, linkRateKhz, linkLanes
	};
	return xetiming::progCheck(cfg, t, true);
}

// IOFBScalerInfo: CoreDisplay installs scaled timings (the HiDPI modes of a display override's scale-resolutions) only
// with it (IOGraphicsLib IOFBInstallScaledModes, IOFBInstallScaledResolution). Downscaling only, up to the scaler's
// source limit and the home surface; the upscaled sizes are the driver's own modes.
void IntelXeFramebuffer::publishScalerInfo()
{
	fScalerPublished = false;
	if (!fUma && !gHidpi) { removeProperty(kIOFBScalerInfoKey); return; }   // opt-in: intelxefb-hidpi=1
	if (!fScaling || fHomeOwned < 0 || !fCdclkKhz) { removeProperty(kIOFBScalerInfoKey); FBLOG("scaler: no HiDPI modes (scaling %d, home %d, cdclk %u)", (int)fScaling, fHomeOwned, fCdclkKhz); return; }
	IODisplayScalerInformation si; bzero(&si, sizeof si);
	si.scalerFeatures = xefbmode::scalerFeatures(fUma);
	si.maxHorizontalPixels = kScalerMaxW; si.maxVerticalPixels = kScalerMaxH;
	if (OSData *d = OSData::withBytes(&si, sizeof si)) { setProperty(kIOFBScalerInfoKey, d); d->release(); fScalerPublished = true; }
	FBLOG("scaler: IOFBScalerInfo published (%s, up to %ux%u)", fUma ? "up+downscale" : "downscale", kScalerMaxW, kScalerMaxH);
}

// The HiDPI home surface: a zeroed display buffer from IntelXe.kext inside the BAR2 window, mapped write-combined and at
// kHomeGgtt. Kept once allocated (the plane may still scan it until the next vblank after a mode change); freed at stop.
bool IntelXeFramebuffer::homeBigAlloc()
{
	if (fUma) return fUmaHome ? fHomeMap != nullptr : (fHomeOwned == 1 && systemAlloc(kHomeGgtt, kHomeMax, fUmaHome, fHomeMap));
	if (fHomeBo) return true;
	if (fHomeOwned < 0) return false;
	IOService *b = intelxe();
	const OSSymbol *sym = OSSymbol::withCString("intelxeDispVramAlloc");
	struct { uint32_t version, flags; uint64_t size, dpa; void *cookie; } r = { 1, 1, kHomeMax, 0, nullptr };   // IntelXeDispVram, zeroed
	const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
	if (sym) sym->release();
	if (rr != kIOReturnSuccess || !r.cookie) { FBLOG("hidpi: no display buffer from IntelXe.kext (0x%x)", (unsigned)rr); return false; }
	IOMemoryMap *m = nullptr;
	if ((r.dpa & 0xFFF) == 0 && r.dpa + kHomeMax <= fBarLen)
		if (IODeviceMemory *d = IODeviceMemory::withRange(fBarBase + (IOPhysicalAddress)r.dpa, kHomeMax)) { m = d->map(kIOMapWriteCombineCache); d->release(); }
	if (!m) {
		FBLOG("hidpi: display buffer at VRAM 0x%llx not mappable through BAR2 -- returned", r.dpa);
		if (const OSSymbol *f = OSSymbol::withCString("intelxeDispVramFree")) { b->callPlatformFunction(f, false, r.cookie, nullptr, nullptr, nullptr); f->release(); }
		return false;
	}
	for (uint32_t off = 0; off < kHomeMax; off += 0x1000) pteW(kHomeGgtt + off, (r.dpa + off) | fPteFlags);
	(void)pte(kHomeGgtt + kHomeMax - 0x1000);
	fHomeBo = r.cookie; fHomeDpa = r.dpa; fHomeMap = m;
	FBLOG("hidpi: home surface %u KB at GGTT 0x%x -> VRAM 0x%llx", kHomeMax >> 10, kHomeGgtt, r.dpa);
	return true;
}

// At stop, after the plane went back to the firmware's surface: GGTT window cleared, the buffer returned.
void IntelXeFramebuffer::homeBigFree()
{
	if (fUma) { fHomeBig = false; OSSafeReleaseNULL(fHomeMap); systemFree(fUmaHome, kHomeGgtt); return; }
	if (!fHomeBo) return;
	fHomeBig = false;
	for (uint32_t off = 0; off < kHomeMax; off += 0x1000) pteW(kHomeGgtt + off, 0);
	OSSafeReleaseNULL(fHomeMap);
	if (IOService *b = intelxe())
		if (const OSSymbol *f = OSSymbol::withCString("intelxeDispVramFree")) { b->callPlatformFunction(f, false, fHomeBo, nullptr, nullptr, nullptr); f->release(); }
	fHomeBo = nullptr; fHomeDpa = 0;
}

IOReturn IntelXeFramebuffer::validateDetailedTiming(void *description, IOByteCount size)
{
	IODetailedTimingInformationV2 *t = nullptr;
	if (description && size == sizeof(IOFBDisplayModeDescription)) t = &((IOFBDisplayModeDescription *)description)->timingInfo.detailedInfo.v2;
	else if (description && size == sizeof(IODetailedTimingInformationV2)) t = (IODetailedTimingInformationV2 *)description;
	static uint32_t sizesLogged;
	if (!t) { if (sizesLogged++ < 4) FBLOG("validateDetailedTiming: unknown description size %llu", (unsigned long long)size); return kIOReturnBadArgument; }
	if (!fRangePublished) return kIOReturnUnsupported;
	const char *why = progCheckHdr(*t);
	const uint32_t vt = t->verticalActive + t->verticalBlanking;
	if (why) {
		if (fProgRejects++ < 32) FBLOG("timing %ux%u total %ux%u %llu kHz ext %u: refused (%s)", (unsigned)t->horizontalActive,
		                               (unsigned)t->verticalActive, (unsigned)(t->horizontalActive + t->horizontalBlanking), vt,
		                               (unsigned long long)(t->pixelClock / 1000), (unsigned)t->verticalBlankingExtension, why);
		return kIOReturnUnsupportedMode;
	}
	t->minPixelClock = t->maxPixelClock = t->pixelClock;   // exactly what the M/N will give
	// The mode information goes back with the timing, as IONDRVFramebuffer::validateDetailedTiming does it
	// (getResInfoForDetailed): CoreDisplay's IOFBDriverPreflight copies nominalWidth/Height and maxDepthIndex from the
	// answer into the mode it installs. Left as sent (0 x 0), the installed modes reached IOFBConfig without a size
	// and WindowServer's mode list dropped them, the variable one with them (v10b, 2026-10-29).
	if (size == sizeof(IOFBDisplayModeDescription)) {
		IODisplayModeInformation &info = ((IOFBDisplayModeDescription *)description)->info;
		const bool scaled = t->horizontalScaled && t->verticalScaled;
		info.nominalWidth = scaled ? t->horizontalScaled : t->horizontalActive;
		info.nominalHeight = scaled ? t->verticalScaled : t->verticalActive;
		uint16_t wMm, hMm;
		if (fUma && intelxeuma::edidImageMm(fEdid, fEdidLen, wMm, hMm)) {
			info.imageWidth = wMm;
			info.imageHeight = hMm;
		}
		info.maxDepthIndex = tenAvailable() ? 1 : 0;
		const bool diffScaled = scaled && (t->horizontalScaled != t->horizontalActive || t->verticalScaled != t->verticalActive);
		info.flags |= xefbmode::displayModeFlags(true, false, false,
		    xefbmode::modeAccelBacked(fUma && fInternalPanel, diffScaled, false));
		info.refreshRate = (uint32_t)((t->pixelClock << 16) / ((uint64_t)(t->horizontalActive + t->horizontalBlanking) * vt));
	}
	static uint32_t okLogged;
	if (okLogged++ < 16) FBLOG("timing %ux%u vtotal %u %llu kHz ext %u: accepted", (unsigned)t->horizontalActive, (unsigned)t->verticalActive,
	                           vt, (unsigned long long)(t->pixelClock / 1000), (unsigned)t->verticalBlankingExtension);
	return kIOReturnSuccess;
}

IOReturn IntelXeFramebuffer::setDetailedTimings(OSArray *array)
{
	int n = 0;
	for (unsigned i = 0; array && i < array->getCount() && n < kMaxProg; i++) {
		OSData *d = OSDynamicCast(OSData, array->getObject(i));
		if (!d || d->getLength() < sizeof(IODetailedTimingInformationV2)) continue;
		IODetailedTimingInformationV2 t;
		bcopy(d->getBytesNoCopy(), &t, sizeof t);
		const IODisplayModeID id = (IODisplayModeID)t.__reservedA[0];
		if ((uint32_t)id < (uint32_t)kDriverModeIdLimit || progCheckHdr(t)) continue;   // CoreDisplay's ids are 0x80000000 and up
		fProg[n].id = id; fProg[n].t = t; n++;
	}
	fNumProg = n;
	FBLOG("detailed timings: %d of %u installed", n, array ? array->getCount() : 0);
	return kIOReturnSuccess;
}

// Caller holds dispLock, VRR off. Data and link M scale with the pixel clock (same link, lanes and bpp, so the
// firmware's N, TU and overhead stay); the line time watermark follows (hsw_linetime_wm, rounded up as the GOP does).
void IntelXeFramebuffer::programPixelClock(uint64_t pclk)
{
	if (!pclk || !fPclk || pclk == fPclkCur || fPipe < 0) return;
	const int t = fPipe;
	if (pclk == fPclk) {
		wr(TRANS_DATA_M1(t), fDataMBoot); wr(TRANS_DATA_N1(t), fDataNBoot);
		wr(TRANS_LINK_M1(t), fLinkMBoot); wr(TRANS_LINK_N1(t), fLinkNBoot);
		wr(WM_LINETIME(t), fLinetimeBoot);
	} else {
		const uint64_t dm = (uint64_t)(fDataMBoot & 0xFFFFFFu) * pclk / fPclk, lm = (uint64_t)fLinkMBoot * pclk / fPclk;
		if (dm >= fDataNBoot || lm > 0xFFFFFF) { FBLOG("pixel clock %llu kHz does not fit the link", pclk / 1000); return; }
		wr(TRANS_DATA_M1(t), (fDataMBoot & ~0xFFFFFFu) | (uint32_t)dm); wr(TRANS_DATA_N1(t), fDataNBoot);
		wr(TRANS_LINK_M1(t), (uint32_t)lm); wr(TRANS_LINK_N1(t), fLinkNBoot);
		const uint64_t khz = pclk / 1000;
		uint32_t lt = (uint32_t)(((uint64_t)fHT * 8000 + khz - 1) / khz);
		if (lt > 0x1FF) lt = 0x1FF;
		wr(WM_LINETIME(t), (rd(WM_LINETIME(t)) & ~0x1FFu) | lt);
	}
	fPclkCur = pclk;
	if (fModeVT) fFrameNs = (uint64_t)fHT * fModeVT * 1000000000ull / fPclkCur;
	publishFlipWait();
	FBLOG("pixel clock %llu kHz (M/N %s)", pclk / 1000, pclk == fPclk ? "the firmware's" : "scaled");
}

// nullmoth's NVRMTiming for NMXAGDC's link answer, and the flip wait, for the mode now on the pipe
void IntelXeFramebuffer::publishTiming()
{
	if (fPipe < 0 || !fPclkCur || !fModeVT) return;
	const uint32_t ddi = rd(TRANS_DDI_FUNC_CTL(fPipe));
	const uint32_t mhz = (uint32_t)(fPclkCur * 1000 / ((uint64_t)fHT * fModeVT));
	uint32_t t[13] = { 0x4b350001u, (uint32_t)fPclkCur, fWidth, fHSS, fHSE, fHT, fHeight, fVSS, fVSE, fModeVT, mhz,
	                   (ddi >> 16) & 1, (ddi >> 17) & 1 };
	if (OSData *d = OSData::withBytes(t, sizeof t)) { setProperty("NVRMTiming", d); d->release(); }
	setProperty("IntelXeFBVRRModeExtension", (unsigned long long)fVrrModeExt, 32);
	publishFlipWait();
}

bool IntelXeFramebuffer::applyVrrLocked(const char *why, bool syncPsr)
{
	const bool want = vrrWanted() && fVrrCapable && fVrrAllowed;
	bool ok = true;
	if (want && !fVrrOn) ok = vrrEnableLocked();
	else if (!want && (fVrrOn || fRollback.pending)) ok = vrrDisableLocked(why);
	if (fUma && syncPsr) psrSyncLocked(why);
	return ok;
}

void IntelXeFramebuffer::publishTimingRange(bool on)
{
	if (!on || fPipe < 0 || !fPclk) { removeProperty(kIOFBTimingRangeKey); fRangePublished = false; return; }
	IODisplayTimingRangeV2 r; bzero(&r, sizeof r);
	r.version = kIOTimingRangeV2;
	// EDID timings carry 10 kHz steps: 0.5 % headroom (as progCheck allows) so the firmware's own timing, rounded up to
	// 706.25 MHz from the link's 706.249 MHz, is not above the range (CoreDisplay's CheckTimingWithRange)
	const uint64_t top = fPclkMax + fPclkMax / 200;   // the highest mode's clock (buildModes), not only the firmware's
	r.minPixelClock = fPclk / 8; r.maxPixelClock = top;
	// bit 0x10: adaptive sync (CoreDisplay tests it; Apple's Intel framebuffer sets it when the port supports VRR)
	r.supportedSyncFlags = kIORangeSupportsSeparateSyncs | ((fVrrCapable && fVrrAllowed) ? 0x10u : 0u);
	r.minFrameRate = fVrrMinHz ? fVrrMinHz : 24;
	r.maxFrameRate = (uint32_t)((fPclkMax * 1000 / ((uint64_t)fHT * fVT) + 999) / 1000);
	r.minLineRate = 1000; r.maxLineRate = (uint32_t)(top / fHT) + 1;
	r.maxHorizontalTotal = fHT; r.maxVerticalTotal = 8192;
	r.charSizeHorizontalActive = r.charSizeHorizontalBlanking = r.charSizeHorizontalSyncOffset = r.charSizeHorizontalSyncPulse = 1;
	r.charSizeVerticalActive = r.charSizeVerticalBlanking = r.charSizeVerticalSyncOffset = r.charSizeVerticalSyncPulse = 1;
	r.charSizeHorizontalBorderLeft = r.charSizeHorizontalBorderRight = r.charSizeVerticalBorderTop = r.charSizeVerticalBorderBottom = 1;
	r.charSizeHorizontalTotal = r.charSizeVerticalTotal = 1;
	// only what this pipe can run without a modeset: the firmware's active size and horizontal total. Syncs are not
	// pinned here (v9c): the pipe keeps the firmware's syncs whatever a timing says (progCheck), and an exact range let
	// CoreDisplay's CheckTimingWithRange drop the 180 Hz DisplayID timing over a one-off sync field ("fbRange_a", 03:39)
	r.minHorizontalActiveClocks = r.maxHorizontalActiveClocks = fWidth;
	r.minHorizontalBlankingClocks = r.maxHorizontalBlankingClocks = fHT - fWidth;
	r.minHorizontalSyncOffsetClocks = 0; r.maxHorizontalSyncOffsetClocks = fHT - fWidth;
	r.minHorizontalPulseWidthClocks = 0; r.maxHorizontalPulseWidthClocks = fHT - fWidth;
	r.minVerticalActiveClocks = r.maxVerticalActiveClocks = fHeight;
	r.minVerticalBlankingClocks = fVT - fHeight; r.maxVerticalBlankingClocks = 8192 - fHeight;
	r.minVerticalSyncOffsetClocks = 0; r.maxVerticalSyncOffsetClocks = 8192 - fHeight;
	r.minVerticalPulseWidthClocks = 0; r.maxVerticalPulseWidthClocks = 8192 - fHeight;
	// CoreDisplay counts "links" the DVI way: InstallTimingImpl sets numLinks = 2 on any timing above the 165 MHz
	// single-link crossover, and CheckTimingWithRange refuses numLinks > maxNumLinks (its check 0x23). With 1 here every
	// timing of this panel above 165 MHz (the 180 Hz one at 706.25 MHz) was refused as "fbRange_a" (v10, 2026-10-29).
	// DisplayPort has no second link: the pipe runs the same single DP link whatever numLinks says (progCheck ignores it).
	r.maxNumLinks = 2;
	r.minLink0PixelClock = (uint32_t)(fPclk / 8 / 1000); r.maxLink0PixelClock = (uint32_t)(top / 1000);
	r.minLink1PixelClock = r.minLink0PixelClock; r.maxLink1PixelClock = r.maxLink0PixelClock;
	r.supportedPixelEncoding = kIORangePixelEncodingRGB444; r.supportedBitsPerColorComponent = kIORangeBitsPerColorComponent8 | ((tenAvailable() || fHdrReady || fBpc10.active) ? kIORangeBitsPerColorComponent10 : 0);
	r.supportedColorimetryModes = kIORangeColorimetryNativeRGB | (fHdrReady ? 0x0004u : 0u);
	r.supportedDynamicRangeModes = kIORangeDynamicRangeSDR | (fHdrReady ? 0x0002u : 0u);
	if (OSData *d = OSData::withBytes(&r, sizeof r)) { setProperty(kIOFBTimingRangeKey, d); d->release(); }
	fRangePublished = true;
	FBLOG("IOFBTimingRange published: %ux%u, %llu-%llu kHz, %u-%u Hz, sync flags 0x%x", fWidth, fHeight, fPclk / 8000,
	      top / 1000, r.minFrameRate, r.maxFrameRate, r.supportedSyncFlags);
}

// The firmware may run a timing the EDID does not list (on the G5: the 165 Hz detailed timing's raster at the pixel
// clock of 180 Hz). CoreDisplay builds its modes, variable ones included, from EDID timings only, and installs one only
// if it passes the EDID's own range limits (InstallTiming -> CheckTimingWithRange). With VRR modes on, the EDID handed
// to IODisplay gets the firmware's timing: in place of the last CTA detailed timing when its clock fits a detailed
// timing descriptor (655.35 MHz), else as a DisplayID extension block with a Type I timing (CoreDisplay's
// InstallDisplayIDEXT; the G5's 706.25 MHz). The range-limits descriptor is widened to the firmware's line rate (the G5
// lists 267 kHz only; 706.25 MHz / 2650 is 266.5 kHz). Checksums fixed; the monitor is untouched; -intelxefb_noedidfix
// serves the EDID as read (2026-10-29 v9: before, the 180 Hz timing was never added and no EDID timing passed the
// range, so CoreDisplay installed nothing and Displays showed no "Variable").
static void edidSum(uint8_t *blk) { uint8_t s = 0; for (int i = 0; i < 127; i++) s = (uint8_t)(s + blk[i]); blk[127] = (uint8_t)(0x100 - s); }
void IntelXeFramebuffer::vrrModesInit()
{
	if (!gVrrModes) return;
	char dummy[8];
	if (fEdidLen >= 256 && fEdidLen + 128 <= kEdidMax && !intelxeBootArg("IntelXeFB", "-intelxefb_noedidfix", dummy, sizeof dummy)) {
		const uint8_t *b = fEdid + 54;
		auto B = [b](int k) -> uint32_t { return b[k]; };
		const uint32_t ha = B(2) | (B(4) >> 4) << 8, hb = B(3) | (B(4) & 15) << 8, va = B(5) | (B(7) >> 4) << 8, vb = B(6) | (B(7) & 15) << 8;
		const uint32_t ho = B(8) | ((B(11) >> 6) & 3) << 8, hw = B(9) | ((B(11) >> 4) & 3) << 8;
		const uint32_t vo = (B(10) >> 4) | ((B(11) >> 2) & 3) << 4, vw = (B(10) & 15) | (B(11) & 3) << 4;
		const uint32_t pc = (B(0) | B(1) << 8), want = (uint32_t)((fPclk + 5000) / 10000);
		const bool same = pc && ha == fWidth && va == fHeight && ha + hb == fHT && va + vb == fVT && ho == fHSS - fWidth &&
		                  hw == fHSE - fHSS && vo == fVSS - fHeight && vw == fVSE - fVSS;
		bcopy(fEdid, fEdidOut, fEdidLen);
		fEdidOutLen = fEdidLen;
		bool changed = false;
		// v10m: the firmware's timing among the EDID's own (the G5 lists it in its DisplayID block, which v10l never read)
		bool listed = false;
		for (int i = 0; fEdidParse && i < fEdidParse->count; i++) {
			const intelxeedid::Mode &m = fEdidParse->modes[i];
			if ((uint32_t)m.hdisplay == fWidth && (uint32_t)m.vdisplay == fHeight && (uint32_t)m.htotal == fHT &&
			    (uint32_t)m.vtotal == fVT && (uint32_t)(m.hsync_start - m.hdisplay) == fHSS - fWidth && m.clock / 10 == (int)want)
				listed = true;
		}
		if (pc == want && same) {
			// the preferred timing already is the firmware's
		} else if (listed) {
			FBLOG("edid: the firmware's timing %ux%u at %u0 kHz is in the EDID already (%s): nothing added", fWidth, fHeight, want,
			      fEdidParse->hasDisplayId ? "DisplayID" : "a detailed timing");
		} else if (want <= 0xFFFF && fEdid[128] == 0x02 && fEdid[130] >= 4) {
			uint32_t last = 0;
			for (uint32_t o = 128u + fEdid[130]; o + 18 <= 255 && (fEdid[o] | fEdid[o + 1]); o += 18) last = o;
			if (last) {
				bcopy(b, fEdidOut + last, 18);
				fEdidOut[last] = (uint8_t)want; fEdidOut[last + 1] = (uint8_t)(want >> 8);
				// the raster is the firmware's even when the preferred timing's is not
				const uint32_t hbk = fHT - fWidth, vbk = fVT - fHeight, hso = fHSS - fWidth, hsw = fHSE - fHSS;
				const uint32_t vso = fVSS - fHeight, vsw = fVSE - fVSS;
				uint8_t *d = fEdidOut + last;
				d[2] = (uint8_t)fWidth; d[3] = (uint8_t)hbk; d[4] = (uint8_t)((fWidth >> 8) << 4 | (hbk >> 8));
				d[5] = (uint8_t)fHeight; d[6] = (uint8_t)vbk; d[7] = (uint8_t)((fHeight >> 8) << 4 | (vbk >> 8));
				d[8] = (uint8_t)hso; d[9] = (uint8_t)hsw; d[10] = (uint8_t)((vso & 15) << 4 | (vsw & 15));
				d[11] = (uint8_t)(((hso >> 8) & 3) << 6 | ((hsw >> 8) & 3) << 4 | ((vso >> 4) & 3) << 2 | ((vsw >> 4) & 3));
				edidSum(fEdidOut + 128);
				changed = true;
				FBLOG("edid: firmware timing %ux%u at %u0 kHz in the CTA block (slot %u) for CoreDisplay", fWidth, fHeight, want, last - 128);
			}
		} else if (want > 0xFFFF && want <= 0x1000000) {
			// DisplayID 1.3 extension: section header (version, length, product type, extension count), a Type I
			// detailed timing block (tag 0x03, 20-byte descriptor, every field stored minus 1), section checksum
			const uint32_t ddi = rd(TRANS_DDI_FUNC_CTL(fPipe));
			uint8_t *x = fEdidOut + fEdidLen;
			bzero(x, 128);
			x[0] = 0x70; x[1] = 0x13; x[2] = 23; x[3] = 0x00; x[4] = 0;
			uint8_t *t = x + 5;
			t[0] = 0x03; t[1] = 0x00; t[2] = 20;
			uint8_t *dsc = t + 3;
			auto w16 = [](uint8_t *q, uint32_t v) { q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); };
			const uint32_t c = want - 1;
			dsc[0] = (uint8_t)c; dsc[1] = (uint8_t)(c >> 8); dsc[2] = (uint8_t)(c >> 16);
			dsc[3] = 0x80 | 0x04;   // preferred, 16:9
			w16(dsc + 4, fWidth - 1); w16(dsc + 6, fHT - fWidth - 1);
			w16(dsc + 8, (fHSS - fWidth - 1) | (((ddi >> 16) & 1) << 15)); w16(dsc + 10, fHSE - fHSS - 1);
			w16(dsc + 12, fHeight - 1); w16(dsc + 14, fVT - fHeight - 1);
			w16(dsc + 16, (fVSS - fHeight - 1) | (((ddi >> 17) & 1) << 15)); w16(dsc + 18, fVSE - fVSS - 1);
			uint8_t sum = 0;
			for (int i = 1; i < 5 + 23; i++) sum = (uint8_t)(sum + x[i]);
			x[5 + 23] = (uint8_t)(0x100 - sum);
			edidSum(x);
			fEdidOutLen = fEdidLen + 128;
			fEdidOut[126] = (uint8_t)(fEdidOutLen / 128 - 1);
			changed = true;
			FBLOG("edid: firmware timing %ux%u at %u0 kHz as a DisplayID extension (block %u) for CoreDisplay", fWidth, fHeight, want, fEdidLen / 128);
		}
		// HiDPI (opt-in): the downscale multiplies the pipe's pixel rate, and the display clock caps it (progCheck), so the
		// firmware's 165/180 Hz timings take no HiDPI mode. CoreDisplay derives scaled timings only from the EDID's, so
		// the firmware's raster at lower pixel clocks (100, 75, 60 Hz: the same totals, M/N only) goes in as one more
		// DisplayID extension of Type I timings. Without intelxefb-hidpi nothing here changes.
		uint32_t lowestHz = 0;
		if (gHidpi && fEdidOutLen + 128 <= kEdidMax && fEdidOutLen >= 128) {
			static const uint32_t kLowHz[] = { 100, 75, 60 };
			const uint32_t ddi = rd(TRANS_DDI_FUNC_CTL(fPipe));
			uint8_t *x = fEdidOut + fEdidOutLen;
			bzero(x, 128);
			uint32_t nd = 0;
			auto w16 = [](uint8_t *q, uint32_t v) { q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); };
			for (uint32_t hz : kLowHz) {
				const uint64_t lowPc = (uint64_t)fHT * fVT * hz;
				if (lowPc >= fPclk || lowPc < fPclk / 8) continue;
				const uint32_t c = (uint32_t)((lowPc + 5000) / 10000) - 1;
				uint8_t *dsc = x + 8 + nd * 20;
				dsc[0] = (uint8_t)c; dsc[1] = (uint8_t)(c >> 8); dsc[2] = (uint8_t)(c >> 16);
				dsc[3] = 0x04;   // 16:9, not preferred
				w16(dsc + 4, fWidth - 1); w16(dsc + 6, fHT - fWidth - 1);
				w16(dsc + 8, (fHSS - fWidth - 1) | (((ddi >> 16) & 1) << 15)); w16(dsc + 10, fHSE - fHSS - 1);
				w16(dsc + 12, fHeight - 1); w16(dsc + 14, fVT - fHeight - 1);
				w16(dsc + 16, (fVSS - fHeight - 1) | (((ddi >> 17) & 1) << 15)); w16(dsc + 18, fVSE - fVSS - 1);
				nd++; lowestHz = hz;
			}
			if (nd) {
				const uint32_t payload = 3 + 20 * nd;
				x[0] = 0x70; x[1] = 0x13; x[2] = (uint8_t)payload; x[3] = 0x00; x[4] = 0;
				x[5] = 0x03; x[6] = 0x00; x[7] = (uint8_t)(20 * nd);
				uint8_t sum = 0;
				for (uint32_t i = 1; i < 5 + payload; i++) sum = (uint8_t)(sum + x[i]);
				x[5 + payload] = (uint8_t)(0x100 - sum);
				edidSum(x);
				fEdidOutLen += 128;
				fEdidOut[126] = (uint8_t)(fEdidOutLen / 128 - 1);
				changed = true;
				FBLOG("edid: HiDPI: %u lower-clock timings on the firmware's raster (down to %u Hz) as a DisplayID extension", nd, lowestHz);
			}
		}
		// the range limits descriptor (tag 0xFD) in the base block must take the firmware's line and frame rates
		for (int o = 54; o <= 108; o += 18) {
			uint8_t *d = fEdidOut + o;
			if (d[0] || d[1] || d[2] || d[3] != 0xFD) continue;
			const uint32_t lineK = (uint32_t)(fPclk / fHT / 1000), lineTopK = (uint32_t)(fPclkMax / fHT / 1000);   // kHz, rounded down
			uint32_t minH = d[7] + ((d[4] & 0x04) ? 255 : 0), maxH = d[8] + ((d[4] & 0x08) ? 255 : 0);
			const uint32_t lineLowK = lowestHz ? fVT * lowestHz / 1000 : lineK;   // the HiDPI timings' lowest line rate
			const uint32_t want0 = lineLowK > 1 ? lineLowK - 1 : lineLowK, want1 = lineTopK + 2;
			if (minH > want0 || maxH < want1) {
				if (minH > want0) minH = want0;
				if (maxH < want1) maxH = want1;
				d[4] &= (uint8_t)~0x0C;
				if (minH > 255) { d[4] |= 0x04; d[7] = (uint8_t)(minH - 255); } else d[7] = (uint8_t)minH;
				if (maxH > 255) { d[4] |= 0x08; d[8] = (uint8_t)(maxH - 255); } else d[8] = (uint8_t)maxH;
				if (d[9] * 10u < (uint32_t)(fPclkMax / 1000000) + 1) d[9] = (uint8_t)((fPclkMax / 1000000 + 10) / 10);
				changed = true;
				FBLOG("edid: range limits widened to %u-%u kHz for the firmware's %u kHz line rate", minH, maxH, lineK);
			}
			break;
		}
		if (changed) { edidSum(fEdidOut); fEdidAug = true; }
		else FBLOG("edid: served as read (the firmware's timing is the preferred one and inside the range limits)");
	}
	publishTimingRange(true);
}

// ---- system sleep (phase F) -----------------------------------------------------------------------------------
// The display core registers Linux brings up before any modeset (icl_display_core_init for display 14 / xe2_hpd:
// DC off, PCH reset handshake, power well 1 and the wells in use, CDCLK, DBUF slices, MBUS, BW_BUDDY, CHICKEN_MISC_2),
// then plane 1's DDB and watermarks. Saved before sleep, written back in this order after a wake that lost them
// (the GOP's values: no DMC here, DC states stay off). Pipe-relative entries are marked with bit 0 of the flags.
namespace {
struct CoreReg { uint32_t off; uint8_t pipe, wait; };   // wait: 1 power well pairs (state = request >> 1), 2 PLL lock, 3 DBUF state, 4 PMDEMAND
const CoreReg kCoreRegs[] = {
	{ 0x45504, 0, 0 },   // DC_STATE_EN
	{ 0x46408, 0, 0 },   // HSW_NDE_RSTWRN_OPT (PCH reset handshake)
	{ 0x45400, 0, 1 }, { 0x45404, 0, 1 },   // HSW_PWR_WELL_CTL1 (BIOS) / CTL2 (driver)
	{ 0x46070, 0, 2 },   // BXT_DE_PLL_ENABLE: CDCLK PLL ratio + enable
	{ 0x46008, 0, 0 }, { 0x46000, 0, 0 },   // CDCLK_SQUASH_CTL, CDCLK_CTL
	{ 0x45230, 0, 0 }, { 0x45234, 0, 4 },   // PMDEMAND request dwords (REQ_ENABLE on the second)
	{ 0x45008, 0, 3 }, { 0x44FE8, 0, 3 }, { 0x44300, 0, 3 }, { 0x44304, 0, 3 },   // DBUF_CTL_S0-3
	{ 0x45038, 0, 0 }, { 0x45048, 0, 0 }, { 0x4504C, 0, 0 }, { 0x4438C, 0, 0 },   // MBUS_ABOX0-2_CTL, MBUS_CTL
	{ 0x7003C, 1, 0 },   // PIPE_MBUS_DBOX_CTL
	{ 0x45130, 0, 0 }, { 0x45134, 0, 0 }, { 0x45140, 0, 0 }, { 0x45144, 0, 0 },   // BW_BUDDY0/1 CTL, PAGE_MASK
	{ 0x42084, 0, 0 },   // CHICKEN_MISC_2 (BMG_DARB_HALF_BLK_END_BURST)
	{ 0x7027C, 1, 0 },   // PLANE_BUF_CFG_1 (DDB)
	{ 0x70240, 1, 0 }, { 0x70244, 1, 0 }, { 0x70248, 1, 0 }, { 0x7024C, 1, 0 }, { 0x70250, 1, 0 }, { 0x70254, 1, 0 },
	{ 0x70258, 1, 0 }, { 0x7025C, 1, 0 }, { 0x70268, 1, 0 },   // PLANE_WM_1 levels 0-5, SAGV, SAGV_TRANS, TRANS
};
constexpr int kNumCoreRegs = (int)(sizeof kCoreRegs / sizeof kCoreRegs[0]);
static_assert(kNumCoreRegs <= 48, "core register table");
}

void IntelXeFramebuffer::coreSaveRestore(bool restore)
{
	if (fUma) return;
	if (fPipe < 0 || !fRegs) return;
	for (int i = 0; i < kNumCoreRegs; i++) {
		const uint32_t off = kCoreRegs[i].off + (kCoreRegs[i].pipe ? (uint32_t)fPipe * 0x1000u : 0u);
		if (!restore) { fCoreSaved[i] = rd(off); continue; }
		const uint32_t v = fCoreSaved[i];
		switch (kCoreRegs[i].wait) {
		case 4: wr(off, v | (1u << 31)); for (int t = 0; t < 100 && (rd(off) & (1u << 31)); t++) IODelay(100); break;
		default: wr(off, v); break;
		}
		const uint32_t want = kCoreRegs[i].wait == 1 ? (v & 0xAAAAAAAAu) >> 1 : kCoreRegs[i].wait == 2 ? (v & (1u << 31) ? 1u << 30 : 0u)
		                    : kCoreRegs[i].wait == 3 ? (v & (1u << 31) ? 1u << 30 : 0u) : 0u;
		if (want) {
			int t = 0;
			for (; t < 200 && (rd(off) & want) != want; t++) IODelay(50);
			if ((rd(off) & want) != want) FBLOG("resume: 0x%x = 0x%08x did not reach 0x%08x", off, rd(off), want);
		}
	}
	if (!restore) fCoreSavedOk = true;
}

// icl_plane_update_noarm's remaining writes for plane 1 scanning a linear XRGB8888 buffer: skl_plane_keyval/keymsk/keymax
// (no colour key: 0), PLANE_OFFSET (x = y = 0), PLANE_CUS_CTL (plane 1 is an HDR plane; no planar YUV: 0) and
// PLANE_COLOR_CTL (glk_plane_color_ctl). The GOP leaves exactly these, so before v10g nothing wrote them; system sleep
// resets them. Armed by the next PLANE_SURF write (programMode, a flip, IntelXeLink planesOn).
void IntelXeFramebuffer::planeNoarm(int p)
{
	if (p < 0 || !fRegs) return;
	wr(PLANE_KEYVAL(p), 0);
	wr(PLANE_KEYMSK(p), 0);
	wr(PLANE_KEYMAX(p), 0);
	wr(PLANE_OFFSET(p), 0);
	wr(PLANE_CUS_CTL(p), 0);
	wr(PLANE_COLOR_CTL(p), kPlaneColorCtl);
}

// The pipe colour state before the sleep: PIPE_CSC_MODE, the pipe CSC and the bottom colour (the GOP's values; Linux
// computes them from the CRTC state, csc_mode 0 for an RGB output without a CTM, but this board's firmware sets bit 29
// of PIPE_CSC_MODE, which Linux does not define, so the value is kept as found rather than rewritten).
void IntelXeFramebuffer::pipeColorSave()
{
	if (fPipe < 0 || !fRegs) return;
	if (fCtmAllowed) { fBottomSaved = rd(SKL_BOTTOM_COLOR(fPipe)); return; }
	fCscModeSaved = rd(PIPE_CSC_MODE(fPipe));
	for (int i = 0; i < kNumCscRegs; i++) fCscSaved[i] = rd(kCscRegs[i] + (uint32_t)fPipe * 0x100u);
	fBottomSaved = rd(SKL_BOTTOM_COLOR(fPipe));
	fColorSavedOk = true;
}

// icl_color_commit_noarm/_arm after a wake: the CSC coefficients and offsets (icl_load_csc_matrix), then
// SKL_BOTTOM_COLOR, GAMMA_MODE (loadGammaLocked: the 10-bit LUT NMXAccel loaded, or the firmware's GAMMA_MODE when it
// is off) and PIPE_CSC_MODE, all latched at the next start of vblank. Caller holds dispLock.
void IntelXeFramebuffer::pipeColorCommit()
{
	if (fPipe < 0 || !fRegs || !fColorSavedOk) return;
	if (fCtmAllowed) stageCtm();
	else for (int i = 0; i < kNumCscRegs; i++) wr(kCscRegs[i] + (uint32_t)fPipe * 0x100u, fCscSaved[i]);
	wr(SKL_BOTTOM_COLOR(fPipe), fBottomSaved);
	if (fHdrReady && fDegammaLut.enabled) loadDegammaLocked();
	loadGammaLocked();
	wr(PIPE_CSC_MODE(fPipe), xectm::mode(fCscModeSaved, fCtm));
	panelDither();
}

// The GGTT PTEs of IntelXeFB's own ranges: the firmware surface (contiguous at its DPA), the bound scan-out slots, the
// cursor. IntelXe.kext writes only its own mappings back after resume.
void IntelXeFramebuffer::rewritePtes()
{
	const uint64_t len = (uint64_t)fRowBytes * fHeight;
	for (uint64_t off = 0; off < len; off += 0x1000) pteW(fSurf + (uint32_t)off, (fDpa + off) | fPteFlags);
	for (int i = 0; i < kSlots; i++) if (fSlot[i].used && !fSlot[i].quarantined) slotPtes(fSlot[i], kSlotGgtt + (uint32_t)i * kSlotSpan);
	if (!fUma && fCurReady) for (uint32_t off = 0; off < kCurBytes; off += 0x1000) pteW(kCurGgtt + off, (fCurDpa + off) | fPteFlags);
	if (!fUma && fHomeBo) for (uint32_t off = 0; off < kHomeMax; off += 0x1000) pteW(kHomeGgtt + off, (fHomeDpa + off) | fPteFlags);
	(void)pte(fSurf);
	if (fUma) {
		if (!systemMap()) {
			fTile4Faulted = true;
			setProperty("IntelXeFBTile4Scanout", kOSBooleanFalse);
			FBLOG("eDP: resume GGTT invalidate failed");
		}
	}
}

// IOPower on FLMH puts both services under GFX0. Either PMHaltWorker can
// arrive first. This mutex only joins those two terminal entries and stop,
// never an IOGraphics gate, a rendering client or the IRQ handler.
void IntelXeFramebuffer::shutdownDisplay()
{
	if (!fUma || !fHaltLock) return;
	IOLockLock(fHaltLock);
	if (fStopping) { IOLockUnlock(fHaltLock); return; }
	Pend pending{};
	bool powered = false;
	auto drain = [&] {
		dispLock();
		// No new arm, unmap, wake replay or delayed enter beyond this point.
		// The worker either owns a completion already or leaves it for us.
		IOSimpleLockLock(fFlipLock);
		fStopping = true;
		fVblWake.close();
		pending = fPend;
		fPend = {};
		IOSimpleLockUnlock(fFlipLock);
		if (fResumeCall) thread_call_cancel(fResumeCall);
		if (fPmGuardCall) thread_call_cancel(fPmGuardCall);
		if (fVblTimer) thread_call_cancel(fVblTimer);
		// cancel_wait is private on 25G342. Let an in-flight callback
		// finish outside both locks, bounded even if a client stalls.
		uint64_t deadline;
		clock_interval_to_deadline(25, kMillisecondScale, &deadline);
		bool idle;
		do {
			IOSimpleLockLock(fFlipLock);
			idle = !fVblWake.active;
			IOSimpleLockUnlock(fFlipLock);
			if (idle || mach_absolute_time() >= deadline) break;
			IOLockSleepDeadline(fDispLock, &fVblWake, deadline, THREAD_UNINT);
		} while (true);
		XeSleepDiag::Sample sample{};
		powered = fRegs && (unsigned)fPipe < 4 && !fSysSuspended && !fRestorePending && !fDpmsDown &&
		          XeSleepDiag::accessible(fPCI, sample);
		dispUnlock();
		// Wait for the provider's interrupt trampoline outside the display mutex.
		if (powered && (fIrqOn || fIrqFallbacks)) irqRegister(false);
		return idle;
	};
	auto darken = [&] {
		dispLock();
		const uint32_t pll = powered && !fBlanked ? rd(0x46070) : 0;
		const uint32_t trans = pll != ~0u && (pll & (1u << 30)) ? rd(TRANSCONF(fPipe)) : 0;
		const bool live = trans != ~0u && (trans & kEnable) && psrBusReadyLocked("shutdown");
		fLife.darken(live, fBlanked, fInternalPanel && fPanel.maximum && fPanel.active, xelife::nowUs,
		    [this] {
			    // AppleBacklight owns the fade. Never brighten an already dark panel,
			    // replace the user's stored target, or start a second fade timer.
			    if (gBacklight.valid.get() && !gBacklight.readback.get()) return true;
			    return panelTransfer(false, 0) && gBacklight.valid.get() && !gBacklight.readback.get();
		    },
		    [this] {
			    if (fHdrSdpOn || fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive)
				    suspendHdrOutputLocked(true);
			    const uint32_t ctl = rd(PLANE_CTL(fPipe)), surf = rd(PLANE_SURF(fPipe));
			    if (ctl == ~0u || surf == ~0u) return false;
			    cursorPark(true);
			    if (!(ctl & kEnable)) return true;
			    // Keep the current backing pinned. Only disable plane 1 and latch
			    // it on the running pipe. No GOP replay, link training or D3 here.
			    wr(PLANE_CTL(fPipe), ctl & ~(kEnable | (1u << 9)));
			    wr(PLANE_SURF(fPipe), surf);
			    push(5);
			    return waitVblankLocked(fPipe, 25) && !(rd(PLANE_CTL(fPipe)) & kEnable);
		    });
		fBlanked = true;
		dispUnlock();
	};
	auto retire = [&] {
		// nmxFlipDone can re-enter scanout. No display, flip or IRQ lock held.
		if (pending.on && pending.done) pending.done(pending.ctx, pending.cookie, -2);
	};
	if (fLife.halt(fUma, xelife::nowUs, drain, darken, retire)) {
		FBLOG("shutdown: start_us=%llu powered=%u abandoned=%u halt_flags=0x%x drained_us=%lld dimmed_us=%lld blanked_us=%lld finished_us=%lld",
		      (unsigned long long)fLife.shutdown.get(), (unsigned)powered, (unsigned)pending.on, fLife.flags(),
		      fLife.drained.since(fLife.shutdown), fLife.dimmed.since(fLife.shutdown),
		      fLife.blanked.since(fLife.shutdown), fLife.finished.since(fLife.shutdown));
	}
	IOLockUnlock(fHaltLock);
}

// IntelXe.kext's power events: 1 will suspend, 2 resumed, 3/4 GT reset, 5 terminal quiesce.
void IntelXeFramebuffer::powerEvent(uint32_t event)
{
	// Even if the sibling already set fStopping, join it before the GT reset.
	if (event == xelife::kQuiesceDisplay) { shutdownDisplay(); return; }
	if (fStopping || fPipe < 0) return;
	if (fUma && (event == 1 || event == 2)) {
		XeSleepDiag::Sample s{};
		const int pipe = fPipe;
		if (XeSleepDiag::accessible(fPCI, s) && fRegs && (unsigned)pipe < 4) {
			s.reg[0] = (unsigned)pipe; s.reg[1] = rd(0x46000);
			s.reg[2] = rd(TRANSCONF(pipe)); s.reg[3] = rd(TRANS_DDI_FUNC_CTL(pipe));
			s.reg[4] = rd(0x45400); s.reg[5] = rd(0x45404); s.valid = 1;
		}
		fbSleep.copy(event - 1, s, true);
	}
	if (event == 1) {
		fSuspends++;
		dispLock();
		if (fPmGuardCall) thread_call_cancel(fPmGuardCall);
		const bool powerOff = !fUma || fRestorePending || psrBusReadyLocked("system-sleep");
		if (fUma && powerOff && !fRestorePending && (fHdrSdpOn || fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive))
			suspendHdrOutputLocked();
		if (fUma) {
			fDmcState.loaded = false;
			fBpc10.onSuspend();
			publishBpc10PropertiesLocked();
		}
		fSysSuspended = true;
		if (fUma) {
			++fSleepEpoch;
			fDpcd107 = -1;
			fGuardRetry = true;
			if (fResumeCall) thread_call_cancel(fResumeCall);
			fBeforeUs = __atomic_load_n(&fMeasuredUs, __ATOMIC_RELAXED);
			__atomic_store_n(&fAfterUs, 0u, __ATOMIC_RELAXED); fBeforeLut = fGammaOn;
			if (fRestorePending) { dispUnlock(); return; }
			if (!powerOff) {
				// The PCI owner cannot be vetoed here. Avoid AUX/link mutations, but still
				// hand plane 1 back to the linear firmware GOP surface and park the cursor so
				// gpuResume()->checkGop() never rejects a stale Tile4/DMA surface on wake.
				fWakeReason = 5;
				fHdrAuxOn = fHdrSdpOn = fHdrActive = false;
				fPlaneTen = false;
				fPlaneRgha = false;
				if (fPipe >= 0 && fRegs && rd(0x46070) != ~0u) {
					if (fHomeBig) wr(PLANE_SIZE(fPipe), ((fHeight - 1) << 16) | (fWidth - 1));
					planeLayout(false, fRowBytes);
					wr(PLANE_SURF(fPipe), fSurf | (rd(PLANE_SURF(fPipe)) & 0xFFFu));
					push(3);
					for (int i = 0; i < 50 && surfLive() != fSurf; ++i) IOSleep(1);
				}
				abortPend();
				dispUnlock();
				flipCheck();
				if (fIrqOn) irqRegister(false);
				cursorPark(true);
				return;
			}
			fBeforeColor = rd(PLANE_COLOR_CTL(fPipe)); fBeforeCsc = rd(PIPE_CSC_MODE(fPipe)); fBeforeGamma = rd(GAMMA_MODE(fPipe));
		}
		traceFrame(0);
		// checkGop on wake must find a linear firmware plane, never a DMA
		// slot or the home descriptor that gpuResume is about to remap.
		if (fUma) {
			const uint32_t w = fModeW, h = fModeH, rb = fModeRB;
			const bool big = fHomeBig;
			if (fHomeBig) programMode(fWidth, fHeight);
			else homeLocked();
			for (int i = 0; i < 50 && surfLive() != fSurf; ++i) IOSleep(1);
			fModeW = w; fModeH = h; fModeRB = rb;
			fHomeBig = big;
		}
		abortPend();
		if (fVrrOn || fRollback.pending) vrrDisableLocked("system sleep");   // vrrWanted() keeps the wish for the wake
		dispUnlock();
		flipCheck();                                     // the frame in flight completes (aborted) now, not after the wake
		if (fIrqOn) irqRegister(false);                  // registered again after the restore
		cursorPark(true);
		if (fPipeBAllowed && fPipeB >= 0) {   // so that the single-pipe state is what gets saved
			if (fPipeBLock) IOLockLock(fPipeBLock);
			(void)pipeBOff("system sleep", false);   // the framebuffer stays connected over the sleep (pipeBWork decides after it)
			fPipeBWanted = true;
			if (fPipeBLock) IOLockUnlock(fPipeBLock);
		}
		if (fUma) { pipeColorSave(); return; }
		coreSaveRestore(false);
		pipeColorSave();
		const int s = linkAction(IntelXeLink::kSave);
		const int d = linkAction(IntelXeLink::kPowerDown);   // sink to D3 and the output off cleanly, as Linux's suspend
		FBLOG("system sleep: display state saved (%d), output %s (%d)", s, d ? "NOT powered down" : "powered down", d);
		return;
	}
	if (event == 2) {
		if (!fUma) { if (fResumeCall) thread_call_enter(fResumeCall); return; }
		dispLock();
		if (fSysSuspended && !fStopping) {
			fRestorePending = true;
			fSysSuspended = false;
			queueResumeLocked();
		}
		dispUnlock();
		return;
	}
	if (event == 3 || event == 4) FBLOG("GT reset %s (display untouched)", event == 3 ? "begins" : "done");
}

// After the wake, off IntelXe.kext's thread: PTEs, the display core if it lost power, a full modeset from the saved
// state, then the plane, cursor, gamma, interrupts and VRR as they were.
void IntelXeFramebuffer::resumeDisplay(unsigned epoch)
{
	if (fStopping || fPipe < 0) return;
	auto deferLocked = [this](unsigned reason) {
		fRestorePending = true;
		fWakeReason = reason;
		++fResumeFails;
		pmGuardArm();
		dispUnlock();
		FBLOG("resume: eDP restore deferred, reason %u", reason);
	};
	if (fUma) {
		dispLock();
		// Firmware may finish the eDP restore after the GPU callback. Never arm a dead pipe.
		for (unsigned attempt = 0; ; ++attempt) {
			if (!xepanel::resumeAllowed(epoch, fSleepEpoch, fSysSuspended, fStopping) || !fRestorePending) {
				dispUnlock(); return;
			}
			if (!attempt) ++fResumes;
			const auto pll = rd(0x46070);
			const auto trans = pll != ~0u && (pll & (1u << 30)) ? rd(TRANSCONF(fPipe)) : 0;
			if (trans != ~0u && (trans & kEnable)) break;
			if (attempt == 3) {
				deferLocked(pll == ~0u || !(pll & (1u << 30)) ? 1 : 2);
				return;
			}
			dispUnlock(); IOSleep(50u << attempt); dispLock();
		}
		if (!psrTakeoverLocked()) { deferLocked(5); return; }
	} else ++fResumes;
	const bool coreLost = !fUma && !(rd(0x46070) & (1u << 30));
	rewritePtes();
	if (!fUma && coreLost && fCoreSavedOk) coreSaveRestore(true);
	// What D3cold left in the plane and pipe colour registers (the power wells are back, nothing has written them yet).
	// Linux never meets this state: intel_display_driver_resume replays the whole atomic state, and every plane update
	// writes PLANE_COLOR_CTL (icl_plane_update_noarm) and every colour commit GAMMA_MODE/PIPE_CSC_MODE (icl_color_commit_
	// arm). v10e restored neither: after the 14:12 wake the plane ran with its reset PLANE_COLOR_CTL, i.e. with the
	// plane's post-CSC gamma on and an unloaded LUT (a whitish, noisy picture in which the desktop still moved).
	fWakeColorCtl = rd(PLANE_COLOR_CTL(fPipe)); fWakeCscMode = rd(PIPE_CSC_MODE(fPipe));
	fWakeGammaMode = rd(GAMMA_MODE(fPipe)); fWakePlaneCtl = rd(PLANE_CTL(fPipe));
	FBLOG("resume: colour registers after the wake: PLANE_COLOR_CTL 0x%08x (0x%08x wanted), PIPE_CSC_MODE 0x%08x "
	      "(0x%08x before the sleep), GAMMA_MODE 0x%08x, PLANE_CTL 0x%08x", fWakeColorCtl, kPlaneColorCtl, fWakeCscMode,
	      fCscModeSaved, fWakeGammaMode, fWakePlaneCtl);
	// before the restore modeset turns plane 1 on (IntelXeLink planesOn arms it with PLANE_SURF), so its first frame
	// already goes through the right colour path. The pipe's colour state follows the modeset (pipeColorCommit below):
	// Linux loads LUTs only with the pipe's clocks running (intel_color_modeset in hsw_crtc_enable).
	if (!fUma) dispLock();
	if (fUma) {
		fChicken = rd(0x7026c + (uint32_t)fPipe * 4096);
		fLayoutKnown = false;
		homeLocked();
	}
	planeNoarm(fPipe);
	if (!fUma) dispUnlock();
	int r = fUma ? 0 : linkAction(IntelXeLink::kRestore);
	if (r) { FBLOG("resume: restore modeset failed (%d), once more", r); IOSleep(200); r = linkAction(IntelXeLink::kRestore); }
	if (r) fResumeFails++;
	else fDpmsDown = false;                          // the restore modeset also brought a DPMS-off output back
	if (!fUma) dispLock();
	if (fUma && fUmaPlaneDdb && fCurReady && !latchUmaPlaneDdb()) {
		fCurReady = false;
		wr(CUR_WM(fPipe, 0), 0);
		wr(CUR_BUF_CFG(fPipe), 0);
	}
	const bool programmed = programMode(fModeW, fModeH);
	if (fUma) {
		// Firmware can leave a running transcoder with the primary plane disabled.
		const uint32_t ctl = rd(PLANE_CTL(fPipe)), surf = rd(PLANE_SURF(fPipe));
		if (!programmed || ctl == ~0u || surf == ~0u || (surf & ~0xfffu) != homeGgtt()) {
			deferLocked(4); return;
		}
		const uint32_t enable = fBlanked ? 0 : kEnable;
		wr(PLANE_CTL(fPipe), (ctl & ~kEnable) | enable);
		wr(PLANE_SURF(fPipe), surf);
		const uint32_t actual = rd(PLANE_CTL(fPipe)), trans = rd(TRANSCONF(fPipe));
		if (actual == ~0u || (actual & kEnable) != enable || rd(PLANE_SURF(fPipe)) != surf ||
		    trans == ~0u || !(trans & kEnable)) { deferLocked(4); return; }
		// AUX is now accessible. Keep fDispLock through the entire wake commit.
		if (fPanel.maximum && fPanel.active && !fBlanked && !panelRestore(fPanel.raw)) { deferLocked(3); return; }
		fRestorePending = false;
		fWakeReason = 0;
		if (fPsrOptIn) psrProbeCapsLocked();
		if (fBpc10OptIn && !fBlanked) applyBpc10Locked("resume");
	}
	if (fUma && fHdrOptIn) checkHdrLocked();
	pipeColorCommit();             // icl_color_commit_arm: bottom colour, CSC, GAMMA_MODE (and the LUT when it is on)
	if (fCurReady) {
		IOLockLock(fCurImgLock); cursorRender(); IOLockUnlock(fCurImgLock);   // VRAM outside the kernel's buffers is gone
		fCurWm = false; fCurCtl = ~0u;
	}
	if (fUma && fTen) checkPackedLocked();
	if (fUma && !fBlanked && fHdrReady && (fHdrModeActive || fPlaneRgha))
		updateHdrOutputLocked(fHdrModeActive, fPlaneRgha);
	if (fUma && fDmcOptIn) (void)dmcLoadLocked("resume");
	const unsigned failures = fVrrFailures;
	if (!applyVrrLocked("resume", /*syncPsr=*/false) || (fUma && fVrrModeWants && !fVrrOn)) {
		if (failures == fVrrFailures) ++fVrrFailures;
		FBLOG("resume: VRR restore failed, extension %u, rollback pending %d", fVrrModeExt, fRollback.pending);
		if (fUma && !fVrrOn) recoverVrrLocked(fVrrModeExt, false);
	}
	if (fUma) __atomic_store_n(&fAfterUs, ~0u, __ATOMIC_RELAXED);
	traceFrame(0);
	if (!fUma) { fSysSuspended = false; dispUnlock(); }
	cursorPark(false);
	(void)irqRegister(true);
	if (fUma) psrSyncLocked("resume");
	paceBaseline("resume");
	FBLOG("resume: display %s (core %s, modeset %d)", r ? "NOT restored -- debug.intelxefb_link=6 to retry" : "restored",
	      coreLost ? (fCoreSavedOk ? "restored" : "LOST, nothing saved") : "kept power", r);
	// IOGraphics' power work brings pagingState back when this framebuffer leaves power state 0 (powerApply); if a wake
	// ever does not take that path (a sleep in which the framebuffer never reached 0), the guard notices in 5 s.
	pmGuardArm();
	if (fUma) dispUnlock();
	if (fPipeBAllowed && fPipeBWanted && fPipeBCall) thread_call_enter(fPipeBCall);   // the second pipe after the first
}

bool IntelXeFramebuffer::powerRegister(bool on)
{
	struct { uint32_t version; void (*handler)(void *, uint32_t); void *ctx; } r = { 1, on ? powerThunk : nullptr, this };
	const OSSymbol *sym = OSSymbol::withCString("intelxePowerEvent");
	IOService *b = intelxe();
	const IOReturn rr = (b && sym) ? b->callPlatformFunction(sym, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
	if (sym) sym->release();
	if (on) FBLOG("system sleep: %s", rr == kIOReturnSuccess ? "power events registered with IntelXe.kext" : "IntelXe.kext sends no power events (no restore after sleep)");
	return rr == kIOReturnSuccess;
}

IOService *IntelXeFramebuffer::probe(IOService *provider, SInt32 *score)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci) return nullptr;
	if (pci->configRead16(2) == 0x7d55 && !bootArg("-intelxefb_allow_mtl")) return nullptr;
	if (bootArg("-intelxe_nofb") || bootArg("-intelxefb_off")) { FBLOG("off by boot-arg"); return nullptr; }
	if (bootArg("-x")) { FBLOG("safe mode: not starting"); return nullptr; }
	return IOFramebuffer::probe(provider, score);
}

// ---- boot guard -----------------------------------------------------------------------------------------------------
// The previous boot's intelxe-guard decides this one:
//   "accel<n>" (plain "accel" = 1) n accelerated boots in a row ended inside their first minute. One may be a power cut,
//            so the next boot tries again; from kGuardAccelSafe it arms with conservative settings; from kGuardAccelHold
//            acceleration is held for this boot. Firmware keys are read-only.
//   "fb<n>"  n boots in a row ended before the unaccelerated desktop ran for a minute: logged and published only.
//            The guard never switches IntelXeFB off by itself; its kill switches are -intelxe_nofb and safe mode.
// Acceleration is also held by -intelxe_noaccel and safe mode. NMXAGDC and NMXAccel arm only when IntelXeFBAccelAllowed is
// true, which is published before the framebuffer is. The rules are in IntelXe/uapi/intelxe_bootguard.h.
// A held boot normally does not get here: IntelXe.kext reads the same values first and gives the display to Apple's
// IONDRVFramebuffer on the firmware's surface (IntelXe::bootGuardHandOff), which takes the IOFramebuffer match category
// before IntelXeReady offers the GPU to this driver. IntelXeFB starts on a held boot only when that hand-off is turned
// off (intelxe-held-display=fb) or failed, or with an IntelXe.kext older than 0.1.5.
static const char kGuardKey[] = "intelxe-guard", kAccelOffKey[] = "intelxe-accel-off";
// accelerated boots in a row that ended inside their first minute: from kGuardAccelSafe the next boot arms with NMXAccel's
// most conservative settings (no async swaps, no flips, one frame at a time: IntelXeFBAccelSafe), from kGuardAccelHold
// acceleration is held. On macOS 26 WindowServer does not draw on this framebuffer without the accelerator's display pipe
// (a held boot on IntelXeFB stays at the Apple logo), hence the firmware framebuffer above, and holding is the last step.
using intelxeguard::kGuardAccelSafe;
using intelxeguard::kGuardAccelHold;
static uint64_t absNs(uint64_t ns) { uint64_t a; nanoseconds_to_absolutetime(ns, &a); return a; }

void IntelXeFramebuffer::guardBegin()
{
	char prev[32], off[96];
	// IODTNVRAM is long up when the AuxKC matches; never wait more than 2 s for it in start()
	if (OSDictionary *m = IOService::serviceMatching("IODTNVRAM")) {
		IOService *nv = IOService::waitForMatchingService(m, 2000000000ull);
		m->release();
		if (!nv) { FBLOG("guard: no IODTNVRAM after 2 s: no guard this boot, acceleration allowed"); fAccelAllowed = !bootArg("-intelxe_noaccel") && !bootArg("-x"); setProperty("IntelXeFBAccelAllowed", fAccelAllowed); return; }
		nv->release();
	}
	// the rules are intelxe_bootguard.h's (IntelXe.kext reads the same values at its start, for the firmware framebuffer)
	const bool had = nvramRead(kGuardKey, prev, sizeof prev) && intelxeguard::isSet(prev);
	if (!nvramRead(kAccelOffKey, off, sizeof off)) off[0] = 0;
	if (had) setProperty("IntelXeFBGuardPrev", prev);
	const intelxeguard::Decision dec = intelxeguard::decide(had ? prev : "", off, bootArg("-intelxe_noaccel"), bootArg("-x"));
	fGuardAccelFails = dec.accelFails;
	fAccelSafe = dec.safe;
	if (dec.writeAccelOff) {
		snprintf(off, sizeof off, "%u accelerated boots in a row ended inside their first minute", fGuardAccelFails);
		FBLOG("guard: %s: acceleration OFF this boot", off);
	} else if (dec.accelFails >= kGuardAccelSafe) {
		FBLOG("guard: %u accelerated boots in a row ended inside their first minute: this boot arms with the safe settings "
		      "(held from %u)", fGuardAccelFails, kGuardAccelHold);
	} else if (dec.accelFails) FBLOG("guard: the last accelerated boot ended inside its first minute (1 of %u before the safe settings): trying again", kGuardAccelSafe);
	const unsigned fails = dec.fbFails;
	if (fails) FBLOG("guard: %u boot(s) in a row ended before the framebuffer desktop ran for a minute (intelxe-guard %s)", fails, prev);
	const char *held = dec.heldBy == intelxeguard::kHeldByBootArg ? "boot-arg -intelxe_noaccel"
	                 : dec.heldBy == intelxeguard::kHeldBySafeMode ? "safe mode" : dec.accelAllowed ? nullptr : off;
	fAccelAllowed = dec.accelAllowed;
	setProperty("IntelXeFBAccelAllowed", fAccelAllowed);
	setProperty("IntelXeFBAccelSafe", fAccelAllowed && fAccelSafe);
	setProperty("IntelXeFBGuardState", intelxeguard::stateName(dec.state));
	if (held) { setProperty("IntelXeFBAccelHeld", held); FBLOG("guard: acceleration held: %s", held); }
	char v[16];
	snprintf(v, sizeof v, "fb%u", fails + 1);
	fGuardLock = IOLockAlloc();
	fGuardStage = 1;
	fGuardT0 = mach_absolute_time();
	setProperty("IntelXeFBGuard", v);
	fGuardCall = thread_call_allocate(guardFire, this);
	if (fGuardCall) thread_call_enter_delayed(fGuardCall, fGuardT0 + absNs(60000000000ull));
}

IOReturn IntelXeFramebuffer::guardAccel()
{
	if (!fAccelAllowed) return kIOReturnNotPermitted;
	if (fGuardLock) IOLockLock(fGuardLock);
	fGuardStage = 2;
	fAccelT0 = mach_absolute_time();
	fScanoutsAtAccel = fScanouts;
	char v[16];
	snprintf(v, sizeof v, "accel%u", fGuardAccelFails + 1);
	setProperty("IntelXeFBGuard", v);
	if (fGuardLock) IOLockUnlock(fGuardLock);
	FBLOG("guard: acceleration armed: %s", v);
	if (fGuardCall) thread_call_enter_delayed(fGuardCall, fAccelT0 + absNs(60000000000ull));
	return kIOReturnSuccess;
}

// Healthy needs WindowServer itself, not only VBL clients (NMXAccel's display pipe registers those on its own, v10c):
//  - WindowServer has opened the framebuffer's server connection, the last time at least 45 s ago (one that crashes in
//    a loop opens it again and again);
//  - VBL clients without one coming or going for 45 s, and the stage a minute old;
//  - an accelerated stage: at least kGuardFrames NMXAccel frame calls (flips and copies) since it was armed - WindowServer
//    presenting through the accelerator, not the single call a pipe makes on its own.
// At a clean shutdown (WindowServer has already closed it) a steady stretch of 20 s at any time is enough with the same
// WindowServer and frame conditions: a WindowServer that crashed in a loop, or never started, never had one.
static constexpr uint32_t kGuardFrames = 120;
void IntelXeFramebuffer::guardCheck(bool shutdown)
{
	if (!fGuardLock) return;
	IOLockLock(fGuardLock);
	if (!fGuardStage) { IOLockUnlock(fGuardLock); return; }
	const uint64_t now = mach_absolute_time();
	const uint64_t stable = vblClients() > 0 && fVblEvtAt ? now - fVblEvtAt : 0;
	const uint32_t accelFrames = fScanouts - fScanoutsAtAccel;
	const bool frames = fGuardStage != 2 || accelFrames >= kGuardFrames;
	const bool ws = fWsOpens > 0;
	bool ok;
	if (shutdown) ok = ws && frames && (stable > fVblStableMax ? stable : fVblStableMax) >= absNs(20000000000ull);
	else ok = ws && frames && now - fWsOpenAt >= absNs(45000000000ull) && stable >= absNs(45000000000ull) &&
	          now - (fGuardStage == 2 ? fAccelT0 : fGuardT0) >= absNs(60000000000ull);
	if (!ok && !shutdown) {   // every 15 s while not healthy; said with the reasons from the second minute on, every minute
		static uint32_t checks;
		if (++checks >= 4 && !(checks % 4))
			FBLOG("guard: not healthy yet (stage %d): WindowServer connections %u%s, VBL clients %d steady %llu s, accelerated "
			      "frame calls %u of %u", fGuardStage, fWsOpens, fWsActive ? " (active)" : "", vblClients(),
			      (unsigned long long)(stable / absNs(1000000000ull)), accelFrames, kGuardFrames);
	}
	if (ok) {
		const int st = fGuardStage;
		fGuardStage = 0;
		setProperty("IntelXeFBGuard", shutdown ? "healthy at shutdown" : "healthy");
		IOLockUnlock(fGuardLock);
		FBLOG("guard: %s desktop healthy%s (WindowServer connections %u%s, %u accelerated frame calls)",
		      st == 2 ? "accelerated" : "framebuffer", shutdown ? " (clean shutdown)" : "",
		      fWsOpens, fWsActive ? ", active" : "",
		      st == 2 ? accelFrames : 0);
		return;
	}
	IOLockUnlock(fGuardLock);
	if (shutdown) FBLOG("guard: shutdown before the desktop was steady (stage %d)", fGuardStage);
	else if (fGuardCall && !fStopping) thread_call_enter_delayed(fGuardCall, now + absNs(15000000000ull));
}

bool IntelXeFramebuffer::adoptFirmwareMode(IOPhysicalAddress barBase, IOPhysicalLength barLen)
{
	for (int p = 0; p < 4; p++) {
		uint32_t conf = rd(TRANSCONF(p)), ctl = rd(PLANE_CTL(p));
		if (!(conf & kEnable) || !(ctl & kEnable)) continue;
		if (fUma) {
			const uint32_t ddi = rd(TRANS_DDI_FUNC_CTL(p));
			if (!(ddi & kEnable) || ((ddi >> 27) & 15) != 1 || ((ddi >> 24) & 7) != 2) continue; // DDI A, DP SST
		}
		if (fmtOf(ctl) != 8) { FBLOG("pipe %c: plane format %u is not XRGB8888", 'A' + p, fmtOf(ctl)); return false; }
		if (tileOf(ctl) != 0) { FBLOG("pipe %c: plane is tiled (%u)", 'A' + p, tileOf(ctl)); return false; }
		uint32_t size = rd(PLANE_SIZE(p)), stride = rd(PLANE_STRIDE(p)) & 0xFFF;   // PLANE_STRIDE__MASK 11:0
		fWidth = (size & 0xFFFF) + 1; fHeight = ((size >> 16) & 0xFFFF) + 1;
		fRowBytes = stride * 64;                     // linear planes count the stride in 64-byte units
		fModeW = fWidth; fModeH = fHeight; fModeRB = fRowBytes; fCurSpaceW = fWidth; fCurSpaceH = fHeight;
		fSurf = rd(PLANE_SURF(p)) & ~0xFFFu;         // GGTT address of the surface
		if ((!fUma && (fWidth < 320 || fHeight < 200)) || fRowBytes < fWidth * 4) {
			FBLOG("pipe %c: plane %ux%u stride %u is not a usable surface", 'A' + p, fWidth, fHeight, fRowBytes); return false;
		}
		// the GOP surface must be one VRAM run inside the CPU-visible BAR2 window (PTE bit 1 = local memory on Xe2 dGPU,
		// the GOP writes plain 0x3)
		uint64_t len = (uint64_t)fRowBytes * fHeight;
		if (fUma) {
			auto read64 = [this](uint32_t reg) { return ((uint64_t)rd(reg + 4) << 32) | rd(reg); };
			intelxeuma::Surface gop;
			if (!fWidth || !fHeight || fHeight > 0xffff || (fRowBytes & 63) || rd(PLANE_OFFSET(p)) ||
			    !intelxeuma::adopt(fSurf, rd(PLANE_SURFLIVE(p)), len, barBase, barLen, rd(0x108040),
			                       read64(0x1082c0), read64(0x38880c), [this](uint32_t g) { return pte(g); }, gop) ||
			    (rd(PLANE_SURF(p)) & ~4095u) != fSurf) return false;
			fSurfPhys = gop.phys; fDpa = gop.dpa; fPteFlags = gop.flags;
		} else {
			uint64_t first = pte(fSurf);
			if (!(first & 1)) { FBLOG("pipe %c: GGTT 0x%x is not mapped (pte 0x%llx)", 'A' + p, fSurf, first); return false; }
			fDpa = first & kPteAddr;
			for (uint64_t off = 0x1000; off < len; off += 0x1000) {
				uint64_t e = pte(fSurf + (uint32_t)off);
				if ((e & kPteAddr) != fDpa + off || !(e & 1)) {
					FBLOG("pipe %c: surface not contiguous at +0x%llx (pte 0x%llx, expected 0x%llx)", 'A' + p, off, e, fDpa + off);
					return false;
				}
			}
			if (fDpa + len > barLen) {
				FBLOG("pipe %c: surface at VRAM 0x%llx is past the %llu MiB BAR2 window", 'A' + p, fDpa, (unsigned long long)(barLen >> 20));
				return false;
			}
			fSurfPhys = barBase + fDpa;
			fPteFlags = first & ~kPteAddr;
		}
		fBarBase = barBase; fBarLen = barLen;
		fHT = (rd(HTOTAL(p)) >> 16) + 1; fVT = (rd(VTOTAL(p)) >> 16) + 1; fModeVT = fVT;
		fHSS = (rd(HSYNC(p)) & 0xFFFF) + 1; fHSE = (rd(HSYNC(p)) >> 16) + 1;
		fVSS = (rd(VSYNC(p)) & 0xFFFF) + 1; fVSE = (rd(VSYNC(p)) >> 16) + 1;
		// The exact pixel clock from the link: port clock x LINK_M / LINK_N (intel_link_compute_m_n; M/N is the pixel clock
		// over the link symbol clock, so above 1 for fast modes: 706.25 / 540 MHz on the G5). When it gives a
		// plausible refresh, no vblanks are counted: the 250 ms count cost every boot a quarter second before this
		// framebuffer published (it now races the iGPU's framebuffers for WindowServer's first GPU registration).
		uint32_t frames = 0; uint64_t ns = 0;
		const uint32_t sel = (rd(TRANS_DDI_FUNC_CTL(p)) >> 27) & 0xF;
		const uint32_t vf = sel ? rd(DDI_CLK_VALFREQ((int)sel - 1)) : 0;
		const uint32_t lm = rd(TRANS_LINK_M1(p)) & 0xFFFFFF, ln = rd(TRANS_LINK_N1(p)) & 0xFFFFFF;
		const uint64_t exact = (vf >= 100000 && vf <= 2000000 && lm && ln && lm < 8 * ln) ? (uint64_t)vf * 1000 * lm / ln : 0;
		const uint64_t exactMhz = exact ? exact * 1000 / ((uint64_t)fHT * fVT) : 0;   // refresh in milli-Hz
		if (exactMhz >= 23000 && exactMhz <= (fUma ? 250000 : 500000)) {
			fPclk = exact;
		} else {
			// refresh: count vblanks for 250 ms; fall back to 60 Hz if the counter does not move
			uint32_t f0 = rd(FRMCOUNT(p)); uint64_t t0 = mach_absolute_time();
			IOSleep(250);
			uint32_t f1 = rd(FRMCOUNT(p));
			absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
			frames = f1 - f0;
			if (frames >= 5 && frames <= 100 && ns) {
				uint64_t mhz = (uint64_t)frames * 1000000000000ull / ns;   // refresh in milli-Hz
				fPclk = (uint64_t)fHT * fVT * mhz / 1000;
			} else fPclk = (uint64_t)fHT * fVT * 60;
			if (exact && exact > fPclk * 97 / 100 && exact < fPclk * 103 / 100) fPclk = exact;
		}
		fRefreshMilliHz = (uint32_t)(fPclk * 1000 / ((uint64_t)fHT * fVT));
		if (fUma && (fRefreshMilliHz < 23000 || fRefreshMilliHz > 250000 || fHT <= fWidth || fVT <= fHeight)) {
			FBLOG("eDP: unsupported firmware timing %ux%u at %u mHz", fHT, fVT, fRefreshMilliHz);
			return false;
		}
		fRefresh16 = (uint32_t)((fPclk << 16) / ((uint64_t)fHT * fVT));
		fFrameNs = (uint64_t)fHT * fVT * 1000000000ull / fPclk;
		fDataMBoot = rd(TRANS_DATA_M1(p)); fDataNBoot = rd(TRANS_DATA_N1(p)) & 0xFFFFFF;
		fLinkMBoot = lm; fLinkNBoot = ln; fLinetimeBoot = rd(WM_LINETIME(p));
		fPclkCur = fPclk;
		fPipe = p;
		if (fUma) {
			fChicken = rd(0x7026c + (uint32_t)p * 4096);
			fBootDdb = rd(PLANE_BUF_CFG1(p));
			for (unsigned i = 0; i < 9; ++i) fLinearWm.reg[i] = rd(umaWmAddress(i));
		}
		char how[48];
		if (ns) snprintf(how, sizeof how, "%u vblanks in %llu ms", frames, (unsigned long long)(ns / 1000000));
		else strlcpy(how, "the link's pixel clock", sizeof how);
		FBLOG("pipe %c: %ux%u stride %u GGTT 0x%x -> VRAM 0x%llx (phys 0x%llx), totals %ux%u, %s -> %u.%02u Hz",
		      'A' + p, fWidth, fHeight, fRowBytes, fSurf, fDpa, (unsigned long long)fSurfPhys, fHT, fVT, how,
		      fRefresh16 >> 16, ((fRefresh16 & 0xFFFF) * 100) >> 16);
		return true;
	}
	FBLOG("no pipe is scanning out (no monitor on the B580 at boot?)");
	return false;
}

bool IntelXeFramebuffer::start(IOService *provider)
{
	fPCI = OSDynamicCast(IOPCIDevice, provider);
	if (!fPCI) return false;
	char dummy[8];
	fUma = fPCI->configRead16(2) == 0x7d55;
	if (fUma) {
		fLife.start.mark(xelife::nowUs());
		gUmaDiscrete = 1;
		PE_parse_boot_argn("intelxefb_uma_discrete", &gUmaDiscrete, sizeof gUmaDiscrete);
	}
	if (fUma) {
		if (!bootArg("-intelxe_allow_mtl") || !bootArg("-intelxefb_allow_mtl") || bootArg("-intelxe_nofb") || bootArg("-intelxefb_off") || bootArg("-x")) return false;
		fVrrAllowed = fRates = fCommonRates = false;
	}
	if (intelxeBootArg("IntelXeFB", "-intelxefb_noscale", dummy, sizeof(dummy))) { fScaling = false; FBLOG("scaled modes off by boot-arg"); }
	if (intelxeBootArg("IntelXeFB", "-intelxefb_norates", dummy, sizeof(dummy))) { fRates = false; FBLOG("other refresh rates off by boot-arg"); }
	if (intelxeBootArg("IntelXeFB", "-intelxefb_edidonly", dummy, sizeof(dummy))) { fCommonRates = false; FBLOG("VRR common rates off by boot-arg"); }
	if (intelxeBootArg("IntelXeFB", "-intelxefb_nogamma", dummy, sizeof(dummy))) { fGammaAllowed = false; FBLOG("pipe gamma off by boot-arg"); }
	if (intelxeBootArg("IntelXeFB", "-intelxefb_novrr", dummy, sizeof(dummy))) { fVrrAllowed = false; FBLOG("VRR off by boot-arg"); }
	if (intelxeBootArg("IntelXeFB", "-intelxefb_nohwcursor", dummy, sizeof(dummy))) { fCurAllowed = false; FBLOG("hardware cursor off by boot-arg"); }
	if (!fUma) {
		char nv[8];
		if (intelxeBootArg("IntelXeFB", "-intelxefb_pipeb", dummy, sizeof(dummy)) || (nvramRead("intelxefb-pipeb", nv, sizeof nv) && nv[0] == '1')) {
			fPipeBAllowed = true;
			FBLOG("second pipe: on (-intelxefb_pipeb / intelxefb-pipeb=1) -- untested, needs a second monitor");
		}
	} else {
		int tcOpt = 0;
		if ((intelxeBootArg("IntelXeFB", "intelxefb_tc", &tcOpt, sizeof tcOpt) && tcOpt == 1) ||
		    intelxeBootArg("IntelXeFB", "-intelxefb_pipeb", dummy, sizeof(dummy))) {
			fPipeBAllowed = true;
			FBLOG("second pipe (MTL USB-C DP-Alt): on (intelxefb_tc=1 / -intelxefb_pipeb)");
		}
	}
	int vrrBoot = gVrrDefault;
	if (fUma ? PE_parse_boot_argn("intelxefb_vrr", &vrrBoot, sizeof vrrBoot) :
	    intelxeBootArg("IntelXeFB", "intelxefb_vrr", &vrrBoot, sizeof vrrBoot)) {
		fPanelVrr = fUma && vrrBoot == 1 && !intelxeBootArg("IntelXeFB", "-intelxefb_novrr", dummy, sizeof dummy);
		FBLOG("intelxefb_vrr=%d by boot-arg", vrrBoot);
	}
	fPCI->setMemoryEnable(true);
	fMMIO = fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	IODeviceMemory *ap = fPCI->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	if (!fMMIO || !ap || fMMIO->getLength() < kGsm + 0x800000) { FBLOG("BAR0 or BAR2 is not available"); OSSafeReleaseNULL(fMMIO); return false; }
	fRegs = (volatile uint8_t *)fMMIO->getVirtualAddress();
	if (fUma && !intelxeuma::display14(rd(0x510a0))) { OSSafeReleaseNULL(fMMIO); fRegs = nullptr; return false; }
	pteWriterGet();   // ggttwa: before the first GGTT entry this kext writes
	if (!adoptFirmwareMode(ap->getPhysicalAddress(), ap->getLength())) {
		OSSafeReleaseNULL(fIntelXe);
		OSSafeReleaseNULL(fMMIO); fRegs = nullptr;
		return false;
	}
	if (fUma) fLife.gop.mark(xelife::nowUs());
	guardBegin();   // before anything that could take the machine down; published before the framebuffer is
	if (fUma && fPipe == 0 && ((rd(TRANS_DDI_FUNC_CTL(0)) >> 27) & 15u) == 1) {
		int psr = 0, dc = 0;
		(void)intelxeBootArg("IntelXeFB", "intelxefb_psr", &psr, sizeof psr);
		(void)intelxeBootArg("IntelXeFB", "intelxefb_dc", &dc, sizeof dc);
		fPsrState.req = xepower::request(fUma, rd(0x510a0), fPipe, psr, dc);
		fPsrOptIn = fPsrState.req.psr != 0;
	}
	probeEdid();
	parseEdid();
	if (!fUma) { vrrProbeCaps(); buildModes(); }
	if (!fUma) (void)ggttReserve(fSurf, (uint64_t)fRowBytes * fHeight, "the firmware's surface");
	fSlotsOwned = ggttReserve(kSlotGgtt, (uint64_t)kSlotSpan * kSlots, "the scan-out slots");
	fSlotsOk = fUma ? fSlotsOwned == 1 : fSlotsOwned >= 0;
	fCurOwned = ggttReserve(kCurGgtt, kCurBytes, "the cursor");
	if (fCurOwned < (fUma ? 1 : 0)) fCurAllowed = false;
	fHomeOwned = ggttReserve(kHomeGgtt, kHomeMax, "the HiDPI home surface");
	{
		// CDCLK_CTL bits 10:0, the CD frequency decimal: (MHz - 1) x 2 in u10.1 (intel_cdclk.c bxt_set_cdclk)
		const uint32_t cd = rd(0x46000) & 0x7FF;
		fCdclkKhz = cd ? (cd + 2) * 500 : 0;
		FBLOG("cdclk: %u kHz (CDCLK_CTL 0x%x)", fCdclkKhz, cd);
		// waaudit: what the GOP left in the registers Linux's display 14.01 init and crtc enable program (read only;
		// docs/design/DESIGN-wa-audit.md). Linux: CLKGATE_DIS_DSSDSC bit 25 + 2 * pipe clear while the pipe's well is
		// on (Wa_22021048059); CHICKEN_MISC_2 rmw(clear bit 27 BMG_DARB_HALF_BLK_END_BURST, set 1) (power.c:1889-1891);
		// DC_STATE_EN bits 20/21 HOLD_PHY_* clear (power.c:1865-1867); PIPE_CHICKEN bits 7, 15, 30 set
		// (icl_set_pipe_chicken).
		FBLOG("display WA state: CLKGATE_DIS_DSSDSC 0x%08x, CHICKEN_MISC_2 0x%08x, DC_STATE_EN 0x%08x, PIPE_CHICKEN(%c) 0x%08x; "
		      "debug.intelxefb_wa_skip 0x%x", rd(0x46548), rd(0x42084), rd(0x45504), 'A' + fPipe, rd(0x70038 + 0x1000 * (uint32_t)fPipe),
		      (unsigned)gDispWaSkip);
	}
	{
		int v = 0;
		if (intelxeBootArg("IntelXeFB", "intelxefb_hidpi", &v, sizeof v)) gHidpi = v;
		v = 0;
		if (intelxeBootArg("IntelXeFB", "intelxefb_gpuscale", &v, sizeof v)) gGpuScale = v == 1 ? intelxescale::kGpuScaler : intelxescale::kPlaneScaler;
		v = 0;
		if (intelxeBootArg("IntelXeFB", "intelxefb_scaler_late_detach", &v, sizeof v)) gScalerLateDetach = v == 1 ? 1 : 0;
		v = 0;
		if (intelxeBootArg("IntelXeFB", "intelxefb_wa_skip", &v, sizeof v)) gDispWaSkip = v;   // waaudit
		if (IORegistryEntry *opt = IORegistryEntry::fromPath("/options", gIODTPlane)) {
			if (OSObject *o = opt->copyProperty("intelxefb-hidpi")) {
				OSData *d = OSDynamicCast(OSData, o); OSString *str = OSDynamicCast(OSString, o);
				const char c = d && d->getLength() ? *(const char *)d->getBytesNoCopy() : str && str->getLength() ? str->getCStringNoCopy()[0] : '0';
				gHidpi = c == '1';
				o->release();
			}
			if (OSObject *o = opt->copyProperty("intelxefb-gpuscale")) {
				OSData *d = OSDynamicCast(OSData, o); OSString *str = OSDynamicCast(OSString, o);
				const char c = d && d->getLength() ? *(const char *)d->getBytesNoCopy() : str && str->getLength() ? str->getCStringNoCopy()[0] : '0';
				gGpuScale = c == '1' ? intelxescale::kGpuScaler : intelxescale::kPlaneScaler;
				o->release();
			}
			opt->release();
		}
		FBLOG("smaller driver modes: %s (intelxefb-gpuscale)", gGpuScale == intelxescale::kGpuScaler
		      ? "scaled by WindowServer on the GPU (accelerator backed), the plane stays at the panel's size" : "scaled by the plane scaler");
		FBLOG("plane scaler detach on a mode change: %s", intelxescale::lateDetach(gScalerLateDetach, gGpuScale)
		      ? "after the plane arm (Linux order: intelxefb_scaler_late_detach or gpuscale)" : "before the plane arm (default)");
	}
	if (fUma) setProperty("built-in", true);
	publishScalerInfo();
	{
		// IntelXe Manager's display settings, kept in NVRAM (the sysctls of the same names change them until the next boot):
		// intelxefb-hwcursor 0/1, intelxefb-dpms 0/1 (display sleep powers the output down), intelxefb-vrr-lfc 0/1 and
		// intelxefb-vrr-floor (Hz, 0 = the panel's). "ok" or anything else not a number counts as absent.
		auto nvNum = [](const char *key, long lo, long hi, long *out) {
			char b[16];
			if (!nvramRead(key, b, sizeof b) || b[0] < '0' || b[0] > '9') return false;
			long v = 0; for (const char *p = b; *p >= '0' && *p <= '9' && v < 100000; p++) v = v * 10 + (*p - '0');
			if (v < lo || v > hi) return false;
			*out = v; return true;
		};
		long v = 0;
		if (nvNum("intelxefb-hwcursor", 0, 1, &v)) gHwCursor = (int)v;
		if (nvNum("intelxefb-dpms", 0, 1, &v)) gDpms = (int)v;
		if (nvNum("intelxefb-vrr-lfc", 0, 1, &v)) gVrrLfc = (int)v;
		if (nvNum("intelxefb-vrr-floor", 0, 500, &v)) gVrrFloorHz = (uint32_t)v;
	}
	cursorInit();
	{
		// macOS Adaptive-Sync modes, on unless boot-arg intelxefb_vrrmodes=0 or NVRAM intelxefb-vrr-modes=0 (the EDID change needs it at start)
		int v = 0;
		if (intelxeBootArg("IntelXeFB", "intelxefb_vrrmodes", &v, sizeof v)) gVrrModes = v;
		if (IORegistryEntry *opt = IORegistryEntry::fromPath("/options", gIODTPlane)) {
			if (OSObject *o = opt->copyProperty("intelxefb-vrr-modes")) {
				OSData *d = OSDynamicCast(OSData, o); OSString *str = OSDynamicCast(OSString, o);
				const char c = d && d->getLength() ? *(const char *)d->getBytesNoCopy() : str && str->getLength() ? str->getCStringNoCopy()[0] : '0';
				gVrrModes = c == '1';
				o->release();
			}
			opt->release();
		}
		if (!fUma) vrrModesInit();
	}
	uint32_t since = usSinceVblank();
	fVblLocked = since != ~0u;
	if (fVblLocked) FBLOG("vbl: locked to pipe %c vblank timestamps (%u us since the last one)", 'A' + fPipe, since);
	else FBLOG("vbl: frame timestamps not live (ctr 0x%x stamp 0x%x): free-running timer", rd(TIMESTAMP_CTR), rd(FRMTMSTMP(fPipe)));
	// IOFramebuffer::start creates the framebuffer's controller only when IOFBDependentID is set (copyController,
	// kDepIDCreate); without one it stays NULL until open() and the first power callback (powerStateWillChangeTo,
	// FBLOCK) dereferenced it: the 07:15 boot panic. Any ID unique to this GPU will do; index 0 = the only head.
	setProperty("IOFBDependentID", 0x4235383046420001ull, 64);   // "IntelXeFB" 0001
	setProperty("IOFBDependentIndex", 0ull, 32);
	fDispLock = IOLockAlloc();
	if (fUma) fHaltLock = IOLockAlloc();
	fVramPoolLock = IOLockAlloc();
	fHpdImrLock = IOSimpleLockAlloc();
	fFlipLock = IOSimpleLockAlloc();
	if (fUma) { fTraceLock = IOSimpleLockAlloc(); traceFrame(0); }
	nanoseconds_to_absolutetime(100000000ull, &fPend100ms);
	if (fUma) {
		int peak = 0, ten = 0, dmc = 0, hdr = 0, bpc10 = 0;
		fEdidPeak = intelxeBootArg("IntelXeFB", "intelxefb_edid_peak", &peak, sizeof peak) && peak == 1;
		fDmcOptIn = intelxeBootArg("IntelXeFB", "intelxefb_dmc", &dmc, sizeof dmc) && dmc == 1;
		fHdrOptIn = intelxeBootArg("IntelXeFB", "intelxefb_hdr", &hdr, sizeof hdr) && hdr == 1;
		fBpc10OptIn = intelxeBootArg("IntelXeFB", "intelxefb_bpc10", &bpc10, sizeof bpc10) && bpc10 == 1;
		fBpc10.optIn = fBpc10OptIn;
		fBpc10.edidBpc = xebpc10::edidBpc(fEdid, fEdidLen);
		panelInit();
		if (fInternalPanel) fLife.panel.mark(xelife::nowUs());
		if (fDispLock) {
			dispLock();
			dmcInitStateLocked();
			if (fDmcOptIn) (void)dmcLoadLocked("start");
			psrProbeCapsLocked();
			if (fBpc10OptIn) applyBpc10Locked("start");
			else fBpc10.reason = xebpc10::Reason::BootDisabled;
			dispUnlock();
		}
		if (intelxeBootArg("IntelXeFB", "intelxefb_10bit", &ten, sizeof ten) && ten == 1) {
			// IOFramebuffer may query depth synchronously from start().
			mapFirmwareSurface();
			checkPackedLocked();
			if (tenAvailable()) fControllerDepth = kIODisplayRGBColorComponentBits10;
		}
		if (fBpc10.active) fControllerDepth = kIODisplayRGBColorComponentBits10;
		if (fHdrOptIn) {
			if (!fSurfMap) mapFirmwareSurface();
			if (fDispLock) { dispLock(); checkHdrLocked(); dispUnlock(); }
		}
		vrrProbeCaps();
		buildModes(); // UMA twins need the probed eDP range before IOFramebuffer starts.
		publishTimingRange(true);
		if (fDispLock) {
			dispLock();
			fLife.inherited = inheritGopLocked();
			dispUnlock();
		}
		fLife.mode.mark(xelife::nowUs());
	}
	if ((fUma && (!fDispLock || !fFlipLock || !fHaltLock)) || !IOFramebuffer::start(provider)) {
		if (fUma) {
			OSSafeReleaseNULL(fSurfMap);
			panelStop();
			OSSafeReleaseNULL(fCurMap);
			systemFree(fUmaCur, kCurGgtt);
			if (fCurSrc) { IOFree(fCurSrc, kCurBytes); fCurSrc = nullptr; }
			if (fCurLock) { IOSimpleLockFree(fCurLock); fCurLock = nullptr; }
			if (fCurImgLock) { IOLockFree(fCurImgLock); fCurImgLock = nullptr; }
			if (fEdidParse) { IOFree(fEdidParse, sizeof(*fEdidParse)); fEdidParse = nullptr; }
			ggttRelease();
			OSSafeReleaseNULL(fIntelXe);
		}
		fGuardStage = 0;
		if (fGuardCall) { thread_call_cancel(fGuardCall); while (!thread_call_free(fGuardCall)) { thread_call_cancel(fGuardCall); IOSleep(5); } fGuardCall = nullptr; }
		OSSafeReleaseNULL(fMMIO); fRegs = nullptr;
		if (fDispLock) { IOLockFree(fDispLock); fDispLock = nullptr; }
		vramPoolCloseAndDrain();
		if (fVramPoolLock) { IOLockFree(fVramPoolLock); fVramPoolLock = nullptr; }
		if (fTraceLock) { IOSimpleLockFree(fTraceLock); fTraceLock = nullptr; }
		if (fFlipLock) { IOSimpleLockFree(fFlipLock); fFlipLock = nullptr; }
		if (fHpdImrLock) { IOSimpleLockFree(fHpdImrLock); fHpdImrLock = nullptr; }
		return false;
	}
	if (fUma) fLife.published.mark(xelife::nowUs());
	// SSDT-ARCOFF gives the GPU class-code ff ff ff ff so that no framebuffer driver takes it at boot. IOPresentment
	// (ioPresentmentGetNodeMap) only counts a GPU whose class-code is a display class: with ffffffff WindowServer's
	// display-pipe map stayed empty and an accelerated desktop never got a frame. Now that this framebuffer holds the
	// IOFramebuffer match category, the real class (VGA, 03 00 00) goes back on the nub.
	// The mode for AppleGraphicsDeviceControl's link-configuration answer (NMXAGDC K5, command 0x921, which IOPresentment
	// needs before it hands WindowServer any display-pipe capabilities: "Unable to acquire capabilities ... 0x80e").
	// nullmoth's NVRMTiming layout: tag, pixel clock, h visible/sync start/sync end/total, the same vertically, refresh
	// in mHz, h and v sync positive. Sync polarity: TRANS_DDI_FUNC_CTL bits 16 (h) and 17 (v), Linux TRANS_DDI_PHSYNC/PVSYNC.
	publishTiming();
	static const uint8_t kVga[4] = { 0x00, 0x00, 0x03, 0x00 };
	if (OSData *cc = OSData::withBytes(kVga, sizeof kVga)) { fPCI->setProperty("class-code", cc); cc->release(); }
	setProperty("IntelXeFBPipe", (unsigned long long)fPipe, 32);
	fGammaModeBoot = rd(GAMMA_MODE(fPipe));
	FBLOG("pipe %c GAMMA_MODE 0x%08x at start", 'A' + fPipe, fGammaModeBoot);
	pipeColorSave();
	FBLOG("pipe %c colour at start: PLANE_COLOR_CTL 0x%08x (Linux 0x%08x), PIPE_CSC_MODE 0x%08x, SKL_BOTTOM_COLOR 0x%08x",
	      'A' + fPipe, rd(PLANE_COLOR_CTL(fPipe)), kPlaneColorCtl, fCscModeSaved, fBottomSaved);
	// NMXAGDC offers the pipe gamma to IOPresentment only when this is published (debug.nmxagdc_gamma=1 as well)
	panelDither();
	int ctm = 0;
	const bool ctmOptIn = intelxeBootArg("IntelXeFB", "intelxefb_ctm", &ctm, sizeof ctm) && ctm == 1;
	fCtmAllowed = fUma && fInternalPanel && fPipe == 0 && fColorSavedOk && !(fCscModeSaved & kEnable) &&
	              (ctmOptIn || fHdrReady);
	if (fCtmAllowed) {
		setProperty("IntelXeFBPipeCtm", kOSBooleanTrue);
		setProperty("IntelXeFBPipeCtmV2", kOSBooleanTrue);
	} else if (fHdrReady && fDispLock) {
		dispLock(); disableHdrLocked("csc-in-use"); dispUnlock();
	}
	if (fGammaAllowed) setProperty("IntelXeFBPipeGammaSize", (unsigned long long)kGammaSize, 32);
	setProperty("IntelXeFBVram", fDpa, 64);
	if (fUma) setProperty("IntelXeFBTile4Scanout", tileReady() ? kOSBooleanTrue : kOSBooleanFalse);
	setProperty("IntelXeFBScanoutVersion", 4ull, 32);   // NMXScanout 2 (adaptive-sync window), 3 (DPA runs), 4 (vblank phase)
	publishFlipWait();
	if (!fSurfMap) mapFirmwareSurface();
	if (!fSurfMap) FBLOG("the surface would not map write-combined: no accelerated frames for this display");
	armVbl();
	fEdidLock = IOLockAlloc();                                         // edidhpd: before anything can start a detection
	fEdidRetryCall = thread_call_allocate(edidRetryFire, this);
	fHpdCall = thread_call_allocate(hpdFire, this);                    // before the hotplug interrupt is unmasked
	fHpdReenableCall = thread_call_allocate(hpdReenableFire, this);
	if (!intelxeBootArg("IntelXeFB", "-intelxefb_noirq", dummy, sizeof(dummy))) irqRegister(true);
	else FBLOG("display irq: off by boot-arg");
	paceBaseline("start");
	fResumeCall = thread_call_allocate(resumeFire, this);
	coreSaveRestore(false);   // a baseline in case the first sleep comes without a will-suspend event
	const bool powerEvents = powerRegister(true);
	fReplug = thread_call_allocate(replugFire, this);
	// IOGraphics' power protocol (powerApply): command gates for the gated wake work, the notification counter, the
	// resume guard and the debug.intelxefb_pm test; then IONDRV's power registration and its doze floor.
	if (IOWorkLoop *sys = getGraphicsSystemWorkLoop()) {
		fSysGate = IOCommandGate::commandGate(this);
		if (fSysGate && sys->addEventSource(fSysGate) != kIOReturnSuccess) OSSafeReleaseNULL(fSysGate);
	}
	if (IOWorkLoop *fc = getControllerWorkLoop()) {
		fFcGate = IOCommandGate::commandGate(this);
		if (fFcGate && fc->addEventSource(fFcGate) != kIOReturnSuccess) OSSafeReleaseNULL(fFcGate);
	}
	fPmTap = addFramebufferNotification(&IntelXeFramebuffer::pmTap, this, nullptr);
	fPmGuardCall = thread_call_allocate(pmGuardFire, this);
	fPmTestCall = thread_call_allocate(pmTestFire, this);
	FBLOG("power: IOGraphics' protocol (3 states, doze floor), gates %s, notification counter %s",
	      fSysGate && fFcGate ? "ok" : "MISSING (no recovery)", fPmTap ? "on" : "MISSING");
	registerPowerDriver(this, kPowerStates, 3);
	changePowerStateTo(1);   // IONDRV: not below doze until the power domain goes (system sleep)
	gThumbFB = this; sysctl_register_oid(&sysctl__debug_intelxefb_thumb);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	sysctl_register_oid(&sysctl__debug_intelxefb_peek);
#endif
	if (fUma) {
		sysctl_register_oid(&sysctl__debug_intelxefb_lifecycle);
		sysctl_register_oid(&sysctl__debug_intelxefb_tile4);
		sysctl_register_oid(&sysctl__debug_intelxefb_tile4_stats);
		sysctl_register_oid(&sysctl__debug_intelxefb_panel_snapshot);
		sysctl_register_oid(&sysctl__debug_intelxefb_dmc_stats);
		sysctl_register_oid(&sysctl__debug_intelxefb_psr_stats);
		sysctl_register_oid(&sysctl__debug_intelxefb_hdr_stats);
		sysctl_register_oid(&sysctl__debug_intelxefb_tc_diag);
		if (fUma) sysctl_register_oid(&sysctl__debug_intelxefb_vrr_trace);
		sysctl_register_oid(&sysctl__debug_intelxefb_backlight_stats);
	}
	sysctl_register_oid(&sysctl__debug_intelxefb_mode);
	sysctl_register_oid(&sysctl__debug_intelxefb_cropxy); sysctl_register_oid(&sysctl__debug_intelxefb_crop);
	sysctl_register_oid(&sysctl__debug_intelxefb_link); sysctl_register_oid(&sysctl__debug_intelxefb_linklog);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	sysctl_register_oid(&sysctl__debug_intelxefb_poke); sysctl_register_oid(&sysctl__debug_intelxefb_dpcd);
#endif
	sysctl_register_oid(&sysctl__debug_intelxefb_vrr); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_vbl);
	sysctl_register_oid(&sysctl__debug_intelxefb_phase_stats);
	sysctl_register_oid(&sysctl__debug_intelxefb_vrr_stamp_late); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_stamp); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_stats_reset);
	sysctl_register_oid(&sysctl__debug_intelxefb_vrr_tick_us); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_lfc); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_pace_lo_pct); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_pace_hi_pct);
	sysctl_register_oid(&sysctl__debug_intelxefb_vrrlog_on); sysctl_register_oid(&sysctl__debug_intelxefb_vrrlog);
	sysctl_register_oid(&sysctl__debug_intelxefb_vrrinfo); sysctl_register_oid(&sysctl__debug_intelxefb_pacing);
	if (fUma) sysctl_register_oid(&sysctl__debug_intelxefb_uma_discrete);
	sysctl_register_oid(&sysctl__debug_intelxefb_vram_pool);
	if (fUma) sysctl_register_oid(&sysctl__debug_intelxefb_sleep_diag);
	if (fTraceLock) {
		__atomic_store_n(&gFbJoin.epoch, mach_absolute_time(), __ATOMIC_RELEASE);
		sysctl_register_oid(&sysctl__debug_intelxefb_present_join_v2);
		sysctl_register_oid(&sysctl__debug_intelxefb_frame_trace); sysctl_register_oid(&sysctl__debug_intelxefb_frame_trace_summary); }
	sysctl_register_oid(&sysctl__debug_intelxefb_vbl_precise); sysctl_register_oid(&sysctl__debug_intelxefb_flip_first); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_floor_hz); sysctl_register_oid(&sysctl__debug_intelxefb_dpms); sysctl_register_oid(&sysctl__debug_intelxefb_hwcursor); sysctl_register_oid(&sysctl__debug_intelxefb_wa_skip); sysctl_register_oid(&sysctl__debug_intelxefb_vrr_modes); sysctl_register_oid(&sysctl__debug_intelxefb_irq); sysctl_register_oid(&sysctl__debug_intelxefb_gpuscale);
	if (fUma) { sysctl_register_oid(&sysctl__debug_intelxefb_uma_modes); sysctl_register_oid(&sysctl__debug_intelxefb_uma_first_flips); }
	sysctl_register_oid(&sysctl__debug_intelxefb_scaler_late_detach);
	sysctl_register_oid(&sysctl__debug_intelxefb_pm); sysctl_register_oid(&sysctl__debug_intelxefb_pminfo); sysctl_register_oid(&sysctl__debug_intelxefb_pm_guard);
	sysctl_register_oid(&sysctl__debug_intelxefb_vrr_window);
	sysctl_register_oid(&sysctl__debug_intelxefb_hpd); sysctl_register_oid(&sysctl__debug_intelxefb_hpdinfo);
	sysctl_register_oid(&sysctl__debug_intelxefb_edid_reprobe);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
	sysctl_register_oid(&sysctl__debug_intelxefb_edid_test_drop_displayid);
#endif
	sysctl_register_oid(&sysctl__debug_intelxefb_edidinfo);
	sysctl_register_oid(&sysctl__debug_intelxefb_pipeb_mode); sysctl_register_oid(&sysctl__debug_intelxefb_pipeb_plan);   // read only
	if (fPipeBAllowed) {   // the first connector scan (and the second pipe, if a sink is there) once this one is up
		sysctl_register_oid(&sysctl__debug_intelxefb_pipeb);
		fPipeBLock = IOLockAlloc();
		// the second framebuffer now, disconnected: it exists before NMXAccel's arm and WindowServer's first 0x980, so a
		// monitor found later is a connection change (DESIGN-multihead-accel.md §5)
		pipeBPublishOffline();
		fPipeBCall = thread_call_allocate(pipeBFire, this);
		if (fPipeBCall) { uint64_t d; clock_interval_to_deadline(3000, kMillisecondScale, &d); thread_call_enter_delayed(fPipeBCall, d); }
	}
	FBLOG("framebuffer published (%ux%u)", fWidth, fHeight);
	// VRR at start: forced only by boot-arg intelxefb_vrr=1/0 (gVrrDefault -1: follow the mode), never with -intelxefb_novrr
	// Select the native variable mode through the normal LIVE/rollback path once.
	// Do not pin VRR on when WindowServer subsequently selects a fixed mode.
	if (fUma && fFirstVariable) {
		if (fMode == 1 && setDisplayMode(fFirstVariable, fDepth) != kIOReturnSuccess)
			FBLOG("vrr: native variable mode unavailable at start, keeping firmware mode");
		vrrBoot = -1;
	}
	fVrrBoot = vrrBoot;
	if (vrrBoot == 1 && fVrrAllowed && fVrrCapable && vrrSet(1)) FBLOG("vrr: could not be enabled at start");
	else if (vrrBoot == 0) (void)vrrSet(0);
	else FBLOG("vrr: follows the display mode (on for CoreDisplay's 'Variable' timings, off for fixed ones)");
	if (fUma && fDispLock) {
		dispLock();
		fPsrReady = powerEvents && fResumeCall;
		if (fPsrOptIn && !fPsrReady) fPsrState.lastReason = xepsr::Reason::BlockedByOutput;
		psrSyncLocked("start");
		dispUnlock();
	}
	if (!fUma || !gUmaDiscrete) vramPoolPrewarm();
	return true;
}

void IntelXeFramebuffer::stop(IOService *provider)
{
	if (fHaltLock) IOLockLock(fHaltLock);
	dispLock();
	fStopping = true;
	if (fUma && !fSysSuspended && !fRestorePending) (void)psrDisableLocked("stop");
	dispUnlock();
	if (fHaltLock) IOLockUnlock(fHaltLock); // before unregistering from IntelXe's pwrLock
	vramPoolCloseAndDrain();
	fEdidStopping = true;   // edidhpd: no new detection or retry from here on; one in flight holds fEdidLock throughout:
	if (fEdidLock) { IOLockLock(fEdidLock); IOLockUnlock(fEdidLock); }   // done before fPipeBLock and the rest go
	if (fGuardCall) { thread_call_cancel(fGuardCall); while (!thread_call_free(fGuardCall)) { thread_call_cancel(fGuardCall); IOSleep(5); } fGuardCall = nullptr; }
	fGuardStage = 0;
	if (fIntelXe) (void)powerRegister(false);
	if (fResumeCall) { thread_call_cancel(fResumeCall); while (!thread_call_free(fResumeCall)) { thread_call_cancel(fResumeCall); IOSleep(5); } fResumeCall = nullptr; }
	if (fPmGuardCall) { thread_call_cancel(fPmGuardCall); while (!thread_call_free(fPmGuardCall)) { thread_call_cancel(fPmGuardCall); IOSleep(5); } fPmGuardCall = nullptr; }
	if (fPmTestCall) { thread_call_cancel(fPmTestCall); while (!thread_call_free(fPmTestCall)) { thread_call_cancel(fPmTestCall); IOSleep(5); } fPmTestCall = nullptr; }
	if (fPmTap) { fPmTap->remove(); fPmTap = nullptr; }
	if (fSysGate) { if (IOWorkLoop *w = fSysGate->getWorkLoop()) w->removeEventSource(fSysGate); OSSafeReleaseNULL(fSysGate); }
	if (fFcGate) { if (IOWorkLoop *w = fFcGate->getWorkLoop()) w->removeEventSource(fFcGate); OSSafeReleaseNULL(fFcGate); }
	if (fPipeBCall) { thread_call_cancel(fPipeBCall); while (!thread_call_free(fPipeBCall)) { thread_call_cancel(fPipeBCall); IOSleep(5); } fPipeBCall = nullptr; }
	int pipeBErr = 0;
	if (fPipeB >= 0) pipeBErr = pipeBOff("stop");
	pipeBStopSecond();
	if (!pipeBErr && fPipeB < 0) pipeBSurfaceFree();
	else if (fPipeB >= 0)
		FBLOG("second pipe: stop: hardware disable failed (%d), quarantining scanout backing", pipeBErr);
	if (fPipeBLock) { IOLockFree(fPipeBLock); fPipeBLock = nullptr; }
	if (fIrqOn || fIntelXe) irqRegister(false);   // fIntelXe stays for ggttRelease below
	// no hotplug interrupt reaches hpdIrq after irqRegister(false) (IntelXe.kext: none in flight once unregistered)
	if (fHpdCall) { thread_call_cancel(fHpdCall); while (!thread_call_free(fHpdCall)) { thread_call_cancel(fHpdCall); IOSleep(5); } fHpdCall = nullptr; }
	if (fHpdReenableCall) { thread_call_cancel(fHpdReenableCall); while (!thread_call_free(fHpdReenableCall)) { thread_call_cancel(fHpdReenableCall); IOSleep(5); } fHpdReenableCall = nullptr; }
	if (fEdidRetryCall) { thread_call_cancel(fEdidRetryCall); while (!thread_call_free(fEdidRetryCall)) { thread_call_cancel(fEdidRetryCall); IOSleep(5); } fEdidRetryCall = nullptr; }
	if (fEdidLock) { IOLockLock(fEdidLock); IOLockUnlock(fEdidLock); }   // a detection in flight (it holds the lock throughout) is done
	if (fRegs && fShpdFilterBoot != ~0u) wr(SHPD_FILTER_CNT, fShpdFilterBoot);   // the firmware's debounce back
	dispLock();
	const bool canRestore = !fLife.shutdown.get() && fRegs && fPipe >= 0 && (!fPsrOptIn ||
	    (!fSysSuspended && !fRestorePending && psrBusReadyLocked("stop")));
	if (canRestore) {
		if (fUma && (fHdrReady || fHdrSdpOn || fHdrAuxOn || fAuxHdr.state == xehdr::AuxHdrState::HdrActive))
			disableHdrLocked("stop");
		vrrDisableLocked("stop");
		programPixelClock(fPclk);
	}
	dispUnlock();
	// Same order as modeset. Park while ready, then revoke access before retiring storage.
	dispLock();
	if (fCurImgLock) IOLockLock(fCurImgLock);
	if (fCurLock) IOSimpleLockLock(fCurLock);
	const bool wasReady = fCurReady;
	if (wasReady && canRestore) { fCurParked = true; cursorWriteLocked(); }
	fCurReady = false;
	if (fCurLock) IOSimpleLockUnlock(fCurLock);
	auto *curMap = fCurMap; fCurMap = nullptr;
	auto *curSrc = fCurSrc; fCurSrc = nullptr;
	auto *curBo = fCurBo; fCurBo = nullptr;
	auto *umaCur = fUmaCur; fUmaCur = nullptr;
	if (fCurImgLock) IOLockUnlock(fCurImgLock);
	dispUnlock();
	if (wasReady && canRestore) {
		wr(CUR_WM(fPipe, 0), 0); wr(CUR_BUF_CFG(fPipe), 0); wr(CURBASE(fPipe), kCurGgtt);
		IOSleep(30);
		if (!fUma) for (uint32_t off = 0; off < kCurBytes; off += 0x1000) pteW(kCurGgtt + off, 0);
	}
	OSSafeReleaseNULL(curMap);
	if (!fUma || (canRestore && !(rd(CURCNTR(fPipe)) & 0x27))) systemFree(umaCur, kCurGgtt);
	if (umaCur) fUmaCur = umaCur; // ggttRelease must keep a still-live or unconfirmed mapping reserved.
	if (curBo) {   // the plane is off and the GGTT window cleared above: IntelXe.kext may reuse the VRAM
		if (IOService *b = intelxe())
			if (const OSSymbol *f = OSSymbol::withCString("intelxeDispVramFree")) { b->callPlatformFunction(f, false, curBo, nullptr, nullptr, nullptr); f->release(); }
	}
	if (curSrc) IOFree(curSrc, kCurBytes);
	if (fEdidParse) { IOFree(fEdidParse, sizeof(*fEdidParse)); fEdidParse = nullptr; }
	if (canRestore) blank(false);   // unloading must not leave the panel dark
	if (canRestore) {   // stage 3: back to the firmware's surface, then the slots go
		dispLock();
		if (fHomeBig) programMode(fWidth, fHeight);   // the panel's layout on the firmware's surface again
		homeLocked();
		dispUnlock();
		for (int t = 0; t < 100 && surfLive() != fSurf; t++) IOSleep(1);
		dispLock();
		if (!fUma || (surfLive() != kHomeGgtt && surfArmed() != kHomeGgtt)) homeBigFree();
		for (int i = 0; i < kSlots; i++) if (fSlot[i].used && !fSlot[i].quarantined) {
			const uint32_t g = kSlotGgtt + (uint32_t)i * kSlotSpan;
			if (!fUma || (surfLive() != g && surfArmed() != g)) slotClearLocked(i);
		}
		dispUnlock();
	}
	if (fFlipLock) {
		IOSimpleLockLock(fFlipLock);
		Pend p = fPend; fPend = {};
		IOSimpleLockUnlock(fFlipLock);
		if (p.on && p.done) p.done(p.ctx, p.cookie, -3);
	}
	if (gThumbFB == this) {
		sysctl_unregister_oid(&sysctl__debug_intelxefb_thumb);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		sysctl_unregister_oid(&sysctl__debug_intelxefb_peek);
#endif
		if (fUma) {
			if (fUma) sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_trace);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_tc_diag);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_hdr_stats);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_psr_stats);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_dmc_stats);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_panel_snapshot);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_backlight_stats);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_tile4_stats);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_tile4);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_lifecycle);
		}
		sysctl_unregister_oid(&sysctl__debug_intelxefb_mode);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_cropxy); sysctl_unregister_oid(&sysctl__debug_intelxefb_crop);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_link); sysctl_unregister_oid(&sysctl__debug_intelxefb_linklog);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		sysctl_unregister_oid(&sysctl__debug_intelxefb_poke); sysctl_unregister_oid(&sysctl__debug_intelxefb_dpcd);
#endif
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_vbl);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_phase_stats);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_stamp_late); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_stamp); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_stats_reset);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_tick_us); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_lfc); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_pace_lo_pct); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_pace_hi_pct);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrrlog_on); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrrlog);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrrinfo); sysctl_unregister_oid(&sysctl__debug_intelxefb_pacing);
		if (fUma) sysctl_unregister_oid(&sysctl__debug_intelxefb_uma_discrete);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vram_pool);
		if (fUma) sysctl_unregister_oid(&sysctl__debug_intelxefb_sleep_diag);
		if (fTraceLock) {
			sysctl_unregister_oid(&sysctl__debug_intelxefb_present_join_v2);
			sysctl_unregister_oid(&sysctl__debug_intelxefb_frame_trace_summary); sysctl_unregister_oid(&sysctl__debug_intelxefb_frame_trace); }
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vbl_precise); sysctl_unregister_oid(&sysctl__debug_intelxefb_flip_first); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_floor_hz); sysctl_unregister_oid(&sysctl__debug_intelxefb_dpms); sysctl_unregister_oid(&sysctl__debug_intelxefb_hwcursor); sysctl_unregister_oid(&sysctl__debug_intelxefb_wa_skip); sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_modes); sysctl_unregister_oid(&sysctl__debug_intelxefb_irq); sysctl_unregister_oid(&sysctl__debug_intelxefb_gpuscale);
		if (fUma) { sysctl_unregister_oid(&sysctl__debug_intelxefb_uma_modes); sysctl_unregister_oid(&sysctl__debug_intelxefb_uma_first_flips); }
		sysctl_unregister_oid(&sysctl__debug_intelxefb_scaler_late_detach);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_pm); sysctl_unregister_oid(&sysctl__debug_intelxefb_pminfo); sysctl_unregister_oid(&sysctl__debug_intelxefb_pm_guard);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_vrr_window);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_hpd); sysctl_unregister_oid(&sysctl__debug_intelxefb_hpdinfo);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_edid_reprobe);
#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
		sysctl_unregister_oid(&sysctl__debug_intelxefb_edid_test_drop_displayid);
#endif
		sysctl_unregister_oid(&sysctl__debug_intelxefb_edidinfo);
		sysctl_unregister_oid(&sysctl__debug_intelxefb_pipeb_mode); sysctl_unregister_oid(&sysctl__debug_intelxefb_pipeb_plan);
		if (fPipeBAllowed) sysctl_unregister_oid(&sysctl__debug_intelxefb_pipeb);
		gThumbFB = nullptr;
	}
	// thread_call_cancel_wait is not exported to kexts: cancel and retry the free until the callback is out (NMIntelFB)
	if (fVblTimer) { thread_call_cancel(fVblTimer); while (!thread_call_free(fVblTimer)) { thread_call_cancel(fVblTimer); IOSleep(5); } fVblTimer = nullptr; }
	if (fReplug) { thread_call_cancel(fReplug); while (!thread_call_free(fReplug)) { thread_call_cancel(fReplug); IOSleep(5); } fReplug = nullptr; }
	if (fEdidLock) { IOLockLock(fEdidLock); IOLockUnlock(fEdidLock); IOLockFree(fEdidLock); fEdidLock = nullptr; }
	panelStop();
	dispLock();
	OSSafeReleaseNULL(fSurfMap); OSSafeReleaseNULL(fMMIO); fRegs = nullptr;
	dispUnlock();
	if (fTraceLock) { IOSimpleLockFree(fTraceLock); fTraceLock = nullptr; }
	if (fFlipLock) { IOSimpleLockFree(fFlipLock); fFlipLock = nullptr; }
	if (fHpdImrLock) { IOSimpleLockFree(fHpdImrLock); fHpdImrLock = nullptr; }
	if (fGuardLock) { IOLockFree(fGuardLock); fGuardLock = nullptr; }
	ggttRelease();
	OSSafeReleaseNULL(fIntelXe);
	IOFramebuffer::stop(provider);
}

// One AUX transaction (intel_dp_aux_xfer): load the data registers big-endian, send, wait for SEND_BUSY to clear, write
// the status back to clear DONE and the errors, retry timeouts and receive errors up to 5 times. Returns the reply size
// (reply byte included) or -1.
int IntelXeFramebuffer::auxXfer(uint32_t ctl, const uint8_t *tx, uint32_t txn, uint8_t *rx, uint32_t rxmax)
{
	if (txn > 20 || rxmax > 20) return -1;
	if (fUma && fPsrOptIn) {
		PsrIo io{*this};
		if (!xepower::busIdle(io)) return -1;
	}
	uint32_t send = AUX_SEND_BUSY | AUX_DONE | AUX_TIME_OUT_ERROR | AUX_TIME_OUT_MAX | AUX_RECEIVE_ERROR |
	                (txn << 20) | AUX_SYNC | AUX_POWER_REQUEST;
	uint32_t status = 0;
	for (int t = 0; t < 5; t++) {
		for (uint32_t i = 0; i < txn; i += 4) {
			uint32_t v = 0;
			for (uint32_t j = 0; j < 4 && i + j < txn; j++) v |= (uint32_t)tx[i + j] << ((3 - j) * 8);
			wr(ctl + 4 + i, v);
		}
		wr(ctl, send);
		for (int w = 0; w < 1000 && ((status = rd(ctl)) & AUX_SEND_BUSY); w++) IODelay(10);   // up to 10 ms
		wr(ctl, status | AUX_DONE | AUX_TIME_OUT_ERROR | AUX_RECEIVE_ERROR);
		if (status & AUX_SEND_BUSY) return -1;
		if (status & AUX_TIME_OUT_ERROR) continue;
		if (status & AUX_RECEIVE_ERROR) { IODelay(400); continue; }
		if (status & AUX_DONE) break;
	}
	if (!(status & AUX_DONE) || (status & (AUX_TIME_OUT_ERROR | AUX_RECEIVE_ERROR))) return -1;
	uint32_t n = (status >> 20) & 0x1F;
	if (n == 0 || n > 20) return -1;
	if (n > rxmax) n = rxmax;
	for (uint32_t i = 0; i < n; i += 4) {
		uint32_t v = rd(ctl + 4 + i);
		for (uint32_t j = 0; j < 4 && i + j < n; j++) rx[i + j] = (uint8_t)(v >> ((3 - j) * 8));
	}
	return (int)n;
}

// I2C-over-AUX to an I2C address, the EDID's 0x50 by default (drm_dp_i2c_xfer framing: request 7:4, address, size - 1;
// an empty transfer is the 3-byte address-only form). Retries DEFER replies. Returns 0 on ACK.
int IntelXeFramebuffer::i2cAux(uint32_t ctl, uint8_t req, const uint8_t *data, uint32_t len, uint8_t *out, uint8_t addr)
{
	uint8_t tx[20] = { (uint8_t)(req << 4), 0x00, addr, (uint8_t)(len ? len - 1 : 0) }, rx[20];
	bool write = !(req & DP_AUX_I2C_READ);
	uint32_t txn = len ? 4 : 3;
	if (write && len) { if (len > 16) return -1; bcopy(data, tx + 4, len); txn += len; }
	for (int t = 0; t < 32; t++) {
		int n = auxXfer(ctl, tx, txn, rx, write ? 1 : len + 1);
		if (n < 1) return -1;
		uint8_t reply = rx[0] >> 4;
		if ((reply & 0x3) == 0x2 || ((reply >> 2) & 0x3) == 0x2) { IODelay(500); continue; }   // native or I2C DEFER
		if (reply != 0) return -1;                                                            // NACK
		if (!write && (uint32_t)(n - 1) < len) return -1;                                     // short read
		if (!write) bcopy(rx + 1, out, len);
		return 0;
	}
	return -1;
}

// Native AUX to the sink's DPCD (drm_dp_dpcd_access framing: request 7:4 = 8 write / 9 read with address 19:16, then
// address 15:0 and size - 1), DEFER retried, up to 16 bytes. Returns 0 on ACK. dpcd: the panel's AUX channel; dpcdAt:
// any (the second pipe's).
int IntelXeFramebuffer::dpcd(uint32_t addr, uint8_t *buf, uint32_t len, bool write)
{
	// eDP AUX is owned by panelTransfer under fDispLock after the EDID probe.
	if (fUma) return -1;
	return dpcdAt(fAux, addr, buf, len, write);
}

int IntelXeFramebuffer::dpcdAt(uint32_t ctl, uint32_t addr, uint8_t *buf, uint32_t len, bool write)
{
	if (!ctl || !len || len > 16 || addr > 0xFFFFF) return -1;
	uint8_t tx[20] = { (uint8_t)((write ? 0x80 : 0x90) | (addr >> 16)), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)(len - 1) }, rx[20];
	uint32_t txn = 4;
	if (write) { bcopy(buf, tx + 4, len); txn += len; }
	for (int t = 0; t < 32; t++) {
		int n = auxXfer(ctl, tx, txn, rx, write ? 1 : len + 1);
		if (n < 1) return -1;
		uint8_t reply = rx[0] >> 4;
		if ((reply & 0x3) == 0x2) { IODelay(500); continue; }   // DEFER
		if (reply & 0x3) return -1;                            // NACK
		if (!write) { if ((uint32_t)(n - 1) < len) return -1; bcopy(rx + 1, buf, len); }
		return 0;
	}
	return -1;
}

bool IntelXeFramebuffer::readEdid(uint32_t ctl)
{
	return readEdidInto(ctl, fEdid, &fEdidLen);
}

// the panel's EDID (readEdid) or another connector's (connScan): kEdidMax bytes at most
bool IntelXeFramebuffer::readEdidInto(uint32_t ctl, uint8_t *edid, uint32_t *edidLen, bool *complete)
{
	static const uint8_t kHeader[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
	uint32_t total = 128;
	*edidLen = 0;
	// one I2C transaction per 128-byte block, as drm_edid.c:2140 drm_do_probe_ddc_edid: for blocks 2 and up the E-DDC
	// segment pointer first (address 0x30, segment = block / 2; never sent for blocks 0-1, "to not upset non-compliant
	// DDC monitors"), then the offset write (block * 128, mod 256), 16-byte reads with MOT, stop. v10l read two blocks
	// only, so the Odyssey G5's DisplayID block (block 2: 2560x1440 at 180 Hz, 1920x1080 at 180 Hz) was never seen.
	for (uint32_t blk = 0; blk * 128 < total && blk < kEdidMax / 128; blk++) {
		const uint8_t segment = (uint8_t)(blk >> 1), off = (uint8_t)(blk * 128);
		bool ok = !segment || i2cAux(ctl, DP_AUX_I2C_WRITE | DP_AUX_I2C_MOT, &segment, 1, nullptr, 0x30) == 0;
		if (!ok) FBLOG("edid: segment pointer %u not acknowledged: %u blocks", segment, blk);
		ok = ok && i2cAux(ctl, DP_AUX_I2C_WRITE | DP_AUX_I2C_MOT, &off, 1, nullptr) == 0;
		for (uint32_t i = 0; ok && i < 128; i += 16)
			ok = i2cAux(ctl, DP_AUX_I2C_READ | DP_AUX_I2C_MOT, nullptr, 16, edid + blk * 128 + i) == 0;
		i2cAux(ctl, DP_AUX_I2C_READ, nullptr, 0, nullptr);
		if (!ok) break;
		uint8_t sum = 0;
		for (uint32_t i = 0; i < 128; i++) sum = (uint8_t)(sum + edid[blk * 128 + i]);
		if (sum) { FBLOG("edid: block %u checksum 0x%02x", blk, sum); break; }
		if (blk == 0) {
			if (bcmp(edid, kHeader, 8)) { FBLOG("edid: no EDID header"); break; }
			total = 128u * (1 + edid[126]);
		}
		*edidLen = (blk + 1) * 128;
	}
	// complete: every block the base block announced was read (EDID re-detection acts on complete reads only)
	if (complete) *complete = intelxehpd::edidComplete(total / 128, *edidLen);
	// fewer blocks than the base block announces (an unreadable or third block): announce what was read, fix the checksum
	if (*edidLen && edid[126] != *edidLen / 128 - 1) {
		edid[126] = (uint8_t)(*edidLen / 128 - 1);
		uint8_t sum = 0;
		for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + edid[i]);
		edid[127] = (uint8_t)(0x100 - sum);
	}
	return *edidLen != 0;
}

// The monitor's EDID over the AUX channel of the DDI that feeds the adopted pipe. Read only: the AUX power request is
// put back as it was. Without an EDID the display is published unnamed with the one adopted mode.
void IntelXeFramebuffer::probeEdid()
{
	uint32_t port = (rd(TRANS_DDI_FUNC_CTL(fPipe)) >> 27) & 0xF;   // 1 + enum port (A 0, B 1, TC1 3 ...)
	int first = intelxehpd::auxIndexForDdiSelect(port);
	// the panel's HPD pin (encoder->hpd_pin, hpd_mtp): DDI A/B -> SDE 16/17, TC1-4 -> SDE 24-27
	fHpdPin = fUma ? 0 : intelxehpd::hpdPinForDdiSelect(port);
	fAuxPort = first;   // edidhpd: the port's own AUX channel, tried again at a hotplug if nothing answered now
	if (fUma && fPipe == 0 && first == 0) fPsrAux = kAuxCtl[0];
	if (fPsrOptIn && first == 0) {
		if (!psrTakeoverLocked()) return;
	}
	for (int k = -1; k < (fUma ? 0 : 6); k++) {
		int a = k < 0 ? first : k;
		if (a < 0 || (k >= 0 && a == first)) continue;
		uint32_t ctl = kAuxCtl[a], before = rd(ctl);
		if (!(before & AUX_POWER_REQUEST)) { wr(ctl, before | AUX_POWER_REQUEST); IODelay(1200); }   // 600 us + margin
		bool ok = readEdid(ctl);
		if (!(before & AUX_POWER_REQUEST)) wr(ctl, rd(ctl) & ~AUX_POWER_REQUEST);
		if (ok) {
			char name[14] = "";
			for (int d = 54; d <= 108; d += 18)   // the monitor-name descriptor (tag 0xFC)
				if (!fEdid[d] && !fEdid[d + 1] && fEdid[d + 3] == 0xFC) {
					for (int i = 0; i < 13 && fEdid[d + 5 + i] != 0x0A; i++) name[i] = (char)fEdid[d + 5 + i];
					break;
				}
			FBLOG("edid: %u bytes on AUX %s (DDI port select %u), monitor \"%s\"", fEdidLen, kAuxName[a], port, name);
			setProperty("IntelXeFBEdidAux", kAuxName[a]);
			fAux = ctl;
			return;
		}
	}
	FBLOG("edid: no reply on any AUX channel (DDI port select %u)", port);
}

// v10m: the EDID's mode list as Linux builds it (fb/IntelXeEdid.cpp; drm_edid.c _drm_edid_connector_add_modes) and the
// monitor range Linux reads from it (drm_get_monitor_range), parsed once at start from what readEdid got.
void IntelXeFramebuffer::parseEdid()
{
	if (fEdidLen < 128) return;
	fEdidParse = (intelxeedid::Result *)IOMallocZero(sizeof(intelxeedid::Result));
	if (!fEdidParse) { FBLOG("edid: no memory for the parse"); return; }
	if (!intelxeedid::parse(fEdid, fEdidLen, fEdidParse)) {
		FBLOG("edid: base block not usable (header, checksum or version): no EDID modes");
		IOFree(fEdidParse, sizeof(*fEdidParse)); fEdidParse = nullptr;
		return;
	}
	const intelxeedid::Result &r = *fEdidParse;
	FBLOG("edid: 1.%d, %u valid blocks (%u dropped), CTA %d, DisplayID %d, continuous %d, monitor range %d-%d Hz, %d modes%s",
	      r.revision, (unsigned)r.blocks, (unsigned)r.badBlocks, r.hasCta, r.hasDisplayId, r.continuous, r.minVfreq, r.maxVfreq,
	      r.count, r.overflow ? " (more did not fit)" : "");
}

// The driver's mode table (see the Modes comment at fModeW). The EDID's modes are validated as Linux validates a DP
// connector's (drm_probe_helper.c:444: intel_mode_valid, the connector flags, 4:2:0, intel_dp_mode_valid with the
// link as trained: DDI_CLK_VALFREQ x the transcoder's lane count, 24 bpp, BMG's 1305.6 MHz dotclock), duplicates
// dropped (drm_connector.c:3277 drm_mode_expose_to_userspace), sorted (drm_mode_sort), then turned into sizes x rates
// (intelxeedid::buildDriverModes). Published as IntelXeFBModes / IntelXeFBEdidModes.
void IntelXeFramebuffer::buildModes()
{
	fNumModes = 0; fModesFromEdid = false;
	intelxeedid::Panel pn = {};
	pn.width = fWidth; pn.height = fHeight; pn.htotal = fHT; pn.vtotal = fVT; pn.pclkHz = fPclk;
	pn.hsyncStart = fHSS; pn.hsyncEnd = fHSE; pn.vsyncStart = fVSS; pn.vsyncEnd = fVSE;
	pn.vrr = fVrrCapable && fVrrAllowed; pn.vrrMin = (int)fVrrMinHz; pn.vrrMax = (int)fVrrMaxHz;
	pn.scaling = fScaling; pn.rates = fRates; pn.commonRates = fCommonRates; pn.maxVtotal = 8192;
	pn.edid = fEdidParse;
	if (!fUma && fEdidParse && fEdidParse->count) {
		const uint32_t ddi = fPipe >= 0 ? rd(TRANS_DDI_FUNC_CTL(fPipe)) : 0, sel = (ddi >> 27) & 0xF, w = (ddi >> 1) & 7;
		intelxeedid::Sink sk = {};
		sk.maxDotclk = 1305600;   // intel_cdclk.c:3401: 2 pixels/clock x 652800 kHz (display 11+, 38.4 MHz ref)
		sk.linkRate = sel ? (int)rd(DDI_CLK_VALFREQ((int)sel - 1)) : 0;
		sk.lanes = w == 3 ? 4 : (int)w + 1;   // DDI_PORT_WIDTH (IntelXeLink identify)
		if (sk.linkRate < 162000 || sk.linkRate > 810000) {   // no clock readback: the sink's LINK_BW_SET (x 27 MHz)
			uint8_t bw = 0;
			sk.linkRate = dpcd(0x100, &bw, 1, false) == 0 && bw ? bw * 27000 : 810000;
		}
		sk.bpp = 24; sk.interlace = false; sk.ycbcr420 = false; sk.displayVer = 14;
		intelxeedid::Mode *valid = (intelxeedid::Mode *)IOMallocZero(sizeof(intelxeedid::Mode) * intelxeedid::kMaxModes);
		if (valid) {
			int nv = 0;
			fEdidValid = fEdidRejected = 0;
			for (int i = 0; i < fEdidParse->count; i++) {
				const intelxeedid::Mode &m = fEdidParse->modes[i];
				int st = intelxeedid::modeValid(m, sk);
				if (st == intelxeedid::kOk)
					for (int j = 0; j < nv; j++)
						if (intelxeedid::sameTimings(valid[j], m)) { st = intelxeedid::kDuplicate; valid[j].type |= m.type & intelxeedid::kTypePreferred; break; }
				if (st == intelxeedid::kOk) { valid[nv++] = m; continue; }
				if (st != intelxeedid::kDuplicate) {
					fEdidRejected++;
					FBLOG("edid: %dx%d%s %u.%03u Hz %d kHz (%s) refused: %s", m.hdisplay, m.vdisplay, (m.flags & intelxeedid::kInterlace) ? "i" : "",
					      intelxeedid::refreshMilliHz(m) / 1000, intelxeedid::refreshMilliHz(m) % 1000, m.clock, intelxeedid::sourceName(m.source),
					      intelxeedid::statusName(st));
				}
			}
			intelxeedid::sort(valid, nv);
			fEdidValid = (uint32_t)nv;
			fNumModes = intelxeedid::buildDriverModes(valid, nv, pn, fModes, intelxeedid::kMaxDriverModes);
			fModesFromEdid = fNumModes > 0;
			FBLOG("modes: link %d kHz x%d, %d EDID modes valid, %u refused -> %d driver modes", sk.linkRate, sk.lanes, nv,
			      fEdidRejected, fNumModes);
			IOFree(valid, sizeof(intelxeedid::Mode) * intelxeedid::kMaxModes);
		}
	}
	if (!fUma && !fNumModes) {
		fNumModes = intelxeedid::fallbackDriverModes(pn, fModes, intelxeedid::kMaxDriverModes);
		FBLOG("modes: no usable EDID modes, the fixed table: %d modes", fNumModes);
	}
	if (fUma) {
		// Keep the firmware timing for native and scaled modes.
		fNumModes = 1;
		fModes[0] = {(uint16_t)fWidth, (uint16_t)fHeight, fVT, fRefreshMilliHz, fRefreshMilliHz, intelxeedid::kWhyFirmware, false, 0};
		if (fScaling && fHomeOwned == 1 && fWidth == 2880 && fHeight == 1920) {
			for (const auto &size : intelxescale::umaCanvases) {
				if (fNumModes >= intelxeedid::kMaxDriverModes) break;
				auto &m = fModes[fNumModes++];
				m = fModes[0]; m.w = (uint16_t)size.w; m.h = (uint16_t)size.h;
			}
		}
		fFirstVariable = xefbmode::appendVariable(fModes, fNumModes, pn.vrr && gVrrModes, fNativeRange);
	}
	// The pipe still runs the firmware's timing, so the current (and startup) mode is the firmware's entry, which is not
	// id 1 when an EDID rate above it sorted first (165 Hz before the GOP's 59.99 Hz on a 3440x1440 panel). Reporting 1
	// told WindowServer it already had that rate: its setDisplayMode(1) returned early and the panel stayed at 60 Hz.
	for (int i = 0; i < fNumModes; i++)
		if (fModes[i].why == intelxeedid::kWhyFirmware && fModes[i].w == fWidth && fModes[i].h == fHeight) {
			fMode = (IODisplayModeID)(i + 1);
			break;
		}
	if (fMode != 1) FBLOG("modes: current mode %d (the firmware's timing)", (int)fMode);
	fPclkMax = fPclk;
	for (int i = 0; i < fNumModes; i++)
		if ((uint64_t)fModes[i].pclkKhz * 1000 > fPclkMax) fPclkMax = (uint64_t)fModes[i].pclkKhz * 1000;
	if (fPclkMax > fPclk) FBLOG("modes: rates above the firmware's up to %llu kHz (M/N on the trained link)", fPclkMax / 1000);
	// IntelXeFBModes: one line per size, "WxH: id=Hz ..." (the ids debug.intelxefb_mode takes)
	const size_t cap = 6144;
	char *b = (char *)IOMallocZero(cap);
	if (!b) return;
	size_t n = 0;
	for (int i = 0; i < fNumModes && n + 64 < cap; i++) {
		const intelxeedid::DriverMode &d = fModes[i];
		if (!i || d.w != fModes[i - 1].w || d.h != fModes[i - 1].h)
			n += (size_t)snprintf(b + n, cap - n, "%s%ux%u%s:", i ? "; " : "", d.w, d.h, d.stretched ? " (stretched)" : "");
		n += (size_t)snprintf(b + n, cap - n, " %d=%u.%02u", i + 1, d.milliHz / 1000, (d.milliHz % 1000) / 10);
	}
	setProperty("IntelXeFBModes", b);
	snprintf(b, cap, "%s: %d probed, %u valid, %u refused, %d driver modes", fModesFromEdid ? "EDID" : "fixed table",
	         fEdidParse ? fEdidParse->count : 0, fEdidValid, fEdidRejected, fNumModes);
	setProperty("IntelXeFBEdidModes", b);
	// the log: one line per size
	for (int i = 0; i < fNumModes;) {
		int j = i;
		n = (size_t)snprintf(b, cap, "%ux%u%s:", fModes[i].w, fModes[i].h, fModes[i].stretched ? " stretched" : "");
		for (; j < fNumModes && fModes[j].w == fModes[i].w && fModes[j].h == fModes[i].h && n + 48 < cap; j++)
			n += (size_t)snprintf(b + n, cap - n, " %d=%u.%02u(%s)", j + 1, fModes[j].milliHz / 1000, (fModes[j].milliHz % 1000) / 10,
			              intelxeedid::whyName(fModes[j].why));
		FBLOG("modes: %s", b);
		i = j;
	}
	IOFree(b, cap);
}

// ---- second display pipe (docs/design/DESIGN-second-pipe.md) -----------------------------------------------------
// Behind -intelxefb_pipeb / NVRAM intelxefb-pipeb=1 (fPipeBAllowed), except the dry run (pipeBPlanText), which only
// reads registers. Untested on hardware: the test machine has one monitor.

// The second pipe's framebuffer: a second IOFramebuffer on the same GPU and IOGraphics controller (the first one's
// IOFBDependentID, index 1). A subclass of IntelXeFramebuffer only so that NMXAccel, which watches
// serviceMatching("IntelXeFramebuffer") and slots heads by IOFBDependentIndex, takes it as head 1; it overrides every
// IOFramebuffer method the first one overrides and uses none of its state. One mode (the sink's), the sink's EDID, a VBL
// timer on the pipe's frame counter (no vblank interrupt for this pipe), its surface for nvScanoutInfo (NMXAccel's copy
// path), no hardware cursor, no flips, no VRR, no gamma, no detailed timings.
// Published at the first framebuffer's start, disconnected (Apple's model: every framebuffer of a GPU exists from the
// start, a monitor arriving or leaving is a connection change; DESIGN-multihead-accel.md §2, §5). IOGraphics' protocol
// for that (SDK IOKit/graphics/IOGraphicsTypes.h, IOFramebuffer.h; IOGraphics IOFramebuffer.cpp):
//  * getAttributeForConnection(0, kConnectionCheckEnable) is how IOFramebuffer::open and ::updateOnline decide whether the
//    framebuffer is online (IOFramebuffer.cpp updateOnline: "nowOnline = !dead && (err || connectEnabled)"); offline, no
//    IODisplayConnect/IODisplay is created (displaysOnline), so WindowServer sees no display (IOGraphicsLib IOFBGetState:
//    online = IODisplayForFramebuffer). kConnectionEnable reads the same.
//  * Offline, updateOnline takes the mode whose timing is kIOTimingIDApple_0x0_0hz_Offline as offlineMode, and
//    processConnectChange sets it when the display goes ("this timing will take the display off-line", IOGraphicsTypes.h;
//    IONDRVFramebuffer's kConnectionCheckEnable is "online = !searchOfflineMode()"). So the mode list is that mode alone
//    while disconnected and the sink's mode alone while connected (intelxeplan::secondFbMode).
//  * A change is reported with the connect interrupt (registerForInterruptType(kIOFBConnectInterruptType): IOFramebuffer's
//    connectChangeInterrupt bumps the controller's fConnectChange and starts its work; IOGraphics then calls
//    processConnectChange on every framebuffer of the controller, which asks kConnectionChanged (here: nothing to probe,
//    connScan already ran) and kConnectionCheckEnable again). hasDDCConnect / kConnectionSupportsHLDDCSense only while
//    connected, so IODisplay reads the sink's EDID through getDDCBlock.
// The connection state is also published as IntelXeFBConnected (ioreg, NMXAccel's and NMXAGDC's head diagnostics).
class IntelXeFramebufferPipe : public IntelXeFramebuffer {
	OSDeclareDefaultStructors(IntelXeFramebufferPipe)
	IntelXeFramebuffer *bOwner = nullptr;
	IOLock *bLock = nullptr;           // serializes bMem/bMap/bPhys/bT/bRB/bEdid/bConnected across threads
	int bPipe = -1;
	uint32_t bRB = 0;
	intelxeplan::Timing bT = {};
	IOPhysicalAddress bPhys = 0;
	IOMemoryMap *bMap = nullptr;
	IOBufferMemoryDescriptor *bMem = nullptr;
	uint8_t bEdid[kEdidMax] = {};
	uint32_t bEdidLen = 0;
	volatile bool bConnected = false, bStopping = false;
	struct BIrq { IOFBInterruptProc proc; OSObject *target; void *ref; };
	static constexpr int kBVbl = 4;
	BIrq bVbl[kBVbl] = {}, bConnect = {};
	volatile bool bVblOn[kBVbl] = {};
	thread_call_t bVblTimer = nullptr;
	uint32_t bLastFrame = 0;
	volatile uint32_t bPowerOrd = 2;
	uint64_t bFrameUs() const { return (bT.clock && bT.htotal && bT.vtotal) ? (uint64_t)bT.htotal * bT.vtotal * 1000ull / bT.clock : 16667; }
	uint32_t bRefresh16() const { return (bT.htotal && bT.vtotal) ? (uint32_t)(((uint64_t)bT.clock * 1000 << 16) / ((uint64_t)bT.htotal * bT.vtotal)) : 60u << 16; }
	// polled twice a frame: the frame counter changing is the vblank (a free tick while nothing is lit)
	static void bVblFire(thread_call_param_t p0, thread_call_param_t) {
		IntelXeFramebufferPipe *me = (IntelXeFramebufferPipe *)p0;
		if (me->bStopping) return;
		const uint32_t f = me->bOwner ? me->bOwner->pipeBFrame() : 0;
		if (f != me->bLastFrame || !me->bConnected || !f) {
			me->bLastFrame = f;
			for (int i = 0; i < kBVbl; i++) if (me->bVbl[i].proc && me->bVblOn[i]) me->bVbl[i].proc(me->bVbl[i].target, me->bVbl[i].ref);
		}
		uint64_t d;
		clock_interval_to_deadline((uint32_t)(me->bConnected ? me->bFrameUs() / 2 : me->bFrameUs()), kMicrosecondScale, &d);
		if (!me->bStopping) thread_call_enter_delayed(me->bVblTimer, d);
	}
	// IONDRVFramebuffer::ndrvSetPowerState's order, as the first framebuffer's powerApply (without its recovery paths)
	void bPowerApply(uint32_t to, bool family) {
		if (to > 2) to = 2;
		const uint32_t from = bPowerOrd;
		if (to == from) return;
		IOIndex post = 0;
		if (from == 2) { if (family) handleEvent(kIOFBNotifyWillPowerOff); post = kIOFBNotifyDidPowerOff; if (bOwner) bOwner->pipeBBlank(true); }
		else if (to == 2) { if (family) handleEvent(kIOFBNotifyWillPowerOn); post = kIOFBNotifyDidPowerOn; }
		if (to == 0 && family) handleEvent(kIOFBNotifyWillSleep, (void *) true);
		bPowerOrd = to;
		if (from == 0 && family) handleEvent(kIOFBNotifyDidWake, (void *) true);
		if (post) {
			if (family) handleEvent(post);
			if (post == kIOFBNotifyDidPowerOn && bOwner) bOwner->pipeBBlank(false);
		}
		FBLOG("second framebuffer: power %u -> %u%s", from, to, family ? "" : " (before WindowServer's open)");
	}
	// NMXAGDC answers IOPresentment's link-configuration and plane-scaler queries for this head from it (as for the
	// first framebuffer: publishTiming), and NMXAccel bounds a present's wait by the flip wait
	// (docs/design/DESIGN-multihead-accel.md). Layout: tag, pixel clock in Hz, h visible/sync start/sync end/total, the
	// same vertically, refresh in mHz, h and v sync positive.
	void bPublishTiming(const intelxeplan::Timing &t) {
		const uint32_t tm[13] = { 0x4b350001u, t.clock * 1000u, t.hdisplay, t.hsyncStart, t.hsyncEnd, t.htotal, t.vdisplay,
		                          t.vsyncStart, t.vsyncEnd, t.vtotal, intelxeplan::refreshMilliHz(t), t.phsync ? 1u : 0u, t.pvsync ? 1u : 0u };
		if (OSData *d = OSData::withBytes(tm, sizeof tm)) { setProperty("NVRMTiming", d); d->release(); }
		const uint64_t frameUs = (t.clock && t.htotal && t.vtotal) ? (uint64_t)t.htotal * t.vtotal * 1000ull / t.clock : 16667;
		setProperty("NVRMFlipWaitUs", (unsigned long long)(frameUs * 5 / 4), 32);
	}
public:
	bool init(OSDictionary *dict = nullptr) override {
		if (!IOFramebuffer::init(dict)) return false;
		bLock = IOLockAlloc();
		return bLock != nullptr;
	}
	void free() override {
		if (bLock) { IOLockFree(bLock); bLock = nullptr; }
		IntelXeFramebuffer::free();
	}
	// Before any sink (IntelXeFB's start): the placeholder timing (intelxeplan::offlineTiming), no surface, no EDID,
	// disconnected. pipe is the pipe a sink will be lit on.
	void configureOffline(IntelXeFramebuffer *owner, int pipe) {
		IOMemoryMap *oldMap = nullptr;
		IOBufferMemoryDescriptor *oldMem = nullptr;
		const intelxeplan::Timing t = intelxeplan::offlineTiming();
		if (bLock) IOLockLock(bLock);
		bOwner = owner; bPipe = pipe; bT = t; bRB = (t.hdisplay * 4 + 63) & ~63u; bPhys = 0;
		oldMap = bMap; bMap = nullptr;
		oldMem = bMem; bMem = nullptr;
		bEdidLen = 0;
		bConnected = false;
		if (bLock) IOLockUnlock(bLock);
		OSSafeReleaseNULL(oldMap);
		OSSafeReleaseNULL(oldMem);
		bPublishTiming(t);
		setProperty("IntelXeFBConnected", false);
	}
	// A sink lit on the pipe (before setConnected(true)). Returns whether it is another sink than the last one configured
	// (EDID, timing or surface), which a connected head must report even without a connection change.
	bool configure(IntelXeFramebuffer *owner, int pipe, const intelxeplan::Timing &t, uint32_t rb, IOPhysicalAddress phys,
	               IOMemoryMap *map, const uint8_t *edid, uint32_t edidLen, IOBufferMemoryDescriptor *mem = nullptr) {
		const uint32_t len = edidLen <= kEdidMax ? edidLen : 0;
		IOMemoryMap *oldMap = nullptr;
		IOBufferMemoryDescriptor *oldMem = nullptr;
		if (bLock) IOLockLock(bLock);
		const bool changed = !intelxeplan::sameTiming(t, bT) || rb != bRB || phys != bPhys || mem != bMem || len != bEdidLen || (len && bcmp(edid, bEdid, len));
		bOwner = owner; bPipe = pipe; bT = t; bRB = rb; bPhys = phys;
		if (map != bMap) { if (map) map->retain(); oldMap = bMap; bMap = map; }
		if (mem != bMem) { if (mem) mem->retain(); oldMem = bMem; bMem = mem; }
		bEdidLen = len;
		if (bEdidLen) bcopy(edid, bEdid, bEdidLen);
		if (bLock) IOLockUnlock(bLock);
		OSSafeReleaseNULL(oldMap);
		OSSafeReleaseNULL(oldMem);
		bPublishTiming(t);
		return changed;
	}
	// kConnectionCheckEnable / kConnectionEnable and the mode list follow it; the connect interrupt makes IOGraphics probe
	// the connection again (only for a real change: intelxeplan::secondFbReport). The last sink's timing, EDID and surface
	// stay while disconnected (nvScanoutInfo answers not-ready, hasDDCConnect false).
	void setConnected(bool on, bool sinkChanged = false) {
		if (bLock) IOLockLock(bLock);
		const bool was = bConnected;
		bConnected = on;
		if (bLock) IOLockUnlock(bLock);
		setProperty("IntelXeFBConnected", on);
		if (!intelxeplan::secondFbReport(was, on, sinkChanged)) {
			FBLOG("second framebuffer: display still %s (nothing reported)", on ? "connected" : "disconnected");
			return;
		}
		FBLOG("second framebuffer: display %s%s%s", on ? "connected" : "disconnected", was && on ? " (another sink)" : "",
		      bConnect.proc ? ", connect interrupt raised" : " (IOGraphics has not opened it: read at its open)");
		if (bConnect.proc) bConnect.proc(bConnect.target, bConnect.ref);
	}
	bool connected() const { return bConnected; }
	IOService *probe(IOService *, SInt32 *) override { return nullptr; }   // never matched: created by the first framebuffer
	bool start(IOService *provider) override {
		if (!bOwner || bPipe < 0) return false;
		setProperty("IOFBDependentID", 0x4235383046420001ull, 64);   // the first framebuffer's: one IOGraphics controller
		setProperty("IOFBDependentIndex", 1ull, 32);
		setProperty("IntelXeFBPipe", (unsigned long long)bPipe, 32);
		setProperty("IntelXeFBConnected", (bool)bConnected);
		if (!IOFramebuffer::start(provider)) return false;   // registers the service
		bVblTimer = thread_call_allocate(bVblFire, this);
		if (bVblTimer) { uint64_t d; clock_interval_to_deadline((uint32_t)bFrameUs(), kMicrosecondScale, &d); thread_call_enter_delayed(bVblTimer, d); }
		registerPowerDriver(this, kPowerStates, 3);
		changePowerStateTo(1);
		FBLOG("second framebuffer published: pipe %c, %s, %ux%u, %u kHz", 'A' + bPipe, bConnected ? "connected" : "disconnected (placeholder mode)",
		      bT.hdisplay, bT.vdisplay, bT.clock);
		return true;
	}
	void stop(IOService *provider) override {
		bStopping = true;
		if (bVblTimer) { thread_call_cancel(bVblTimer); while (!thread_call_free(bVblTimer)) { thread_call_cancel(bVblTimer); IOSleep(5); } bVblTimer = nullptr; }
		IOMemoryMap *oldMap = nullptr;
		IOBufferMemoryDescriptor *oldMem = nullptr;
		if (bLock) IOLockLock(bLock);
		bConnected = false;
		oldMap = bMap; bMap = nullptr;
		oldMem = bMem; bMem = nullptr;
		bPhys = 0;
		if (bLock) IOLockUnlock(bLock);
		OSSafeReleaseNULL(oldMap);
		OSSafeReleaseNULL(oldMem);
		IOFramebuffer::stop(provider);
	}
	IOReturn enableController() override { return kIOReturnSuccess; }
	bool isConsoleDevice() override { return false; }
	void systemWillShutdown(IOOptionBits spec) override { IOFramebuffer::systemWillShutdown(spec); }
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override {
		if (aperture != kIOFBSystemAperture) return nullptr;
		IOBufferMemoryDescriptor *mem = nullptr;
		IOPhysicalAddress phys = 0;
		IOPhysicalLength len = 0;
		if (bLock) IOLockLock(bLock);
		if (bMem) {
			mem = bMem;
			mem->retain();
		} else if (bPhys) {
			phys = bPhys;
			len = (IOPhysicalLength)bRB * bT.vdisplay;
		}
		if (bLock) IOLockUnlock(bLock);
		if (mem) return reinterpret_cast<IODeviceMemory *>(mem);
		if (!phys) return nullptr;
		return IODeviceMemory::withRange(phys, len);
	}
	IODeviceMemory *getVRAMRange() override { return getApertureRange(kIOFBSystemAperture); }
	const char *getPixelFormats() override { return IO32BitDirectPixels "\0"; }
	// one mode: the sink's while connected, the offline mode while not (intelxeplan::secondFbMode). The offline mode keeps
	// the last (or placeholder) size, so a pixel query or a setDisplayMode of it is always answerable.
	IOItemCount getDisplayModeCount() override { return 1; }
	IOReturn getDisplayModes(IODisplayModeID *modes) override { modes[0] = intelxeplan::secondFbMode(bConnected); return kIOReturnSuccess; }
	IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info) override {
		if (!intelxeplan::secondFbModeValid(mode) || !info) return kIOReturnBadArgument;
		bzero(info, sizeof(*info));
		info->nominalWidth = bT.hdisplay; info->nominalHeight = bT.vdisplay; info->refreshRate = bRefresh16();
		info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | (mode == intelxeplan::kSecondModeSink ? kDisplayModeDefaultFlag : 0);
		return kIOReturnSuccess;
	}
	IOReturn validateDetailedTiming(void *, IOByteCount) override { return kIOReturnUnsupported; }
	IOReturn setDetailedTimings(OSArray *) override { return kIOReturnUnsupported; }
	UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
	IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation *pi) override {
		if (!intelxeplan::secondFbModeValid(mode) || depth != 0 || aperture != kIOFBSystemAperture || !pi) return kIOReturnUnsupportedMode;
		bzero(pi, sizeof(*pi));
		pi->bytesPerRow = bRB; pi->bitsPerPixel = 32; pi->pixelType = kIORGBDirectPixels;
		pi->componentCount = 3; pi->bitsPerComponent = 8;
		pi->componentMasks[0] = 0x00FF0000; pi->componentMasks[1] = 0x0000FF00; pi->componentMasks[2] = 0x000000FF;
		strlcpy(pi->pixelFormat, IO32BitDirectPixels, sizeof(pi->pixelFormat));
		pi->activeWidth = bT.hdisplay; pi->activeHeight = bT.vdisplay;
		return kIOReturnSuccess;
	}
	IOReturn getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth) override { *mode = intelxeplan::secondFbMode(bConnected); *depth = 0; return kIOReturnSuccess; }
	IOReturn getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth) override { return getCurrentDisplayMode(mode, depth); }
	IOReturn getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info) override {
		if (!intelxeplan::secondFbModeValid(mode) || !info) return kIOReturnUnsupportedMode;
		bzero(info, sizeof(*info));
		if (mode == intelxeplan::kSecondModeOffline) {   // what IOFramebuffer::updateOnline looks for: no detailed timing
			info->appleTimingID = kIOTimingIDApple_0x0_0hz_Offline;
			return kIOReturnSuccess;
		}
		info->appleTimingID = kIOTimingIDInvalid;
		info->flags = kIODetailedTimingValid;
		IODetailedTimingInformationV2 &d = info->detailedInfo.v2;
		d.pixelClock = d.minPixelClock = d.maxPixelClock = (uint64_t)bT.clock * 1000;
		d.horizontalActive = bT.hdisplay; d.horizontalBlanking = bT.htotal - bT.hdisplay;
		d.horizontalSyncOffset = bT.hsyncStart - bT.hdisplay; d.horizontalSyncPulseWidth = bT.hsyncEnd - bT.hsyncStart;
		d.verticalActive = bT.vdisplay; d.verticalBlanking = bT.vtotal - bT.vdisplay;
		d.verticalSyncOffset = bT.vsyncStart - bT.vdisplay; d.verticalSyncPulseWidth = bT.vsyncEnd - bT.vsyncStart;
		return kIOReturnSuccess;
	}
	// the offline mode is what processConnectChange sets when the display goes: nothing to do, the pipe is already down
	IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) override {
		return intelxeplan::secondFbModeValid(mode) && depth == 0 ? kIOReturnSuccess : kIOReturnUnsupported;
	}
	IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
	IOItemCount getConnectionCount() override { return 1; }
	IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **iref) override {
		if (type == kIOFBVBLInterruptType) {
			for (int i = 0; i < kBVbl; i++) if (!bVbl[i].proc) { bVbl[i] = { proc, target, ref }; bVblOn[i] = true; if (iref) *iref = &bVbl[i]; return kIOReturnSuccess; }
			return kIOReturnNoResources;
		}
		if (type == kIOFBConnectInterruptType) { bConnect = { proc, target, ref }; if (iref) *iref = &bConnect; return kIOReturnSuccess; }
		return kIOReturnUnsupported;
	}
	IOReturn unregisterInterrupt(void *iref) override {
		for (int i = 0; i < kBVbl; i++) if (iref == &bVbl[i]) { bVblOn[i] = false; bVbl[i] = {}; }
		if (iref == &bConnect) bConnect = {};
		return kIOReturnSuccess;
	}
	IOReturn setInterruptState(void *iref, UInt32 state) override {
		for (int i = 0; i < kBVbl; i++) if (iref == &bVbl[i]) bVblOn[i] = state != 0;
		return kIOReturnSuccess;
	}
	IOReturn setCursorImage(void *) override { return kIOReturnUnsupported; }
	IOReturn setCursorState(SInt32, SInt32, bool) override { return kIOReturnUnsupported; }
	IOReturn setGammaTable(UInt32, UInt32, UInt32, void *) override { return kIOReturnSuccess; }
	IOReturn setCLUTWithEntries(IOColorEntry *, UInt32, UInt32, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn setApertureEnable(IOPixelAperture, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override {
		return IOFramebuffer::newUserClient(owningTask, securityID, type, handler);
	}
	IOReturn setPowerState(unsigned long ordinal, IOService *device) override {
		if (opened) return IOFramebuffer::setPowerState(ordinal, device);   // acknowledged by IOGraphics' power work
		bPowerApply((uint32_t)ordinal, false);                            // not in the controller's list before open
		return kIOPMAckImplied;
	}
	unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override { return (domainState & kIOPMPowerOn) ? 2 : 0; }
	unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override { return (domainState & kIOPMPowerOn) ? 2 : 0; }
	IOReturn setAttribute(IOSelect attribute, uintptr_t value) override {
		if (attribute == kIOWindowServerActiveAttribute) return kIOReturnSuccess;
		if (attribute == kIOPowerAttribute || attribute == kIODriverPowerAttribute) { bPowerApply((uint32_t)value, true); return kIOReturnSuccess; }
		return IOFramebuffer::setAttribute(attribute, value);
	}
	IOReturn getAttribute(IOSelect attribute, uintptr_t *value) override {
		if (attribute == kIOWindowServerActiveAttribute) { if (value) *value = 1; return kIOReturnSuccess; }
		if (attribute == kIOHardwareCursorAttribute) { if (value) *value = 0; return kIOReturnSuccess; }
		return IOFramebuffer::getAttribute(attribute, value);
	}
	IOReturn setAttributeForConnection(IOIndex idx, IOSelect attribute, uintptr_t value) override {
		switch (attribute) {
		case kConnectionPower: case kConnectionColorModesSupported: case kConnectionColorDepthsSupported:
		case kConnectionControllerColorDepth: case kConnectionControllerDepthsSupported: case kConnectionColorMode:
		case kConnectionDisplayFlags: case kConnectionFlags:
			return kIOReturnSuccess;
		default: return IOFramebuffer::setAttributeForConnection(idx, attribute, value);
		}
	}
	IOReturn getAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t *value) override {
		if (idx != 0) return kIOReturnBadArgument;
		if (attr == kConnectionSupportsHLDDCSense) return bEdidLen && bConnected ? kIOReturnSuccess : kIOReturnUnsupported;
		// processConnectChange asks it first (value may be NULL): the hardware was probed already (connScan before
		// setConnected), so there is nothing to sense again. The post-wake probe likewise.
		if (attr == kConnectionChanged || attr == kConnectionPostWake) return kIOReturnSuccess;
		if (!value) return kIOReturnBadArgument;
		switch (attr) {
		case kConnectionEnable: case kConnectionCheckEnable: *value = bConnected ? 1 : 0; return kIOReturnSuccess;
		case kConnectionFlags: *value = 0; return kIOReturnSuccess;
		case kConnectionColorModesSupported: case kConnectionColorMode: *value = 0x00000001; return kIOReturnSuccess;
		case kConnectionColorDepthsSupported: case kConnectionControllerColorDepth: case kConnectionControllerDepthsSupported:
			*value = 0x00000002; return kIOReturnSuccess;
		default: return IOFramebuffer::getAttributeForConnection(idx, attr, value);
		}
	}
	bool hasDDCConnect(IOIndex idx) override { return idx == 0 && bEdidLen && bConnected; }
	IOReturn getDDCBlock(IOIndex idx, UInt32 block, IOSelect type, IOOptionBits, UInt8 *data, IOByteCount *length) override {
		if (idx != 0 || type != kIODDCBlockTypeEDID || !data || !length || block < 1 || block * 128 > bEdidLen) return kIOReturnUnsupported;
		IOByteCount n = *length < 128 ? *length : 128;
		bcopy(bEdid + (block - 1) * 128, data, n); *length = n;
		return kIOReturnSuccess;
	}
	// NMXAccel's copy path (nvScanoutInfo, NVRMVramRequest v2); its VRAM requests go to the first framebuffer. Nothing
	// that would act on the first pipe (nmxScanout, nmxPipeGamma, nmxVrrStamp, the guard) is answered here.
	IOReturn callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4) override {
		if (fn && fn->isEqualTo("nvScanoutInfo")) {
			NVRMVramRequest *r = (NVRMVramRequest *)p1;
			if (!r || r->version != 2) return kIOReturnBadArgument;
			if (bLock) IOLockLock(bLock);
			const bool ready = bMap && bConnected;
			if (ready) {
				r->kva = (void *)bMap->getVirtualAddress(); r->phys = bPhys; r->actualSize = (unsigned long long)bRB * bT.vdisplay;
				r->width = bT.hdisplay; r->height = bT.vdisplay; r->pitch = bRB;
			}
			if (bLock) IOLockUnlock(bLock);
			return ready ? kIOReturnSuccess : kIOReturnNotReady;
		}
		if (fn && bOwner && (fn->isEqualTo("nvAllocVram") || fn->isEqualTo("nvFreeVram") || fn->isEqualTo("intelxefbRunGated")))
			return bOwner->callPlatformFunction(fn, wait, p1, p2, p3, p4);
		if (fn && (fn->isEqualTo("nmxScanout") || fn->isEqualTo("nmxPipeGamma") || fn->isEqualTo("nmxPipeCtm") || fn->isEqualTo("nmxVrrStamp") || fn->isEqualTo("intelxefbGuardAccel")))
			return kIOReturnUnsupported;
		return IOFramebuffer::callPlatformFunction(fn, wait, p1, p2, p3, p4);
	}
	IOReturn connectFlags(IOIndex, IODisplayModeID mode, IOOptionBits *flags) override {
		if (flags) *flags = !intelxeplan::secondFbModeValid(mode) ? 0 : kDisplayModeValidFlag | kDisplayModeSafeFlag |
		                    (mode == intelxeplan::kSecondModeSink ? kDisplayModeDefaultFlag : 0);
		return kIOReturnSuccess;
	}
};
OSDefineMetaClassAndStructors(IntelXeFramebufferPipe, IntelXeFramebuffer)

namespace {
// PORT_CLOCK_CTL (intel_cx0_phy_regs.h XELPDP_PORT_CLOCK_CTL): A 0x640E0, TC n 0x16F260 + (n - 1) x 0x200
constexpr uint32_t portClockCtl(int port) { return port < 3 ? 0x640E0u + (uint32_t)port * 0x100u : 0x16F260u + (uint32_t)(port - 3) * 0x200u; }
constexpr uint32_t SSC_ENABLE_PLLB = 1u << 0;
constexpr uint32_t HSW_PWR_WELL_CTL2 = 0x45404, SKL_FUSE_STATUS = 0x42000;
constexpr uint32_t TR_(int t, uint32_t a) { return a + (uint32_t)t * 0x1000u; }
// a text buffer for the dry run
struct Txt {
	char *b; int n, len;
	__attribute__((format(printf, 2, 3))) void p(const char *fmt, ...) {
		if (len >= n - 1) return;
		va_list ap;
		va_start(ap, fmt);
		const int k = vsnprintf(b + len, (size_t)(n - len), fmt, ap);
		va_end(ap);
		if (k > 0) len = len + k < n - 1 ? len + k : n - 1;
	}
};
const char *same(uint32_t a, uint32_t b) { return a == b ? "match" : "DIFF"; }
}

// The registers the plan starts from (read only; the second pipe's own registers only while its power well is on)
void IntelXeFramebuffer::planLive(intelxeplan::LiveState *s, int pipeB) const
{
	using namespace intelxeplan;
	const int p = fPipe;
	*s = {};
	s->pipeA = p;
	s->htotal = rd(TR_(p, 0x60000)); s->hblank = rd(TR_(p, 0x60004)); s->hsync = rd(TR_(p, 0x60008));
	s->vtotal = rd(TR_(p, 0x6000C)); s->vblank = rd(TR_(p, 0x60010)); s->vsync = rd(TR_(p, 0x60014));
	s->scl = rd(TRANS_SET_CONTEXT_LATENCY(p)); s->pipesrc = rd(TR_(p, 0x6001C)); s->funcCtl = rd(TRANS_DDI_FUNC_CTL(p));
	s->transconf = rd(TRANSCONF(p));
	s->dataM = rd(TRANS_DATA_M1(p)); s->dataN = rd(TRANS_DATA_N1(p)); s->linkM = rd(TRANS_LINK_M1(p)); s->linkN = rd(TRANS_LINK_N1(p));
	s->linetime = rd(WM_LINETIME(p));
	const uint32_t sel = (s->funcCtl >> 27) & 0xF;
	s->valfreq = sel ? rd(DDI_CLK_VALFREQ((int)sel - 1)) : 0;
	s->planeCtl = rd(PLANE_CTL(p)); s->planeSize = rd(PLANE_SIZE(p)); s->planeBufCfg = rd(PLANE_BUF_CFG1(p));
	s->curBufCfg = rd(CUR_BUF_CFG(p)); s->curCtl = rd(CURCNTR(p));
	for (int l = 0; l < kWmLevels; l++) s->planeWm[l] = rd(TR_(p, 0x70240) + (uint32_t)l * 4);
	s->planeWmTrans = rd(TR_(p, 0x70268));
	s->mbusCtl = rd(MBUS_CTL);
	s->dbox[p] = rd(PIPE_MBUS_DBOX_CTL(p));
	s->pwCtl2 = rd(HSW_PWR_WELL_CTL2);
	if (pipeB >= 0 && pipeB < 4 && (s->pwCtl2 & pwState(pipePowerWell(pipeB)))) {
		s->transconfB = rd(TRANSCONF(pipeB));
		s->dbox[pipeB] = rd(PIPE_MBUS_DBOX_CTL(pipeB));
	}
	for (int i = 0; i < kNumSlices; i++) s->dbufCtl[i] = rd(DBUF_CTL_S(i));
	s->pmd0 = rd(PMDEMAND0); s->pmd1 = rd(PMDEMAND1); s->cdclkCtl = rd(0x46000);
	s->lat01 = rd(0x45780); s->lat23 = rd(0x45784); s->lat45 = rd(0x45788); s->latSagv = rd(0x4578C);
	s->memGlobal = rd(MTL_MEM_SS_INFO_GLOBAL);
	const uint32_t points = (s->memGlobal >> 8) & 0xF;
	for (uint32_t i = 0; i < points && i < 8; i++) s->qgvLow[i] = rd(MTL_MEM_SS_INFO_QGV_POINT_LOW((int)i));
}

// The sink's mode for the second pipe: the EDID's modes checked as i915 checks a DP mode (intelxeedid::modeValid with the
// sink's DPCD rate and lanes, 24 bpp, BMG's 1305.6 MHz dotclock), sorted as drm_mode_sort (the preferred one first),
// the first one whose surface fits a 4096x2304 buffer
bool IntelXeFramebuffer::connMode(Conn &c, intelxeedid::Result *res)
{
	c.modeOk = false;
	c.name[0] = 0;
	if (!res || c.edidLen < 128 || !intelxeedid::parse(c.edid, c.edidLen, res)) return false;
	for (int d = 54; d <= 108; d += 18)   // the monitor-name descriptor (tag 0xFC)
		if (!c.edid[d] && !c.edid[d + 1] && c.edid[d + 3] == 0xFC) {
			for (int i = 0; i < 13 && c.edid[d + 5 + i] != 0x0A; i++) c.name[i] = (char)c.edid[d + 5 + i];
			break;
		}
	intelxeedid::Sink sk = {};
	sk.maxDotclk = (fUma && fCdclkKhz) ? (int)(fCdclkKhz * 2) : 1305600;
	sk.linkRate = (int)intelxeplan::umin(intelxeplan::rateFromBwCode(c.dpcd[1]), 810000);
	uint32_t maxLanes = intelxeplan::umin(c.dpcd[2] & 0x1Fu, 4);
	if (fUma && c.tcMaxLanes) maxLanes = intelxeplan::umin(maxLanes, c.tcMaxLanes);
	sk.lanes = (int)maxLanes;
	sk.bpp = 24; sk.interlace = false; sk.ycbcr420 = false; sk.displayVer = 14;
	if (sk.linkRate < 162000 || sk.lanes < 1) return false;
	const size_t vsize = sizeof(intelxeedid::Mode) * intelxeedid::kMaxModes;
	intelxeedid::Mode *valid = (intelxeedid::Mode *)IOMallocZero(vsize);
	if (!valid) return false;
	int nv = 0;
	for (int i = 0; i < res->count && nv < intelxeedid::kMaxModes; i++) {
		const intelxeedid::Mode &m = res->modes[i];
		if (intelxeedid::modeValid(m, sk) != intelxeedid::kOk || (m.flags & intelxeedid::kInterlace)) continue;
		if (m.hdisplay > (int)kScalerMaxW || m.vdisplay > (int)kScalerMaxH) continue;
		valid[nv++] = m;
	}
	intelxeedid::sort(valid, nv);
	if (nv) {
		const intelxeedid::Mode &m = valid[0];
		c.mode = { (uint32_t)m.clock, (uint32_t)m.hdisplay, (uint32_t)m.hsync_start, (uint32_t)m.hsync_end, (uint32_t)m.htotal,
		           (uint32_t)m.vdisplay, (uint32_t)m.vsync_start, (uint32_t)m.vsync_end, (uint32_t)m.vtotal,
		           (m.flags & intelxeedid::kPHSync) != 0, (m.flags & intelxeedid::kPVSync) != 0 };
		c.modeOk = intelxeplan::timingSane(c.mode);
	}
	IOFree(valid, vsize);
	return c.modeOk;
}

// Every BMG port but the panel's: SDE hotplug live -> its AUX channel (power requested as probeEdid does,
// xelpdp_aux_power_well_enable), DPCD receiver caps (drm_dp_read_dpcd_caps with the extended caps), SINK_COUNT of a
// branch device (a DP-to-HDMI converter counts only with a sink behind it), the EDID, the mode. A live port that does
// not answer on AUX is not a DP sink (native HDMI is out of scope) and is left alone. The lit second pipe's port is only
// checked for its hotplug bit. Caller holds fPipeBLock.
void IntelXeFramebuffer::connScan()
{
	using namespace intelxeplan;
	if (!fRegs || fPipe < 0) return;
	if (fUma) {
		// Same lock order as pipeBOn: fPipeBLock -> fDispLock. The first
		// TCSS connect already uses the PHY bus, before link.runNew().
		dispLock();
		if (fStopping || fSysSuspended || fRestorePending || !psrBusReadyLocked("tc-scan")) {
			fConnScanned = false;
			dispUnlock();
			return;
		}
	}
	const uint32_t sel = (rd(TRANS_DDI_FUNC_CTL(fPipe)) >> 27) & 0xF;
	intelxeedid::Result *res = (intelxeedid::Result *)IOMallocZero(sizeof(intelxeedid::Result));
	if (fUma) {
		const uint32_t picaIsr = rd(intelxetc::kPicaInterruptIsr);
		auto rdFn = [this](uint32_t off) { return rd(off); };
		auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
		auto delayFn = [](uint32_t us) { if (us >= 1000u) IOSleep((us + 999u) / 1000u); else IODelay(us); };
		for (int i = 0; i < kNumPorts; i++) {
			Conn &c = fConn[i];
			Port p;
			(void)portInfo(kPorts[i], &p);
			const bool was = c.dp;
			c.port = p.port;
			c.panel = (p.port == kPortA) || sel == p.ddiSel || (fAux && fAux == p.aux);
			if (c.panel || p.port < kPortTc1) { c.live = false; c.dp = false; continue; }
			const int tcPort = p.port - kPortTc1;
			// Display 14.00 (xelpdp_tc_phy_hpd_live_status): rely solely on PICAINTERRUPT_ISR DP-Alt bit so pure
			// USB-C DP monitors starting in TCCOLD (FIA == 0xFFFFFFFF) can wake TCSS via tcPhyConnect().
			const bool picaDp  = (picaIsr != intelxetc::kFiaInvalidRead) && ((picaIsr & intelxetc::picaDpAltLiveBit(tcPort)) != 0u);
			const bool picaTbt = (picaIsr != intelxetc::kFiaInvalidRead) && ((picaIsr & intelxetc::picaTbtLiveBit(tcPort)) != 0u);
			c.live = picaDp && !picaTbt;
			if (fPipeB >= 0 && fPipeBConn == i && c.live) continue;   // lit: PHY & AUX belong to second pipe
			bool dp = false;
			if (c.live) {
				intelxetc::TcConnectResult tcRes = {};
				if (!intelxetc::tcPhyConnect(tcPort, rdFn, wrFn, delayFn, &tcRes)) {
					FBLOG("second pipe (MTL): %s: DP-Alt connect failed (%s)", p.name, tcRes.failReason);
				} else {
					c.tcPin = tcRes.pin;
					c.tcLaneMask = tcRes.dpLaneMask;
					c.tcOwnedLaneMask = tcRes.ownedLaneMask;
					c.tcMaxLanes = tcRes.maxLanes;
					c.tcCableFlipped = tcRes.cableFlipped;
					const uint32_t before = rd(p.aux);
					bool auxPoweredHere = false;
					if (before != ~0u && !(before & AUX_POWER_REQUEST)) {
						wr(p.aux, before | AUX_POWER_REQUEST);
						auxPoweredHere = true;
						IODelay(1200);
					}
					if (before != ~0u) {
						uint8_t d[16], ext[16];
						dp = dpcdAt(p.aux, 0x000, d, 16, false) == 0 && d[0];
						if (dp) {
							if ((d[0x0E] & 0x80) && dpcdAt(p.aux, 0x2200, ext, 16, false) == 0 && ext[0] >= d[0]) bcopy(ext, d, 15);
							bcopy(d, c.dpcd, 16);
							c.sinkCount = 0xFF;
							uint8_t sc = 0;
							if ((d[5] & 1) && dpcdAt(p.aux, 0x200, &sc, 1, false) == 0) {
								c.sinkCount = (uint8_t)(((sc & 0x80) >> 1) | (sc & 0x3F));
								if (!c.sinkCount) dp = false;
							}
						}
						if (dp) {
							c.edidLen = 0;
							if (!readEdidInto(p.aux, c.edid, &c.edidLen)) c.edidLen = 0;
							(void)connMode(c, res);
						}
						if (auxPoweredHere) {
							const uint32_t after = rd(p.aux);
							if (after != ~0u) wr(p.aux, after & ~AUX_POWER_REQUEST);
						}
					}
					// Release TCSS ownership and wait for TCSS_POWER_STATE == 0 before returning.
					intelxetc::tcPhyDisconnect(tcPort, rdFn, wrFn, delayFn);
				}
			}
			if (!dp) {
				c.edidLen = 0; c.modeOk = false; c.sinkCount = 0xFF; c.name[0] = 0;
				c.tcPin = intelxetc::PinAssignment::kNone;
				c.tcLaneMask = 0; c.tcOwnedLaneMask = 0; c.tcMaxLanes = 0; c.tcCableFlipped = false;
			}
			c.dp = dp;
			if (!c.live) { if (was) FBLOG("second pipe (MTL): %s: DP-Alt sink gone", p.name); continue; }
			if (!dp) { FBLOG("second pipe (MTL): %s: DP-Alt live, no DP sink on AUX 0x%x", p.name, p.aux); continue; }
			FBLOG("second pipe (MTL): %s: pin=%s lanes=%u(mask=0x%x owned=0x%x flip=%u), DP rev %x max 0x%02x x%u%s, EDID %u bytes \"%s\", mode %s%ux%u %u kHz (%u mHz)",
			      p.name, intelxetc::pinAssignmentName(c.tcPin), (unsigned)c.tcMaxLanes, (unsigned)c.tcLaneMask,
			      (unsigned)c.tcOwnedLaneMask, (unsigned)c.tcCableFlipped, c.dpcd[0], c.dpcd[1], c.dpcd[2] & 0x1F,
			      c.sinkCount != 0xFF ? " (branch)" : "", c.edidLen, c.name, c.modeOk ? "" : "NONE ",
			      c.mode.hdisplay, c.mode.vdisplay, c.mode.clock, refreshMilliHz(c.mode));
		}
		if (res) IOFree(res, sizeof(intelxeedid::Result));
		fConnScanned = true;
		psrSyncLocked("tc-scan");
		dispUnlock();
		return;
	}
	const uint32_t live = rd(SDEISR);
	for (int i = 0; i < kNumPorts; i++) {
		Conn &c = fConn[i];
		Port p;
		(void)portInfo(kPorts[i], &p);
		const bool was = c.dp;
		c.port = p.port;
		c.panel = sel == p.ddiSel || (fAux && fAux == p.aux);
		c.live = (live & p.hpd) != 0;
		if (c.panel) { c.dp = false; continue; }
		if (fPipeB >= 0 && fPipeBConn == i && c.live) continue;   // lit: its AUX belongs to the second pipe now
		bool dp = false;
		if (c.live) {
			const uint32_t before = rd(p.aux);
			if (!(before & AUX_POWER_REQUEST)) { wr(p.aux, before | AUX_POWER_REQUEST); IODelay(1200); }
			uint8_t d[16], ext[16];
			dp = dpcdAt(p.aux, 0x000, d, 16, false) == 0 && d[0];
			if (dp) {
				if ((d[0x0E] & 0x80) && dpcdAt(p.aux, 0x2200, ext, 16, false) == 0 && ext[0] >= d[0]) bcopy(ext, d, 15);
				bcopy(d, c.dpcd, 16);
				c.sinkCount = 0xFF;
				uint8_t sc = 0;
				if ((d[5] & 1) && dpcdAt(p.aux, 0x200, &sc, 1, false) == 0) {   // DOWNSTREAMPORT_PRESENT: a branch device
					c.sinkCount = (uint8_t)(((sc & 0x80) >> 1) | (sc & 0x3F));
					if (!c.sinkCount) dp = false;
				}
			}
			if (dp) {
				c.edidLen = 0;
				if (!readEdidInto(p.aux, c.edid, &c.edidLen)) c.edidLen = 0;
				(void)connMode(c, res);
			}
			if (!(before & AUX_POWER_REQUEST)) wr(p.aux, rd(p.aux) & ~AUX_POWER_REQUEST);
		}
		if (!dp) { c.edidLen = 0; c.modeOk = false; c.sinkCount = 0xFF; c.name[0] = 0; }
		c.dp = dp;
		if (!c.live) { if (was) FBLOG("second pipe: %s: sink gone", p.name); continue; }
		if (!dp) { FBLOG("second pipe: %s: hotplug live, no DP sink on AUX 0x%x (HDMI or nothing behind a converter): not driven", p.name, p.aux); continue; }
		FBLOG("second pipe: %s: DP rev %x, max rate 0x%02x x%u%s, EDID %u bytes \"%s\", mode %s%ux%u %u kHz (%u mHz)", p.name, c.dpcd[0],
		      c.dpcd[1], c.dpcd[2] & 0x1F, c.sinkCount != 0xFF ? " (branch)" : "", c.edidLen, c.name, c.modeOk ? "" : "NONE ",
		      c.mode.hdisplay, c.mode.vdisplay, c.mode.clock, refreshMilliHz(c.mode));
	}
	if (res) IOFree(res, sizeof(intelxeedid::Result));
	fConnScanned = true;
}

// A zeroed display buffer from IntelXe.kext ("intelxeDispVramAlloc", contiguous, inside BAR2) at a GGTT range IntelXe.kext
// picks ("intelxeGgttAlloc" flags 0; 256 KB aligned, intel_linear_alignment on display 9+), mapped write-combined.
// Kept while big enough; freed at stop or when a larger one is needed (the plane is off then).
bool IntelXeFramebuffer::pipeBSurface(uint64_t bytes)
{
	bytes = (bytes + 0xFFFF) & ~0xFFFFull;
	if (fUma) {
		if (fPipeBUma && fPipeBMap && fPipeBSize >= bytes) return true;
		pipeBSurfaceFree();
		if (fPipeBUma || fPipeBGgtt) {
			FBLOG("second pipe (UMA): previous GGTT 0x%x is quarantined, refusing new allocation", fPipeBGgtt);
			return false;
		}
		if (bytes > 0xFFFFFFFFull) return false;
		IOService *b = intelxe();
		const OSSymbol *ga = OSSymbol::withCString("intelxeGgttAlloc");
		struct { uint32_t version, flags; uint64_t size, align; uint32_t ggtt; } g = { 1, 0, bytes, 0x40000, 0 };
		const IOReturn gr = (b && ga) ? b->callPlatformFunction(ga, false, &g, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
		if (ga) ga->release();
		if (gr != kIOReturnSuccess || !g.ggtt) {
			FBLOG("second pipe (UMA): no GGTT range for %llu KB (0x%x)", bytes >> 10, (unsigned)gr);
			return false;
		}
		fPipeBGgtt = g.ggtt;
		fPipeBSize = bytes;
		if (!systemAlloc(fPipeBGgtt, (uint32_t)bytes, fPipeBUma, fPipeBMap)) {
			FBLOG("second pipe (UMA): systemAlloc %llu KB at GGTT 0x%x failed", bytes >> 10, fPipeBGgtt);
			pipeBSurfaceFree();
			return false;
		}
		FBLOG("second pipe (UMA): surface %llu KB at GGTT 0x%x (system memory)", bytes >> 10, fPipeBGgtt);
		return true;
	}
	if (fPipeBBo && fPipeBSize >= bytes) return true;
	pipeBSurfaceFree();
	IOService *b = intelxe();
	const OSSymbol *va = OSSymbol::withCString("intelxeDispVramAlloc"), *ga = OSSymbol::withCString("intelxeGgttAlloc");
	struct { uint32_t version, flags; uint64_t size, dpa; void *cookie; } r = { 1, 1, bytes, 0, nullptr };
	struct { uint32_t version, flags; uint64_t size, align; uint32_t ggtt; } g = { 1, 0, bytes, 0x40000, 0 };
	IOReturn rr = (b && va) ? b->callPlatformFunction(va, false, &r, nullptr, nullptr, nullptr) : kIOReturnUnsupported;
	IOReturn gr = kIOReturnUnsupported;
	if (rr == kIOReturnSuccess && r.cookie && !(r.dpa & 0xFFF) && r.dpa + bytes <= fBarLen && ga)
		gr = b->callPlatformFunction(ga, false, &g, nullptr, nullptr, nullptr);
	if (va) va->release();
	if (ga) ga->release();
	IOMemoryMap *m = nullptr;
	if (gr == kIOReturnSuccess && g.ggtt)
		if (IODeviceMemory *d = IODeviceMemory::withRange(fBarBase + (IOPhysicalAddress)r.dpa, (IOPhysicalLength)bytes)) { m = d->map(kIOMapWriteCombineCache); d->release(); }
	fPipeBBo = r.cookie; fPipeBDpa = r.dpa; fPipeBSize = bytes; fPipeBGgtt = gr == kIOReturnSuccess ? g.ggtt : 0; fPipeBMap = m;
	if (!m) {
		FBLOG("second pipe: no surface (display buffer 0x%x at VRAM 0x%llx, GGTT range 0x%x): IntelXe.kext has no allocator, or "
		      "the buffer is outside BAR2", (unsigned)rr, r.dpa, (unsigned)gr);
		pipeBSurfaceFree();
		return false;
	}
	for (uint64_t off = 0; off < bytes; off += 0x1000) pteW(fPipeBGgtt + (uint32_t)off, (fPipeBDpa + off) | fPteFlags);
	(void)pte(fPipeBGgtt + (uint32_t)bytes - 0x1000);
	FBLOG("second pipe: surface %llu KB at GGTT 0x%x -> VRAM 0x%llx", bytes >> 10, fPipeBGgtt, fPipeBDpa);
	return true;
}

void IntelXeFramebuffer::pipeBSurfaceFree()
{
	if (!fPipeBBo && !fPipeBUma && !fPipeBGgtt && !fPipeBMap) return;   // never allocated (the knob off): nothing at all happens
	IOService *b = intelxe();
	if (fUma) {
		OSSafeReleaseNULL(fPipeBMap);
		if (fPipeBUma) systemFree(fPipeBUma, fPipeBGgtt);
		// Respect GGTT quarantine: only release GGTT range if systemFree() succeeded and cleared fPipeBUma.
		if (!fPipeBUma) {
			if (fPipeBGgtt && b)
				if (const OSSymbol *f = OSSymbol::withCString("intelxeGgttFree")) { b->callPlatformFunction(f, false, (void *)(uintptr_t)fPipeBGgtt, nullptr, nullptr, nullptr); f->release(); }
			fPipeBGgtt = 0;
			fPipeBSize = 0;
		} else {
			FBLOG("second pipe (UMA): GGTT 0x%x quarantined (systemFree kept descriptor)", fPipeBGgtt);
		}
		fPipeBBo = nullptr; fPipeBDpa = 0;
		return;
	}
	if (fPipeBGgtt) {
		for (uint64_t off = 0; off < fPipeBSize; off += 0x1000) pteW(fPipeBGgtt + (uint32_t)off, 0);
		if (b) if (const OSSymbol *f = OSSymbol::withCString("intelxeGgttFree")) { b->callPlatformFunction(f, false, (void *)(uintptr_t)fPipeBGgtt, nullptr, nullptr, nullptr); f->release(); }
	}
	OSSafeReleaseNULL(fPipeBMap);
	if (fPipeBBo && b)
		if (const OSSymbol *f = OSSymbol::withCString("intelxeDispVramFree")) { b->callPlatformFunction(f, false, fPipeBBo, nullptr, nullptr, nullptr); f->release(); }
	fPipeBBo = nullptr; fPipeBDpa = 0; fPipeBSize = 0; fPipeBGgtt = 0;
}

// intel_pmdemand_program_params: wait for the previous request (REQ_ENABLE and DCPR_STATUS_1's in-flight bit clear,
// 10 ms each), write the dwords that change, set REQ_ENABLE, wait for it to clear (10 ms; Linux waits on the PM demand
// response interrupt, which ends the same way)
bool IntelXeFramebuffer::pmdemandProgram(uint32_t r0, uint32_t r1, const char *why)
{
	using namespace intelxeplan;
	auto clear = [this](uint32_t off, uint32_t bit) { for (int t = 0; t < 200; t++) { if (!(rd(off) & bit)) return true; IODelay(50); } return false; };
	if (!clear(PMDEMAND1, PMDEMAND_REQ) || !clear(DCPR_STATUS_1, PMDEMAND_INFLIGHT)) { FBLOG("pmdemand (%s): a request is still in flight", why); return false; }
	const uint32_t c0 = rd(PMDEMAND0), c1 = rd(PMDEMAND1);
	r1 &= ~PMDEMAND_REQ;
	if (c0 == r0 && c1 == r1) return true;
	if (c0 != r0) wr(PMDEMAND0, r0);
	if (c1 != r1) wr(PMDEMAND1, r1);
	wr(PMDEMAND1, rd(PMDEMAND1) | PMDEMAND_REQ);
	const bool ok = clear(PMDEMAND1, PMDEMAND_REQ);
	FBLOG("pmdemand (%s): 0x%08x 0x%08x -> 0x%08x 0x%08x%s", why, c0, c1, r0, r1, ok ? "" : " -- no response within 10 ms");
	return ok;
}

// gen9_dbuf_slices_update -> gen9_dbuf_slice_set: request each slice's power as the mask says, 10 us, check the state
void IntelXeFramebuffer::dbufSlicesSet(uint8_t mask)
{
	using namespace intelxeplan;
	for (int s = 0; s < kNumSlices; s++) {
		const bool on = mask & (1u << s);
		const uint32_t v = rd(DBUF_CTL_S(s));
		if (((v & DBUF_POWER_REQUEST) != 0) == on) continue;
		wr(DBUF_CTL_S(s), on ? v | DBUF_POWER_REQUEST : v & ~DBUF_POWER_REQUEST);
		(void)rd(DBUF_CTL_S(s));
		IODelay(10);
		if (((rd(DBUF_CTL_S(s)) & DBUF_POWER_STATE) != 0) != on) FBLOG("dbuf: slice %d power %s timeout (0x%08x)", s + 1, on ? "on" : "off", rd(DBUF_CTL_S(s)));
	}
}

// hsw_power_well_enable for PW_A..D: the driver's request in HSW_PWR_WELL_CTL2, its state (1 ms), the fuse of its
// power gate (gen9_wait_for_power_well_fuses). fPipeBPw remembers a request this driver added (the BIOS may hold one).
bool IntelXeFramebuffer::powerWellOn(int idx)
{
	using namespace intelxeplan;
	const uint32_t req = pwReq(idx), st = pwState(idx);
	if (!(rd(HSW_PWR_WELL_CTL2) & req)) { wr(HSW_PWR_WELL_CTL2, rd(HSW_PWR_WELL_CTL2) | req); fPipeBPw = req; }
	int t = 0;
	for (; t < 100 && !(rd(HSW_PWR_WELL_CTL2) & st); t++) IODelay(10);
	const bool on = rd(HSW_PWR_WELL_CTL2) & st;
	for (t = 0; t < 100 && on && !(rd(SKL_FUSE_STATUS) & pwFuse(idx)); t++) IODelay(10);
	const bool fuse = rd(SKL_FUSE_STATUS) & pwFuse(idx);
	FBLOG("second pipe: power well %d %s (HSW_PWR_WELL_CTL2 0x%08x, fuse %s)", idx, on ? "on" : "did NOT come on", rd(HSW_PWR_WELL_CTL2), fuse ? "ok" : "not set");
	if (on) dssPipeGating(idx, false);   // hsw_power_well_post_enable
	return on;
}

// Wa_22021048059 (waaudit; Linux intel_display_wa.c:160-161 IS_DISPLAY_VER(display, 14, 35) — applies to both MTL
// Display 14.00 and BMG Display 14.01; intel_display_power_well.c dss_pipe_gating_enable_disable, called from
// hsw_power_well_post_enable / _pre_disable for PW_A..D): CLKGATE_DIS_DSSDSC 0x46548 DSS_PIPE_x_GATING_DISABLED
// (A 25, B 27, C 29, D 31) cleared once the pipe's well is on, set again before it goes off.
// Only invoked on Pipe B enable/disable (never in default single-pipe mode); debug.intelxefb_wa_skip bit 0 bypasses it.
void IntelXeFramebuffer::dssPipeGating(int idx, bool disable)
{
	using namespace intelxeplan;
	const uint32_t bit = dssGatingBit(idx);
	if ((gDispWaSkip & 1) || !bit) return;
	const uint32_t v = rd(kClkgateDisDssdsc);
	wr(kClkgateDisDssdsc, disable ? v | bit : v & ~bit);
	FBLOG("second pipe: DSS clock gating %s for pipe %c (CLKGATE_DIS_DSSDSC 0x%08x -> 0x%08x, Wa_22021048059)",
	      disable ? "disabled" : "enabled", 'A' + (idx - pipePowerWell(0)), v, rd(kClkgateDisDssdsc));
}

// The global registers back as they were before the second pipe (its own registers are the caller's): Linux's commit
// without it runs intel_dbuf_mbus_pre_ddb_update for unjoined -> joined (MBUS_CTL, then PIPE_MBUS_DBOX_CTL, then the min
// tracker), drops the pipe's power domains, the DBUF slices only it needed, and the PMDEMAND request last
// (intel_pmdemand_post_plane_update). Caller holds dispLock.
void IntelXeFramebuffer::pipeBGlobalsBack(int pipeB)
{
	using namespace intelxeplan;
	if (!fPipeBSaved.valid) return;
	const PipeBSaved &v = fPipeBSaved;
	Port p;
	if (v.auxRequested && portInfo(fPipeBOut.port, &p)) {
		const uint32_t curAux = rd(p.aux);
		if (curAux != ~0u) wr(p.aux, curAux & ~AUX_POWER_REQUEST);
	}
	if (fUma && v.tcOwned && v.tcPort >= 0) {
		auto rdFn = [this](uint32_t off) { return rd(off); };
		auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
		auto delayFn = [](uint32_t us) { if (us >= 1000u) IOSleep((us + 999u) / 1000u); else IODelay(us); };
		intelxetc::tcPhyDisconnect(v.tcPort, rdFn, wrFn, delayFn);
	}
	const uint32_t mbusMask = MBUS_JOIN | MBUS_HASHING_1x4 | MBUS_PIPE_SELECT_MASK;
	const uint32_t mbusPrev = rd(MBUS_CTL);
	const uint32_t mbusNext = (mbusPrev & ~mbusMask) | (v.mbusCtl & mbusMask);
	wr(MBUS_CTL, mbusNext);
	wr(PIPE_MBUS_DBOX_CTL(fPipe), v.dboxA);
	for (int s = 0; s < kNumSlices; s++) wr(DBUF_CTL_S(s), (rd(DBUF_CTL_S(s)) & ~DBUF_MIN_TRACKER_MASK) | (v.dbufCtl[s] & DBUF_MIN_TRACKER_MASK));
	if (fUma && v.pipeADdbShrunk) {
		auto waitPipeAVbl = [this]() -> bool {
			if (fVrrOn) push(6);
			const uint32_t f0 = rd(FRMCOUNT(fPipe));
			for (int t = 0; t < 50; t++) {
				IOSleep(1);
				const uint32_t f1 = rd(FRMCOUNT(fPipe));
				if (f1 != ~0u && f1 != f0) return true;
			}
			return false;
		};
		if (mbusPrev != mbusNext) (void)waitPipeAVbl();
		// Pass 1 (overlap-free): move cursor back to its original S3/S4 range first so S1+S2 top blocks are freed.
		// Never write 0 to CUR_BUF_CFG while the hardware cursor is active; reconstruct from v.pipeACurDdb if needed.
		bool movedCur = false;
		uint32_t restoredCurCfg = v.pipeACurBufCfg;
		if (fCurReady && fCurLock) {
			IOSimpleLockLock(fCurLock);
			fCurDdb = v.pipeACurDdb;
			const bool curActive = fCurWm || ((rd(CURCNTR(fPipe)) & 0x27u) != 0u);
			if (curActive && restoredCurCfg == 0u && v.pipeACurDdb) {
				restoredCurCfg = ((v.pipeACurDdb + kCurDdbBlocks - 1u) << 16) | v.pipeACurDdb;
			}
			if (curActive && restoredCurCfg != rd(CUR_BUF_CFG(fPipe))) {
				wr(CUR_BUF_CFG(fPipe), restoredCurCfg);
				wr(CURBASE(fPipe), rd(CURBASE(fPipe)));
				movedCur = true;
			}
			IOSimpleLockUnlock(fCurLock);
			if (movedCur && !waitPipeAVbl()) {
				FBLOG("second pipe (MTL): timed out waiting for pipe A cursor DDB restore vblank");
			}
		}
		// Pass 2: expand Plane 1 DDB and restore original watermarks.
		fLinearWm = v.pipeALinearWm;
		fTileWm = v.pipeATileWm;
		fTileWm8 = v.pipeATileWm8;
		fUmaPlaneDdb = v.pipeAUmaPlaneDdb;
		for (unsigned i = 0; i < 9; ++i) {
			const uint32_t wmVal = fLayoutRgha ? fTileWm8.reg[i] : (fLayoutTile4 ? fTileWm.reg[i] : fLinearWm.reg[i]);
			wr(umaWmAddress(i), wmVal ? wmVal : v.pipeAPlaneWm[i]);
		}
		wr(PLANE_BUF_CFG1(fPipe), v.pipeAPlaneBufCfg);
		wr(PLANE_SURF(fPipe), rd(PLANE_SURF(fPipe)));
		if (!waitPipeAVbl()) FBLOG("second pipe (MTL): timed out waiting for pipe A plane DDB restore vblank");
		FBLOG("second pipe (MTL): restored pipe A DDB 0x%08x (cursor 0x%08x)", v.pipeAPlaneBufCfg, restoredCurCfg);
	}
	if (fPipeBPw) {
		dssPipeGating(pipePowerWell(pipeB), true);   // hsw_power_well_pre_disable, before the well goes
		wr(HSW_PWR_WELL_CTL2, rd(HSW_PWR_WELL_CTL2) & ~fPipeBPw);
		fPipeBPw = 0;
	}
	uint8_t slices = 0;
	for (int s = 0; s < kNumSlices; s++) if (v.dbufCtl[s] & DBUF_POWER_REQUEST) slices = (uint8_t)(slices | (1u << s));
	dbufSlicesSet(slices);
	(void)pmdemandProgram(v.pmd0, v.pmd1, "second pipe off");
	fPipeBSaved = {};
	FBLOG("second pipe: pipe %c's global state put back (MBUS_CTL 0x%08x, DBOX 0x%08x, slices 0x%x)", 'A' + pipeB, rd(MBUS_CTL),
	      rd(PIPE_MBUS_DBOX_CTL(fPipe)), slices);
}

// Light the second pipe on the scanned DP sink. The order is intel_atomic_commit_tail's for a commit that adds a pipe
// while pipe A keeps running: PMDEMAND pre (max of old and new), the pipe's power well (its power domains), the union of
// DBUF slices (intel_dbuf_pre_plane_update), MBUS unjoin (intel_dbuf_mbus_post_ddb_update: min tracker, DBOX of every
// active pipe, MBUS_CTL, a vblank on pipe A; on MTL if pipe A DDB exceeds S1+S2, safely shrink and latch pipe A DDB
// before MBUS unjoin), then hsw_crtc_enable on the new pipe (IntelXeLink kEnableNew), then PMDEMAND post. A failure
// takes it all back. Caller holds fPipeBLock. Returns 0 or an errno.
int IntelXeFramebuffer::pipeBOn(const char *why)
{
	using namespace intelxeplan;
	if (!fPipeBAllowed) return EPERM;
	if (!fRegs || fPipe < 0 || fStopping) return ENODEV;
	if (fPipeB >= 0) return 0;
	if (fSysSuspended || fRestorePending || fDpmsDown) {
		FBLOG("second pipe: %s: not now (%s)", why, fSysSuspended ? "system sleep" : fRestorePending ? "wake restore pending" : "display powered down");
		return EBUSY;
	}
	int ci = -1;
	for (int i = 0; i < kNumPorts && ci < 0; i++) if (!fConn[i].panel && fConn[i].dp && fConn[i].modeOk) ci = i;
	if (ci < 0) { FBLOG("second pipe: %s: no DP sink with a usable mode", why); return ENODEV; }
	const Conn &c = fConn[ci];
	if (fPipe != 0) { FBLOG("second pipe: the panel is on pipe %c; only a panel on pipe A is handled", 'A' + fPipe); return ENOTSUP; }
	const int pb = 1;
	const uint32_t w = c.mode.hdisplay, h = c.mode.vdisplay, rb = (w * 4 + 63) & ~63u;
	if (!pipeBSurface((uint64_t)rb * h)) return ENOMEM;
	LiveState *s = (LiveState *)IOMallocZero(sizeof(LiveState));
	Plan *pl = (Plan *)IOMallocZero(sizeof(Plan));
	if (!s || !pl) { if (s) IOFree(s, sizeof *s); if (pl) IOFree(pl, sizeof *pl); return ENOMEM; }
	int err = 0;
	dispLock();
	if (fUma && (fStopping || fSysSuspended || fRestorePending || !psrBusReadyLocked("pipeb-on"))) {
		dispUnlock();
		IOFree(s, sizeof *s);
		IOFree(pl, sizeof *pl);
		return EBUSY;
	}
	planLive(s, pb);
	uint32_t maxLanes = umin(c.dpcd[2] & 0x1Fu, 4);
	if (fUma && c.tcMaxLanes) maxLanes = umin(maxLanes, c.tcMaxLanes);
	const Request q = { pb, c.port, c.mode, umin(rateFromBwCode(c.dpcd[1]), 810000), maxLanes, fUma, fCdclkKhz };
	const int e = computePlan(*s, q, pl);
	Port port;
	(void)portInfo(c.port, &port);
	if (e) {
		FBLOG("second pipe: %s: %s %ux%u refused: %s", why, port.name, w, h, errName(e));
		err = EINVAL;
	} else {
		// Pre-validate Pipe A DDB shrink (if needed on MTL) before mutating any hardware register.
		bool doShrink = false;
		uint32_t shrinkPlaneCfg = 0, shrinkCurCfg = 0, shrinkCurStart = 0;
		intelxeuma::Watermarks shrinkLinWm = {}, shrinkTileWm = {};
		xehdr::Watermarks shrinkTileWm8 = {};
		if (fUma && pl->aNeedsDdbShrink) {
			if (fBlanked) {
				FBLOG("second pipe (MTL): pipe A is blanked, refusing DDB shrink");
				err = EBUSY;
			} else if (fCurReady) {
				const uint32_t end = pl->a2.ddb.end;
				if (end <= kCurDdbBlocks + 64u) { err = EINVAL; }
				else {
					shrinkCurStart = end - kCurDdbBlocks;
					shrinkCurCfg = ((end - 1u) << 16) | shrinkCurStart;
					shrinkPlaneCfg = ((shrinkCurStart - 1u) << 16) | pl->a2.ddb.start;
				}
			} else {
				const uint32_t end = pl->a2.ddb.end;
				shrinkCurCfg = 0;
				shrinkPlaneCfg = ((end - 1u) << 16) | pl->a2.ddb.start;
			}
			if (!err) {
				const uint32_t avail = intelxeuma::planeBlocks(shrinkPlaneCfg);
				const Latency lat = latencyFromRegs(s->lat01, s->lat23, s->lat45, s->latSagv);
				const uint32_t curNeed = cursorAlloc(pl->a.t.clock, pl->a.t.htotal, lat, 2, /*hwSagvWm=*/true);
				PipeWm aWm = {};
				if (!pipeWm(pl->a.t, fModeW ? fModeW : pl->a.t.hdisplay, lat, Ddb{ 0, avail + curNeed }, 2, &aWm, /*hwSagvWm=*/true)) {
					FBLOG("second pipe (MTL): pipe A linear WM does not fit shrunk DDB (%u blocks)", avail);
					err = EINVAL;
				} else {
					for (int l = 0; l < 8; l++) shrinkLinWm.reg[l] = aWm.regWm[l];
					shrinkLinWm.reg[8] = aWm.regTrans;
					if (fLayoutTile4 && !fLayoutRgha) {
						if (!intelxeuma::computeTile4Wm(shrinkLinWm, fModeW, fModeRB, fHT, (uint32_t)(fPclkCur / 1000), avail, shrinkTileWm)) {
							FBLOG("second pipe (MTL): pipe A Tile4 WM does not fit shrunk DDB (%u blocks)", avail);
							err = EINVAL;
						}
					} else {
						(void)intelxeuma::computeTile4Wm(shrinkLinWm, fModeW, fModeRB, fHT, (uint32_t)(fPclkCur / 1000), avail, shrinkTileWm);
					}
					if (!err && fLayoutRgha) {
						xehdr::Watermarks linH = {};
						for (unsigned i = 0; i < 9; ++i) linH.reg[i] = shrinkLinWm.reg[i];
						const uint32_t p8 = fPlanePitch ? fPlanePitch : (fModeW * 8u);
						if (!xehdr::computeTile4Wm(linH, fModeW, p8, 8u, fHT, (uint32_t)(fPclkCur / 1000), avail, shrinkTileWm8)) {
							FBLOG("second pipe (MTL): pipe A RGhA Tile4 WM does not fit shrunk DDB (%u blocks)", avail);
							err = EINVAL;
						}
					}
					if (!err) doShrink = true;
				}
			}
		}
		if (!err) {
			IntelXeLink::NewOutput n = {};
			n.port = c.port; n.pipe = pb; n.lanes = (int)pl->b.link.lanes; n.clock = (int)pl->b.link.rate;
			n.ssc = (rd(portClockCtl(pl->portA.port)) & SSC_ENABLE_PLLB) && (c.dpcd[3] & 1);   // the VBT's SSC (as on pipe A) and sink downspread
			const TimingRegs &tr = pl->b.regs;
			n.funcBpcSync = tr.funcSync;   // BPC_8 = 0
			n.htotal = tr.htotal; n.hblank = tr.hblank; n.hsync = tr.hsync; n.vtotal = tr.vtotal; n.vblank = tr.vblank; n.vsync = tr.vsync;
			n.vsyncshift = tr.vsyncshift; n.scl = tr.scl; n.mult = tr.mult;
			n.dataM = dataMReg(pl->b.mn); n.dataN = pl->b.mn.dataN; n.linkM = pl->b.mn.linkM; n.linkN = pl->b.mn.linkN;
			n.pipesrc = tr.pipesrc; n.pipeMisc = kPipeMisc; n.pipeChickenSet = kPipeChickenSet; n.transconf = 0;
			n.linetime = pl->b.linetime; n.msaMisc = kMsaMisc;
			n.planeCtl = rd(PLANE_CTL(fPipe)) | kEnable;
			if (fUma) {
				// Pipe A may run Tile4 + 10-bit l10r or FP16 RGhA; Pipe B always scans out linear XRGB8888 (BGRX).
				n.planeCtl &= ~(xehdr::kPlaneCtlFormatMask | xehdr::kPlaneCtlOrderRgbx | (7u << 10) | (1u << 9));
				n.planeCtl |= xehdr::kPlaneCtlFormatXrgb8888;
			} else if (fTen) {
				n.planeCtl = xepanel::format(n.planeCtl, false);   // the panel's plane format: linear XRGB8888
			}
			n.planeStride = rb / 64; n.planeSize = (h - 1) << 16 | (w - 1); n.planeSurf = fPipeBGgtt; n.planeColorCtl = kPlaneColorCtl;
			n.planeBufCfg = pl->b.wm.regBufCfg; n.planeWmTrans = pl->b.wm.regTrans; n.curBufCfg = pl->b.wm.regCurBufCfg;
			for (int l = 0; l < 8; l++) n.planeWm[l] = pl->b.wm.regWm[l];
			// what goes back if anything fails or when the pipe goes
			fPipeBSaved = {};
			fPipeBSaved.pmd0 = s->pmd0; fPipeBSaved.pmd1 = s->pmd1; fPipeBSaved.mbusCtl = s->mbusCtl; fPipeBSaved.dboxA = s->dbox[fPipe];
			for (int i = 0; i < kNumSlices; i++) fPipeBSaved.dbufCtl[i] = s->dbufCtl[i];
			fPipeBSaved.auxRequested = false;
			fPipeBSaved.tcPort = -1;
			fPipeBSaved.valid = true;
			fPipeBOut = n;
			const uint32_t underruns = fIrqUnderruns, iirA = rd(DE_PIPE_IIR(fPipe));
			FBLOG("second pipe: %s: %s %ux%u %u kHz on pipe %c, link %u kHz x%u, DDB %u-%u (bank +%u), slices 0x%x -> 0x%x, MBUS %s -> %s%s",
			      why, port.name, w, h, c.mode.clock, 'A' + pb, pl->b.link.rate, pl->b.link.lanes, pl->b.ddb.start, pl->b.ddb.end,
			      pl->b.mbusOffset, pl->slicesNow, pl->slicesAfter, pl->joinedNow ? "joined" : "unjoined", pl->joinedAfter ? "joined" : "unjoined",
			      doShrink ? " (shrinking pipe A DDB to S1+S2)" : "");
			auto waitPipeAVbl = [this]() -> bool {
				if (fVrrOn) push(6);
				const uint32_t f0 = rd(FRMCOUNT(fPipe));
				for (int t = 0; t < 50; t++) {
					IOSleep(1);
					const uint32_t f1 = rd(FRMCOUNT(fPipe));
					if (f1 != ~0u && f1 != f0) return true;
				}
				return false;
			};
			bool ok = true;
			// Shrink Pipe A DDB into S1+S2 in two overlap-free passes BEFORE MBUS unjoin!
			if (doShrink) {
				fPipeBSaved.pipeAPlaneBufCfg = rd(PLANE_BUF_CFG1(fPipe));
				fPipeBSaved.pipeACurBufCfg = rd(CUR_BUF_CFG(fPipe));
				for (unsigned i = 0; i < 9; ++i) fPipeBSaved.pipeAPlaneWm[i] = rd(umaWmAddress(i));
				fPipeBSaved.pipeAUmaPlaneDdb = fUmaPlaneDdb;
				fPipeBSaved.pipeACurDdb = fCurDdb;
				fPipeBSaved.pipeALinearWm = fLinearWm;
				fPipeBSaved.pipeATileWm = fTileWm;
				fPipeBSaved.pipeATileWm8 = fTileWm8;
				// Mark shrunk before mutating registers so any abort/timeout restores cleanly via pipeBGlobalsBack.
				fPipeBSaved.pipeADdbShrunk = true;
				// Pass 1: shrink Plane 1 into [0..shrinkCurStart-1] and wait 1 vblank so Plane 1 releases top blocks.
				fLinearWm = shrinkLinWm;
				if (shrinkTileWm.reg[0]) fTileWm = shrinkTileWm;
				if (shrinkTileWm8.reg[0]) fTileWm8 = shrinkTileWm8;
				fUmaPlaneDdb = shrinkPlaneCfg;
				for (unsigned i = 0; i < 9; ++i) {
					const uint32_t wmVal = fLayoutRgha ? fTileWm8.reg[i] : (fLayoutTile4 ? fTileWm.reg[i] : fLinearWm.reg[i]);
					wr(umaWmAddress(i), wmVal);
				}
				wr(PLANE_BUF_CFG1(fPipe), shrinkPlaneCfg);
				wr(PLANE_SURF(fPipe), rd(PLANE_SURF(fPipe)));
				if (!waitPipeAVbl()) {
					FBLOG("second pipe (MTL): pipe A DDB shrink pass 1 vblank timeout, aborting");
					ok = false;
				}
				// Pass 2: move hardware cursor into the now-free top of S1+S2 and wait 1 vblank before MBUS unjoin.
				// If hardware cursor is not armed yet (!fCurWm && HW off), only update fCurDdb without arming CURBASE.
				if (ok && fCurReady && fCurLock) {
					bool armedCur = false;
					IOSimpleLockLock(fCurLock);
					fCurDdb = shrinkCurStart;
					const bool curActive = fCurWm || ((rd(CURCNTR(fPipe)) & 0x27u) != 0u);
					if (curActive && shrinkCurCfg != rd(CUR_BUF_CFG(fPipe))) {
						wr(CUR_BUF_CFG(fPipe), shrinkCurCfg);
						wr(CURBASE(fPipe), rd(CURBASE(fPipe)));
						armedCur = true;
					}
					IOSimpleLockUnlock(fCurLock);
					if (armedCur && !waitPipeAVbl()) {
						FBLOG("second pipe (MTL): pipe A DDB shrink pass 2 cursor vblank timeout, aborting");
						ok = false;
					}
				}
			}
			const uint8_t both = (uint8_t)((1u << fPipe) | (1u << pb));
			ok = ok && pmdemandProgram(pl->pmd0Pre, pl->pmd1Pre, "second pipe, before");
			ok = ok && powerWellOn(pl->pwIdx);
			if (ok) {
				dbufSlicesSet((uint8_t)(pl->slicesNow | pl->slicesAfter));
				for (int i = 0; i < kNumSlices; i++) wr(DBUF_CTL_S(i), (rd(DBUF_CTL_S(i)) & ~DBUF_MIN_TRACKER_MASK) | pl->trackerAfter << 16);
				wr(PIPE_MBUS_DBOX_CTL(fPipe), mbusDboxCtl(pl->joinedAfter, fUma, xelpdpIsOnlyPipePerDbufBank(fPipe, both)));
				wr(PIPE_MBUS_DBOX_CTL(pb), mbusDboxCtl(pl->joinedAfter, fUma, xelpdpIsOnlyPipePerDbufBank(pb, both)));
				if (rd(MBUS_CTL) != pl->mbusCtlAfter) {
					wr(MBUS_CTL, pl->mbusCtlAfter);
					(void)waitPipeAVbl();   // intel_crtc_wait_for_next_vblank on pipe A
				}
				if (fUma && c.port >= kPortTc1) {
					const int tcPort = c.port - kPortTc1;
					auto rdFn = [this](uint32_t off) { return rd(off); };
					auto wrFn = [this](uint32_t off, uint32_t val) { wr(off, val); };
					auto delayFn = [](uint32_t us) { if (us >= 1000u) IOSleep((us + 999u) / 1000u); else IODelay(us); };
					intelxetc::TcConnectResult tcRes = {};
					if (!intelxetc::tcPhyConnect(tcPort, rdFn, wrFn, delayFn, &tcRes)) {
						FBLOG("second pipe (MTL): %s: TCSS connect failed (%s)", port.name, tcRes.failReason);
						ok = false;
					} else if (tcRes.maxLanes < (uint8_t)n.lanes) {
						FBLOG("second pipe (MTL): %s: pin %s maxLanes %u < link lanes %d", port.name,
						      intelxetc::pinAssignmentName(tcRes.pin), (unsigned)tcRes.maxLanes, n.lanes);
						intelxetc::tcPhyDisconnect(tcPort, rdFn, wrFn, delayFn);
						ok = false;
					} else {
						fPipeBSaved.tcOwned = true;
						fPipeBSaved.tcPort = tcPort;
						n.ownedLaneMask = tcRes.ownedLaneMask;
						n.reversalValid = true;
						n.reversal = false; // HW TCSS mux handles DP-Alt cable orientation; never set PHY/DDI reversal
						n.isMtlTc = true;
						fPipeBOut = n;
					}
				}
				if (ok) {
					const uint32_t auxBefore = rd(port.aux);
					if (auxBefore == ~0u) {
						FBLOG("second pipe: %s: AUX_CH_CTL 0x%x reads 0xFFFFFFFF (unpowered)", port.name, port.aux);
						ok = false;
					} else if (!(auxBefore & AUX_POWER_REQUEST)) {
						wr(port.aux, auxBefore | AUX_POWER_REQUEST);   // kept while the pipe is lit
						fPipeBSaved.auxRequested = true;
						IODelay(1200);
					}
				}
				if (ok) {
					AuxCtx ctx = { this, port.aux };
					IntelXeLink link(fRegs, port.aux, dpcdAtThunk, &ctx);
					const int r = link.runNew(IntelXeLink::kEnableNew, n);
					if (r) {
						FBLOG("second pipe: enable failed (%d, debug.intelxefb_linklog has the steps): taking it down", r);
						AuxCtx ctx2 = { this, port.aux };
						IntelXeLink undo(fRegs, port.aux, dpcdAtThunk, &ctx2);
						(void)undo.runNew(IntelXeLink::kDisableNew, n);
						ok = false;
					}
				}
			}
			if (ok) {
				(void)pmdemandProgram(pl->pmd0Post, pl->pmd1Post, "second pipe, after");
				fPipeB = pb; fPipeBConn = ci;
			} else {
				pipeBGlobalsBack(pb);
				err = EIO;
			}
			const uint32_t iirA2 = rd(DE_PIPE_IIR(fPipe));
			FBLOG("second pipe: %s; pipe A underruns %u -> %u, PIPE_IIR 0x%08x -> 0x%08x", ok ? "lit" : "NOT lit", underruns, fIrqUnderruns, iirA, iirA2);
		}
	}
	if (fUma && err) psrSyncLocked("pipeb-rollback");
	dispUnlock();
	IOFree(s, sizeof *s);
	IOFree(pl, sizeof *pl);
	if (!err) pipeBPublish(c);
	return err;
}

// hsw_crtc_disable for the second pipe, then the global state back. The second framebuffer is told first (disconnected,
// the connect interrupt), except for a system sleep (tellFb false): there the monitor is still there, and pipeBWork after
// the wake either lights the pipe again (no report: the same sink) or reports it gone. Caller holds fPipeBLock.
int IntelXeFramebuffer::pipeBOff(const char *why, bool tellFb)
{
	using namespace intelxeplan;
	if (fPipeB < 0) return 0;
	const int pb = fPipeB;
	if (fSecond && tellFb) fSecond->setConnected(false);
	dispLock();
	if (fUma && !psrBusReadyLocked("pipeb-off")) { dispUnlock(); return EBUSY; }
	Port port;
	(void)portInfo(fPipeBOut.port, &port);
	AuxCtx ctx = { this, port.aux };
	IntelXeLink link(fRegs, port.aux, dpcdAtThunk, &ctx);
	const int r = link.runNew(IntelXeLink::kDisableNew, fPipeBOut);
	pipeBGlobalsBack(pb);
	fPipeB = -1; fPipeBConn = -1;
	if (!r && fUma) psrSyncLocked("pipeb-off");
	dispUnlock();
	FBLOG("second pipe: %s: pipe %c off (%d)", why, 'A' + pb, r);
	return r ? EIO : 0;
}

// The second framebuffer at IntelXeFB's start: published disconnected (IntelXeFramebufferPipe's comment has IOGraphics'
// side), so that IOGraphics links it into this controller before its first open, NMXAccel's boot arm can give it a
// display pipe and NMXAGDC's first 0x980 reply (WindowServer's start) lists it. Only with a panel on pipe A: pipeBOn
// lights pipe B only then. Runs before fPipeBCall exists, so nothing else touches fSecond yet.
void IntelXeFramebuffer::pipeBPublishOffline()
{
	if (fSecond || !fPipeBAllowed) return;
	if (fPipe != 0) { FBLOG("second framebuffer: not published (the panel is on pipe %c; only a panel on pipe A gets a second pipe)", 'A' + fPipe); return; }
	IntelXeFramebufferPipe *f = OSTypeAlloc(IntelXeFramebufferPipe);
	if (!f || !f->init()) { OSSafeReleaseNULL(f); FBLOG("second framebuffer: no memory (published when a sink lights the pipe)"); return; }
	f->configureOffline(this, 1);
	if (!f->attach(fPCI)) { f->release(); FBLOG("second framebuffer: attach failed (published when a sink lights the pipe)"); return; }
	if (!f->start(fPCI)) { f->detach(fPCI); f->release(); FBLOG("second framebuffer: start failed (published when a sink lights the pipe)"); return; }
	fSecond = f;
	FBLOG("second framebuffer: published as head 1, disconnected -- a monitor on another DP port is reported to IOGraphics "
	      "as a connection change (no WindowServer restart)");
}

// the pipe lit on a sink: the second framebuffer gets the sink (mode, EDID, surface) and is connected. If it could not be
// published at start, it is published now (the late path: NMXAccel's multi-head knob or debug.nvaccelfb=3 registers it,
// WindowServer composites it after its restart).
void IntelXeFramebuffer::pipeBPublish(const Conn &c)
{
	const uint32_t rb = (c.mode.hdisplay * 4 + 63) & ~63u;
	const IOPhysicalAddress phys = fUma ? (IOPhysicalAddress)0 : fBarBase + (IOPhysicalAddress)fPipeBDpa;
	IOBufferMemoryDescriptor *mem = fUma ? fPipeBUma : nullptr;
	if (fSecond) {
		const bool changed = fSecond->configure(this, fPipeB, c.mode, rb, phys, fPipeBMap, c.edid, c.edidLen, mem);
		fSecond->setConnected(true, changed);
		return;
	}
	IntelXeFramebufferPipe *f = OSTypeAlloc(IntelXeFramebufferPipe);
	if (!f || !f->init()) { OSSafeReleaseNULL(f); FBLOG("second framebuffer: no memory"); return; }
	(void)f->configure(this, fPipeB, c.mode, rb, phys, fPipeBMap, c.edid, c.edidLen, mem);
	f->setConnected(true);   // not started yet: no interrupt, IOGraphics reads it at its open
	if (!f->attach(fPCI)) { f->release(); FBLOG("second framebuffer: attach failed"); return; }
	if (!f->start(fPCI)) { f->detach(fPCI); f->release(); FBLOG("second framebuffer: start failed (the pipe stays lit, unused)"); return; }
	fSecond = f;
	FBLOG("second framebuffer: published late as head 1 -- NMXAccel registers a head published after its arm on its own with "
	      "nmxheads=1 (else debug.nvaccelfb=3); WindowServer composites it once it re-reads NMXAGDC's head list (its restart)");
}

// no pipe for the second framebuffer's sink any more (gone after a wake, or the pipe would not light): report it
// disconnected. A no-op when it already is. Caller holds fPipeBLock.
void IntelXeFramebuffer::pipeBDisconnected(const char *why)
{
	if (!fSecond || !fSecond->connected() || fPipeB >= 0) return;
	FBLOG("second framebuffer: %s: reported disconnected", why);
	fSecond->setConnected(false);
}

void IntelXeFramebuffer::pipeBStopSecond()
{
	if (!fSecond) return;
	fSecond->setConnected(false);
	fSecond->IOService::terminate(0);
	OSSafeReleaseNULL(fSecond);
}

// the second framebuffer's display sleep: plane 1 of the second pipe off/on (pipe, link and PLL stay up)
void IntelXeFramebuffer::pipeBBlank(bool off)
{
	if (!fRegs || fPipeB < 0) return;
	dispLock();
	if (fPipeB >= 0) {
		const uint32_t ctl = rd(PLANE_CTL(fPipeB));
		wr(PLANE_CTL(fPipeB), off ? ctl & ~kEnable : ctl | kEnable);
		wr(PLANE_SURF(fPipeB), rd(PLANE_SURF(fPipeB)));
	}
	dispUnlock();
}

// Hotplug on another port, the first scan after start, the wake: rescan, take the pipe down if its sink went, light it
// for a new one
void IntelXeFramebuffer::pipeBWork()
{
	if (fStopping || !fPipeBAllowed || fPipe < 0 || fSysSuspended || fRestorePending || !fPipeBLock) return;
	IOSleep(500);   // a sink's AUX after its hotplug pulse (replugFire waits as long)
	if (fStopping) return;
	IOLockLock(fPipeBLock);
	connScan();
	if (fUma && !fConnScanned) { IOLockUnlock(fPipeBLock); return; }
	if (fPipeB >= 0) {
		const Conn &c = fConn[fPipeBConn];
		if (c.live && c.dp) { IOLockUnlock(fPipeBLock); return; }
		(void)pipeBOff("sink gone");
		fPipeBWanted = false;
	}
	bool any = false;
	for (int i = 0; i < intelxeplan::kNumPorts; i++) if (!fConn[i].panel && fConn[i].dp && fConn[i].modeOk) any = true;
	if (any) { fPipeBResult = pipeBOn(fPipeBWanted ? "after the wake" : "sink found"); fPipeBWanted = fPipeBResult == 0; }
	else if (fPipeBWanted) { FBLOG("second pipe: the sink is gone after the wake"); fPipeBWanted = false; }
	pipeBDisconnected(any ? "the pipe did not light" : "no sink");   // still connected from before a sleep, but nothing lit
	IOLockUnlock(fPipeBLock);
}

// debug.intelxefb_pipeb: 1 scan + light, 0 off, 2 scan only
int IntelXeFramebuffer::pipeBCommand(int v)
{
	if (!fPipeBAllowed || !fPipeBLock) return EPERM;
	IOLockLock(fPipeBLock);
	int r = 0;
	if (v == 0) { fPipeBWanted = false; r = pipeBOff("debug.intelxefb_pipeb=0"); pipeBDisconnected("debug.intelxefb_pipeb=0"); }
	else {
		connScan();
		if (fUma && !fConnScanned) { IOLockUnlock(fPipeBLock); return EBUSY; }
		if (v == 1) { r = pipeBOn("debug.intelxefb_pipeb=1"); fPipeBResult = r; fPipeBWanted = r == 0 || fPipeBWanted; }
	}
	IOLockUnlock(fPipeBLock);
	return r;
}

// debug.intelxefb_pipeb_plan: pipe A recomputed from its own timing next to its live registers, then everything the
// second pipe would be programmed with for the mode in debug.intelxefb_pipeb_mode. Registers are read, nothing is
// written, no AUX transaction: the connectors are the last scan's (only with -intelxefb_pipeb).
int IntelXeFramebuffer::pipeBPlanText(char *b, int n)
{
	using namespace intelxeplan;
	Txt t = { b, n, 0 };
	b[0] = 0;
	if (!fRegs || fPipe < 0 || fStopping || fSysSuspended || fRestorePending) { t.p("no active pipe adopted\n"); return t.len; }
	LiveState *s = (LiveState *)IOMallocZero(sizeof(LiveState));
	Plan *pl = (Plan *)IOMallocZero(sizeof(Plan));
	if (!s || !pl) { if (s) IOFree(s, sizeof *s); if (pl) IOFree(pl, sizeof *pl); t.p("no memory\n"); return t.len; }
	dispLock();
	if (!fRegs || fPipe < 0 || fStopping || fSysSuspended || fRestorePending) {
		dispUnlock();
		IOFree(s, sizeof *s);
		IOFree(pl, sizeof *pl);
		t.p("no active pipe adopted\n");
		return t.len;
	}
	const int pb = fPipe == 0 ? 1 : 0;
	planLive(s, pb);
	const uint32_t sdeLive = rd(SDEISR) & kHpdPins;
	const uint32_t picaLive = fUma ? rd(intelxetc::kPicaInterruptIsr) : 0u;
	const uint32_t pipeMsaLive = rd(TR_(fPipe, 0x60410));
	const uint32_t pipeMiscLive = rd(TR_(fPipe, 0x70030));
	dispUnlock();
	t.p("second-pipe plan (%s) -- dry run: registers read, nothing written, no AUX (Linux v6.18 arithmetic, docs/design/DESIGN-second-pipe.md)\n",
	    fUma ? "MTL Display 14.00 UMA" : "BMG Display 14.01 dGPU");
	t.p("knob %s: %s; second pipe: %s; second framebuffer: %s\n", fUma ? "intelxefb_tc=1 / -intelxefb_pipeb" : "-intelxefb_pipeb",
	    fPipeBAllowed ? "on" : "off", fPipeB >= 0 ? "lit" : "off",
	    !fSecond ? "not published" : fSecond->connected() ? "published, connected" : "published, disconnected");
	if (fConnScanned) {
		for (int i = 0; i < kNumPorts; i++) {
			const Conn &c = fConn[i];
			Port p; (void)portInfo(kPorts[i], &p);
			t.p("  %-3s %s%s", p.name, c.panel ? "the panel" : c.live ? "live" : "-", c.dp ? ", DP" : "");
			if (fUma && c.tcMaxLanes) t.p(" [pin=%s owned=0x%x flip=%u]", intelxetc::pinAssignmentName(c.tcPin), (unsigned)c.tcOwnedLaneMask, (unsigned)c.tcCableFlipped);
			if (c.dp) t.p(" rev %x max 0x%02x x%u, \"%s\", %s %ux%u %u kHz", c.dpcd[0], c.dpcd[1], c.dpcd[2] & 0x1F, c.name,
			              c.modeOk ? "mode" : "NO mode", c.mode.hdisplay, c.mode.vdisplay, c.mode.clock);
			t.p("\n");
		}
	} else if (fUma) {
		t.p("connectors: not scanned (knob off); PICAINTERRUPT_ISR 0x%08x, SDEISR hotplug live 0x%08x\n", picaLive, sdeLive);
	} else {
		t.p("connectors: not scanned (knob off); SDEISR hotplug live 0x%08x\n", sdeLive);
	}
	// the request
	char spec[sizeof gPipeBMode];
	strlcpy(spec, gPipeBMode, sizeof spec);
	bool ok = true;
	int port = -1;
	if (char *colon = strchr(spec, ':')) {
		*colon = 0;
		port = portFromName(colon + 1);
		if (port < 0) { t.p("debug.intelxefb_pipeb_mode: port '%s' is not a, tc1-tc4\n", colon + 1); ok = false; }
	}
	const uint32_t selA = (s->funcCtl >> 27) & 0xF;
	const Conn *c = nullptr;
	if (port < 0)
		for (int i = 0; i < kNumPorts && port < 0; i++) if (!fConn[i].panel && fConn[i].dp) { port = fConn[i].port; c = &fConn[i]; }
	if (port < 0)
		for (int i = 0; i < kNumPorts && port < 0; i++) if ((uint32_t)kPorts[i] + 1 != selA) port = kPorts[i];
	if (!c) for (int i = 0; i < kNumPorts; i++) if (fConn[i].port == port && fConn[i].dp) c = &fConn[i];
	Timing mode = {};
	char src[64] = "";
	if (ok && !spec[0]) {
		mode = timingFromRegs(s->htotal, s->hsync, s->vtotal, s->vsync, s->funcCtl,
		                      s->linkN ? divRoundUp((uint64_t)(s->linkM & 0xFFFFFF) * s->valfreq, s->linkN & 0xFFFFFF) : 0);
		strlcpy(src, "pipe A's own timing (a second monitor like the first)", sizeof src);
	} else if (ok && !strcmp(spec, "edid")) {
		if (c && c->modeOk) { mode = c->mode; snprintf(src, sizeof src, "the EDID of the sink on the port"); }
		else { t.p("debug.intelxefb_pipeb_mode=edid: no scanned sink with a usable EDID mode on that port\n"); ok = false; }
	} else if (ok) {
		unsigned w = 0, h = 0, r = 0;
		const char *q = spec;
		while (*q >= '0' && *q <= '9') w = w * 10 + (unsigned)(*q++ - '0');
		if (*q == 'x') q++;
		while (*q >= '0' && *q <= '9') h = h * 10 + (unsigned)(*q++ - '0');
		if (*q == '@') q++;
		while (*q >= '0' && *q <= '9') r = r * 10 + (unsigned)(*q++ - '0');
		const bool normal = *q == 'n';
		intelxeedid::Mode m = {};
		if (w < 320 || h < 200 || r < 23 || w > 8192 || h > 8192 || r > 500 || !intelxeedid::cvt((int)w, (int)h, (int)r, !normal, &m)) {
			t.p("debug.intelxefb_pipeb_mode '%s': not WxH@Hz[n]\n", spec); ok = false;
		} else {
			mode = { (uint32_t)m.clock, (uint32_t)m.hdisplay, (uint32_t)m.hsync_start, (uint32_t)m.hsync_end, (uint32_t)m.htotal,
			         (uint32_t)m.vdisplay, (uint32_t)m.vsync_start, (uint32_t)m.vsync_end, (uint32_t)m.vtotal,
			         (m.flags & intelxeedid::kPHSync) != 0, (m.flags & intelxeedid::kPVSync) != 0 };
			snprintf(src, sizeof src, "drm_cvt_mode %ux%u@%u%s", w, h, r, normal ? "" : " reduced blanking");
		}
	}
	uint32_t rate = 810000, lanes = 4;
	if (c) {
		rate = umin(rateFromBwCode(c->dpcd[1]), 810000);
		lanes = umin(c->dpcd[2] & 0x1Fu, 4);
		if (fUma && c->tcMaxLanes) lanes = umin(lanes, c->tcMaxLanes);
	}
	const Request q = { pb, port, mode, rate, lanes, fUma, fCdclkKhz };
	const int e = computePlan(*s, q, pl);
	// pipe A
	const PipePlan &a = pl->a;
	if (e != kPipeA) {
		t.p("pipe %c (live, %s): output %s (PHY %c), x%u at %u kHz, %ux%u, htotal %u vtotal %u, sync %c%c, pixel clock %u kHz (%u.%03u Hz)\n",
		    'A' + fPipe, s->transconf & kEnable ? "on" : "off", pl->portA.name, 'A' + pl->portA.phy, a.link.lanes, a.link.rate,
		    a.t.hdisplay, a.t.vdisplay, a.t.htotal, a.t.vtotal, a.t.phsync ? '+' : '-', a.t.pvsync ? '+' : '-', a.t.clock,
		    refreshMilliHz(a.t) / 1000, refreshMilliHz(a.t) % 1000);
		t.p("  M/N      live  DATA_M 0x%08x DATA_N 0x%08x LINK_M 0x%08x LINK_N 0x%08x\n", s->dataM, s->dataN, s->linkM, s->linkN);
		t.p("           Linux DATA_M 0x%08x DATA_N 0x%08x LINK_M 0x%08x LINK_N 0x%08x  [%s]\n", dataMReg(a.mn), a.mn.dataN, a.mn.linkM,
		    a.mn.linkN, dataMReg(a.mn) == s->dataM && a.mn.dataN == (s->dataN & 0xFFFFFF) && a.mn.linkM == (s->linkM & 0xFFFFFF) &&
		    a.mn.linkN == (s->linkN & 0xFFFFFF) ? "match" : "DIFF (the GOP's choice of N; both describe the same ratio if close)");
		t.p("  timings  live  HTOTAL 0x%08x HBLANK 0x%08x HSYNC 0x%08x VTOTAL 0x%08x VBLANK 0x%08x VSYNC 0x%08x SCL %u PIPESRC 0x%08x\n",
		    s->htotal, s->hblank, s->hsync, s->vtotal, s->vblank, s->vsync, s->scl, s->pipesrc);
		t.p("           Linux HTOTAL 0x%08x HBLANK 0x%08x HSYNC 0x%08x VTOTAL 0x%08x VBLANK 0x%08x VSYNC 0x%08x SCL %u PIPESRC 0x%08x  [%s/%s]\n",
		    a.regs.htotal, a.regs.hblank, a.regs.hsync, a.regs.vtotal, a.regs.vblank, a.regs.vsync, a.regs.scl, a.regs.pipesrc,
		    same(a.regs.hblank, s->hblank), same(a.regs.vblank, s->vblank));
		t.p("  WM_LINETIME live 0x%x Linux 0x%x [%s]; TRANS_MSA_MISC 0x%x (Linux 0x%x); PIPE_MISC 0x%x (Linux 0x%x)\n", s->linetime & 0x1FF,
		    a.linetime, same(s->linetime & 0x1FF, a.linetime), pipeMsaLive, kMsaMisc, pipeMiscLive, kPipeMisc);
		const Latency lat = latencyFromRegs(s->lat01, s->lat23, s->lat45, s->latSagv);
		t.p("  latency us %u %u %u %u %u %u %u %u, SAGV block %u us (MTL_LATENCY 0x%08x 0x%08x 0x%08x, SAGV 0x%08x)\n", lat.us[0], lat.us[1],
		    lat.us[2], lat.us[3], lat.us[4], lat.us[5], lat.us[6], lat.us[7], lat.sagvUs, s->lat01, s->lat23, s->lat45, s->latSagv);
		t.p("  DDB live: plane 1 %u-%u, cursor %u-%u (CURCNTR 0x%x)\n", pl->aPlaneNow.start, pl->aPlaneNow.end, pl->aCursorNow.start,
		    pl->aCursorNow.end, s->curCtl);
		t.p("  DDB Linux, one pipe: pipe %u-%u, plane 1 %u-%u, cursor %u-%u (%u blocks), level %d fits, vblank allows %d, SAGV WM %s\n",
		    a.ddb.start, a.ddb.end, a.wm.plane.start, a.wm.plane.end, a.wm.cursor.start, a.wm.cursor.end, a.wm.cursorBlocks, a.wm.ddbLevel,
		    a.wm.vblankMaxLevel, a.wm.useSagv ? "used" : "not used");
		if (fUma) {
			for (int l = 0; l < kHwSagvWmLevels; l++)
				t.p("  PLANE_WM %d      live 0x%08x  Linux 0x%08x  [%s]\n", l, s->planeWm[l], a.wm.regWm[l], same(s->planeWm[l], a.wm.regWm[l]));
			t.p("  PLANE_WM SAGV(6) live 0x%08x  Linux 0x%08x  [%s]\n", s->planeWm[6], a.wm.regWm[6], same(s->planeWm[6], a.wm.regWm[6]));
			t.p("  PLANE_WM SAGVT(7) live 0x%08x  Linux 0x%08x  [%s]\n", s->planeWm[7], a.wm.regWm[7], same(s->planeWm[7], a.wm.regWm[7]));
			t.p("  PLANE_WM TRANS  live 0x%08x  Linux 0x%08x  [%s]  (MTL HAS_HW_SAGV_WM: 0-5 + SAGV(6) + SAGV_TRANS(7) + TRANS)\n",
			    s->planeWmTrans, a.wm.regTrans, same(s->planeWmTrans, a.wm.regTrans));
		} else {
			for (int l = 0; l < kWmLevels; l++) {
				const uint32_t lin = wmReg(a.wm.wm[l]), sg = l == 0 ? wmReg(a.wm.sagv0) : lin;
				t.p("  PLANE_WM %d  live 0x%08x  Linux 0x%08x%s", l, s->planeWm[l], lin, l == 0 ? "" : "\n");
				if (l == 0) t.p(" / SAGV 0x%08x  [%s]\n", sg, s->planeWm[0] == lin ? "match" : s->planeWm[0] == sg ? "match (SAGV)" : "DIFF");
			}
			t.p("  PLANE_WM T  live 0x%08x  Linux 0x%08x / SAGV 0x%08x  [%s]  (levels: [lines/blocks] differ when the GOP's DDB differs)\n",
			    s->planeWmTrans, wmReg(a.wm.trans), wmReg(a.wm.sagvTrans), s->planeWmTrans == wmReg(a.wm.trans) ? "match" :
			    s->planeWmTrans == wmReg(a.wm.sagvTrans) ? "match (SAGV)" : "DIFF");
		}
		t.p("  MBUS_CTL 0x%08x (joined %s), PIPE_MBUS_DBOX_CTL live 0x%08x Linux 0x%08x [%s], DBUF_CTL S1-S4 0x%08x 0x%08x 0x%08x 0x%08x "
		    "(powered 0x%x, min tracker %u, Linux %u)\n", s->mbusCtl, pl->joinedNow ? "yes" : "no", s->dbox[fPipe], a.dbox,
		    same(s->dbox[fPipe], a.dbox), s->dbufCtl[0], s->dbufCtl[1], s->dbufCtl[2], s->dbufCtl[3], pl->slicesNow, pl->trackerNow,
		    dbufMinTracker(pl->joinedNow));
		const PmDemand &pm = pl->pmdNow;
		t.p("  PMDEMAND 0x%08x 0x%08x: pipes %u dbufs %u phys %u plls %u ddiclk %u MHz cdclk %u MHz voltage %u qclk bw 0x%x scalers %u\n",
		    s->pmd0, s->pmd1, pm.pipes, pm.dbufs, pm.phys, pm.plls, pm.ddiclkMhz, pm.cdclkMhz, pm.voltage, pm.qclkBw, pm.scalers);
		t.p("  CDCLK_CTL 0x%08x, HSW_PWR_WELL_CTL2 0x%08x, memory: MTL_MEM_SS_INFO_GLOBAL 0x%08x, derated %u MB/s\n", s->cdclkCtl,
		    s->pwCtl2, s->memGlobal, pl->bwMBps);
	}
	// the second output
	if (ok) {
		const PipePlan &bp = pl->b;
		t.p("second output: %s -- %ux%u htotal %u vtotal %u, %u kHz (%u.%03u Hz), port %s, sink %s %u kHz x%u\n", src, mode.hdisplay,
		    mode.vdisplay, mode.htotal, mode.vtotal, mode.clock, refreshMilliHz(mode) / 1000, refreshMilliHz(mode) % 1000,
		    pl->portB.name ? pl->portB.name : "?", c ? "caps (scanned)" : "caps ASSUMED", rate, lanes);
		if (e == kOk || (e >= kCdclk && e != kPipeA)) {
			t.p("  pipe/transcoder %c, power well %d (request 0x%08x), PHY %c, AUX 0x%x, HPD SDE bit %d, TRANS_CLK_SEL 0x%08x\n", 'A' + pb,
			    pl->pwIdx, pwReq(pl->pwIdx), 'A' + pl->portB.phy, pl->portB.aux, __builtin_ctz(pl->portB.hpd), pl->portB.clkSel);
			t.p("  link %u kHz x%u at 24 bpp (C20 DP table %s), TRANS_DDI_FUNC_CTL 0x%08x (+ enable), SSC if pipe A has it and the sink allows\n",
			    bp.link.rate, bp.link.lanes, bp.link.rate == 162000 ? "RBR" : bp.link.rate == 270000 ? "HBR1" : bp.link.rate == 540000 ? "HBR2" : "HBR3",
			    pl->portB.ddiSel << 27 | 2u << 24 | (bp.link.lanes == 4 ? 3u : bp.link.lanes - 1) << 1 | bp.regs.funcSync);
			t.p("  HTOTAL 0x%08x HBLANK 0x%08x HSYNC 0x%08x VTOTAL 0x%08x VBLANK 0x%08x VSYNC 0x%08x SCL %u PIPESRC 0x%08x\n", bp.regs.htotal,
			    bp.regs.hblank, bp.regs.hsync, bp.regs.vtotal, bp.regs.vblank, bp.regs.vsync, bp.regs.scl, bp.regs.pipesrc);
			t.p("  DATA_M 0x%08x DATA_N 0x%08x LINK_M 0x%08x LINK_N 0x%08x, WM_LINETIME 0x%x, PIPE_MISC 0x%x, TRANS_MSA_MISC 0x%x, "
			    "PIPE_CHICKEN |= 0x%08x\n", dataMReg(bp.mn), bp.mn.dataN, bp.mn.linkM, bp.mn.linkN, bp.linetime, kPipeMisc, kMsaMisc, kPipeChickenSet);
			t.p("  DBUF: pipe A slices 0x%x (MBUS-relative %u-%u; its live plane %u-%u and cursor %u-%u %s), second pipe slices 0x%x "
			    "(relative %u-%u, bank +%u)\n", pl->a2.slices, pl->a2.ddb.start, pl->a2.ddb.end, pl->aPlaneNow.start, pl->aPlaneNow.end,
			    pl->aCursorNow.start, pl->aCursorNow.end,
			    pl->aKeepsDdb ? "stay as they are" : pl->aNeedsDdbShrink ? "will shrink safely to S1+S2 (aNeedsDdbShrink=1)" : "do NOT fit",
			    bp.slices, bp.ddb.start, bp.ddb.end, bp.mbusOffset);
			t.p("  DDB: plane 1 %u-%u, cursor %u-%u (%u blocks, cursor off), level %d fits, vblank allows %d, SAGV watermarks %s\n",
			    bp.wm.plane.start, bp.wm.plane.end, bp.wm.cursor.start, bp.wm.cursor.end, bp.wm.cursorBlocks, bp.wm.ddbLevel,
			    bp.wm.vblankMaxLevel, bp.wm.hwSagvWm ? (bp.wm.useSagv ? "in HW SAGV(6)/SAGV_TRANS(7)" : "disabled") : (bp.wm.useSagv ? "in level 0/TRANS" : "not used"));
			if (bp.wm.hwSagvWm) {
				t.p("  PLANE_WM 0-5 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x SAGV(6) 0x%08x SAGV_T(7) 0x%08x TRANS 0x%08x, PLANE_BUF_CFG 0x%08x, CUR_BUF_CFG 0x%08x\n",
				    bp.wm.regWm[0], bp.wm.regWm[1], bp.wm.regWm[2], bp.wm.regWm[3], bp.wm.regWm[4], bp.wm.regWm[5], bp.wm.regWm[6], bp.wm.regWm[7],
				    bp.wm.regTrans, bp.wm.regBufCfg, bp.wm.regCurBufCfg);
			} else {
				t.p("  PLANE_WM 0-7 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x TRANS 0x%08x, PLANE_BUF_CFG 0x%08x, CUR_BUF_CFG 0x%08x\n",
				    bp.wm.regWm[0], bp.wm.regWm[1], bp.wm.regWm[2], bp.wm.regWm[3], bp.wm.regWm[4], bp.wm.regWm[5], bp.wm.regWm[6], bp.wm.regWm[7],
				    bp.wm.regTrans, bp.wm.regBufCfg, bp.wm.regCurBufCfg);
			}
			t.p("  DBUF slices 0x%x -> 0x%x, min tracker %u -> %u, MBUS_CTL 0x%08x -> 0x%08x, PIPE_MBUS_DBOX_CTL A 0x%08x -> 0x%08x, second 0x%08x\n",
			    pl->slicesNow, pl->slicesNow | pl->slicesAfter, pl->trackerNow, pl->trackerAfter, s->mbusCtl, pl->mbusCtlAfter, s->dbox[fPipe],
			    bp.dbox, bp.dbox);
			t.p("  PMDEMAND 0x%08x 0x%08x -> before 0x%08x 0x%08x -> after 0x%08x 0x%08x (pipes %u dbufs %u phys %u plls %u ddiclk %u MHz scalers %u)\n",
			    s->pmd0, s->pmd1, pl->pmd0Pre, pl->pmd1Pre & ~PMDEMAND_REQ, pl->pmd0Post, pl->pmd1Post & ~PMDEMAND_REQ, pl->pmdPost.pipes,
			    pl->pmdPost.dbufs, pl->pmdPost.phys, pl->pmdPost.plls, pl->pmdPost.ddiclkMhz, pl->pmdPost.scalers);
			t.p("  CDCLK %u kHz: needed pipe A %u, second %u; memory bandwidth %u of %u MB/s%s\n",
			    pl->cdclkLimitKhz ? pl->cdclkLimitKhz : kBmgCdclk, a.minCdclk, bp.minCdclk,
			    pl->needMBps, pl->bwMBps, pl->bwMBps ? "" : " (no QGV information)");
		}
		t.p("verdict: %s%s\n", e ? "REFUSED: " : (fUma ? "OK -- this is what intelxefb_tc=1 / -intelxefb_pipeb would program" : "OK -- this is what -intelxefb_pipeb would program"), e ? errName(e) : "");
	}
	IOFree(s, sizeof *s);
	IOFree(pl, sizeof *pl);
	return t.len;
}

static int intelxefb_pipeb_plan SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	const int cap = 16384;
	char *b = (char *)IOMalloc(cap);
	if (!b) return ENOMEM;
	int n = gThumbFB->pipeBPlanText(b, cap);
	if (n < 0) n = 0;
	if (n > cap - 1) n = cap - 1;
	const int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, cap);
	return err;
}

static int intelxefb_pipeb SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gThumbFB->pipeBState();
	const int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v < 0 || v > 2) return EINVAL;
	return gThumbFB->pipeBCommand(v);
}

static int intelxefb_thumb SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	enum { W = 320, H = 180 };
	if (!gThumbFB) return ENODEV;
	if (!req->oldptr) return SYSCTL_OUT(req, nullptr, W * H * 4);
	uint32_t *buf = (uint32_t *)IOMalloc(W * H * 4);
	if (!buf) return ENOMEM;
	int err = gThumbFB->thumb(buf, W, H) ? SYSCTL_OUT(req, buf, W * H * 4) : ENODEV;
	IOFree(buf, W * H * 4);
	return err;
}

#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
static int intelxefb_peek SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	uint32_t off = gPeekOff, v = 0;
	if (req->newptr) {
		int err = SYSCTL_IN(req, &off, sizeof(off));
		if (err) return err;
		if (!gThumbFB->peek(off, &v)) return EINVAL;
		gPeekOff = off;
	}
	if (!gThumbFB->peek(gPeekOff, &v)) return EINVAL;
	return SYSCTL_OUT(req, &v, sizeof(v));
}
#endif

static int intelxefb_mode SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int mode = gThumbFB->currentMode();
	int err = sysctl_handle_int(oidp, &mode, 0, req);
	if (err || !req->newptr) return err;
	return gThumbFB->testMode(mode) ? 0 : EINVAL;
}

#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
static int intelxefb_poke SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	uint32_t v = 0;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	return gThumbFB->poke(gPeekOff, v) ? 0 : EINVAL;
}

static int intelxefb_dpcd SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = -1;
	if (req->newptr) {
		uint32_t in = 0;
		int err = SYSCTL_IN(req, &in, sizeof(in));
		if (err) return err;
		if (in & 0x40000000u) {
			uint8_t b = (uint8_t)in;
			gDpcdAddr = (in >> 8) & 0xFFFFF;
			if (gThumbFB->dpcd(gDpcdAddr, &b, 1, true)) return EIO;
		} else gDpcdAddr = in & 0xFFFFF;
	}
	uint8_t b = 0;
	if (!gThumbFB->dpcd(gDpcdAddr, &b, 1, false)) v = b;
	return SYSCTL_OUT(req, &v, sizeof(v));
}
#endif

static int intelxefb_link SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gLinkResult;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v < 0 || v > 6) return EINVAL;
	if (!OSCompareAndSwap(0, 1, &gLinkBusy)) return EBUSY;
	gLinkResult = gThumbFB->linkAction(v);
	gLinkBusy = 0;
	return 0;
}

static int intelxefb_linklog SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	return SYSCTL_OUT(req, IntelXeLink::logText(), IntelXeLink::logLength() + 1);
}

static int intelxefb_crop SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	enum { W = 256, H = 128 };
	if (!gThumbFB) return ENODEV;
	if (!req->oldptr) return SYSCTL_OUT(req, nullptr, W * H * 4);
	uint32_t *buf = (uint32_t *)IOMalloc(W * H * 4);
	if (!buf) return ENOMEM;
	int err = gThumbFB->crop(buf, gCropXY >> 16, gCropXY & 0xFFFF, W, H) ? SYSCTL_OUT(req, buf, W * H * 4) : ENODEV;
	IOFree(buf, W * H * 4);
	return err;
}

static int intelxefb_vrr SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gThumbFB->vrrState();
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v < -1 || v > 1) return EINVAL;
	if (!OSCompareAndSwap(0, 1, &gLinkBusy)) return EBUSY;
	err = gThumbFB->vrrSet(v);
	gLinkBusy = 0;
	return err;
}

static int intelxefb_vrrlog SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!req->oldptr) return SYSCTL_OUT(req, nullptr, sizeof(uint32_t) + sizeof gVrrLog);
	uint32_t idx = gVrrLogIdx;
	int err = SYSCTL_OUT(req, &idx, sizeof idx);
	return err ? err : SYSCTL_OUT(req, gVrrLog, sizeof gVrrLog);
}

static int intelxefb_vrrinfo SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	char *b = (char *)IOMalloc(2048);
	if (!b) return ENOMEM;
	int n = gThumbFB->vrrInfo(b, 2048);
	if (n < 0) n = 0; if (n > 2047) n = 2047;
	int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, 2048);
	return err;
}

static int intelxefb_lifecycle SYSCTL_HANDLER_ARGS
{
	if (!gThumbFB) return ENODEV;
	char buf[512];
	const int n = gThumbFB->lifecycleInfo(buf, sizeof buf);
	if (n < 0 || (size_t)n >= sizeof buf) return EOVERFLOW;
	return SYSCTL_OUT(req, buf, (size_t)n + 1);
}

static int intelxefb_pacing SYSCTL_HANDLER_ARGS
{
	if (!gThumbFB) return ENODEV;
	char *b = (char *)IOMalloc(4096);
	if (!b) return ENOMEM;
	int n = gThumbFB->pacingInfo(b, 4096);
	if (n < 0) n = 0; if (n > 4095) n = 4095;
	int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, 4096);
	return err;
}

static int intelxefb_vram_pool SYSCTL_HANDLER_ARGS
{
	if (!gThumbFB) return ENODEV;
	char b[768];
	int n = gThumbFB->vramPoolInfo(b, sizeof b);
	if (n < 0) n = 0;
	if ((size_t)n >= sizeof b) n = (int)(sizeof b - 1);
	return SYSCTL_OUT(req, b, (size_t)n + 1);
}

static int intelxefb_vrr_stats_reset SYSCTL_HANDLER_ARGS
{
	int v = 0;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (!gThumbFB) return ENODEV;
	if (v == 1) gThumbFB->vblStatsReset();
	return 0;
}

static int intelxefb_vrr_modes SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gThumbFB->vrrModesState();
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v != 0 && v != 1) return EINVAL;
	gThumbFB->vrrModesSet(v);
	return 0;
}

// ---- power protocol: test, recovery, state (v10e) -------------------------------------------------------------------
// debug.intelxefb_pm=2, only while the display sleeps (power state 1, doze; WindowServer has acknowledged the dim and draws
// nothing): (1) IOGraphics' system-sleep step for this framebuffer -- WillSleep(false), WillSleep(true), pagingState
// off, inside the system and controller gates as IOFramebuffer::systemWork does it; (2) changePowerStateTo(0): the
// framebuffer goes to 0 through IOFramebuffer::setPowerState and IOGraphics' power work, as at system sleep;
// (3) changePowerStateTo(1): leaving 0 the same way, which must bring pagingState back through handleEvent(DidWake)
// on IOGraphics' power thread. PASS = pagingState back with no fallback; otherwise the gated recovery restores it
// (WindowServer is never left waiting) and the result says which step failed. Nothing touches the GPU or the link.
void IntelXeFramebuffer::pmTestRun()
{
	const uint32_t fb0 = fPmFallbacks;
	const uint64_t t0 = mach_absolute_time();
	auto ms = [t0]() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns); return (unsigned)(ns / 1000000); };
	int ok = 0;
	IOReturn r = withGates(&IntelXeFramebuffer::sleepStepGated, (intptr_t)&ok, "pm test");
	if (r || !ok) {
		snprintf(fPmTest, sizeof fPmTest, "NOT RUN: sleep step 0x%x (needs paging on and power state 1, now %u)", r, fPowerOrd);
		FBLOG("pm test: %s", fPmTest); fPmTestBusy = 0; return;
	}
	changePowerStateTo(0);
	for (int t = 0; t < 80 && fPowerOrd != 0; t++) IOSleep(100);
	const bool reached0 = fPowerOrd == 0;
	const unsigned t1 = ms();
	changePowerStateTo(1);
	for (int t = 0; t < 80 && !pagingState; t++) IOSleep(100);
	const unsigned t2 = ms();
	const bool paging = pagingState, viaHandleEvent = paging && fPmFallbacks == fb0;
	if (!paging) (void)familyWake("pm test: recovery", -1);
	snprintf(fPmTest, sizeof fPmTest, "%s: power 1->0 %s (%u ms), 0->%u, pagingState %s (%u ms)%s",
	         viaHandleEvent && reached0 ? "PASS" : "FAIL", reached0 ? "done" : "NOT reached (children hold it)", t1,
	         fPowerOrd, paging ? (viaHandleEvent ? "back by handleEvent(DidWake) on IOGraphics' power thread" : "back by the fallback") : "NOT back",
	         t2, paging ? "" : ", recovered by the gated family wake");
	FBLOG("pm test: %s", fPmTest);
	fPmTestBusy = 0;
}

int IntelXeFramebuffer::pmCommand(int cmd)
{
	if (cmd == 1) {   // recovery: only what a stuck wake looks like (paging off, framebuffer powered)
		const IOReturn r = familyWake("debug.intelxefb_pm=1", -1);
		if (r == kIOReturnSuccess) { fPmRecovers++; return 0; }
		FBLOG("pm: recovery: 0x%x (%s)", r, r == kIOReturnNoResources ? "paging is on, nothing waits" :
		      r == kIOReturnNotReady ? "framebuffer in power state 0" : "gates busy or no gates");
		return r == kIOReturnNoResources ? 0 : EBUSY;
	}
	if (cmd == 2) {
		if (!opened || !pagingState || fPowerOrd != 1 || !fPmTestCall) return EBUSY;   // display must be asleep (doze)
		if (!OSCompareAndSwap(0, 1, (volatile UInt32 *)&fPmTestBusy)) return EBUSY;
		snprintf(fPmTest, sizeof fPmTest, "running");
		thread_call_enter(fPmTestCall);
		return 0;
	}
	return EINVAL;
}

int IntelXeFramebuffer::pmInfo(char *b, int n)
{
	// cursor registers of this pipe (pipe-relative offsets of pipe A, 0x1000 apart)
	auto cr = [&](uint32_t a) -> uint32_t { return (fRegs && fPipe >= 0) ? rd(a + (uint32_t)fPipe * 0x1000u) : 0u; };
	constexpr uint32_t CURCNTR = 0x70080u, CURBASE = 0x70084u, CURPOS = 0x70088u, CUR_BUF_CFG = 0x7017Cu, CUR_WM_0 = 0x70140u,
	                   CUR_FBC_CTL = 0x700A0u;
	return snprintf(b, (size_t)n, "power %u (applied ->0 %u ->1 %u ->2 %u, before open %u, off IOGraphics' threads %u), opened %d, "
	                "pagingState %d | IOGraphics notifications WillSleep %d/%d DidWake %d/%d (info false/true), DidPowerOn %d, "
	                "WillPowerOff %d | DidWake fallbacks %u, recoveries %u, guard %u (guard %s) | test: %s | system sleep: "
	                "suspends %u, resumes %u (failed %u); colour registers found after the last wake: PLANE_COLOR_CTL 0x%08x "
	                "PIPE_CSC_MODE 0x%08x GAMMA_MODE 0x%08x PLANE_CTL 0x%08x (0xffffffff: no wake yet); now PLANE_COLOR_CTL 0x%08x | "
	                "cursor VRAM 0x%llx (%s), L2 flushes %u, failed %u | cursor image %u: fnv 0x%08x  %08x %08x %08x %08x | "
	                "CURCNTR 0x%08x CURBASE 0x%08x CURSURFLIVE 0x%08x CURPOS 0x%08x CUR_BUF_CFG 0x%08x CUR_WM0 0x%08x CUR_CHICKEN 0x%08x "
	                "CUR_FBC_CTL 0x%08x, PTE[0] 0x%016llx PTE[63] 0x%016llx",
	                fPowerOrd, fPmApplied[0], fPmApplied[1], fPmApplied[2], fPmDirect, fPmOffThread, (int)opened, (int)pagingState,
	                (int)fEvWillSleep[0], (int)fEvWillSleep[1], (int)fEvDidWake[0], (int)fEvDidWake[1], (int)fEvDidPowerOn,
	                (int)fEvWillPowerOff, fPmFallbacks, fPmRecovers, fPmGuardHits, gPmGuard ? "on" : "off", fPmTest,
	                fSuspends, fResumes, fResumeFails, fWakeColorCtl, fWakeCscMode, fWakeGammaMode, fWakePlaneCtl,
	                (fPipe >= 0 && fRegs) ? rd(PLANE_COLOR_CTL(fPipe)) : 0u,
	                fCurDpa, fCurBo ? "IntelXe.kext display buffer" : "fixed fallback", fL2Flushes, fL2Fails,
	                fCurRenders, fCurFnv, fCurW[0], fCurW[1], fCurW[2], fCurW[3],
	                cr(CURCNTR), cr(CURBASE), cr(0x700ACu), cr(CURPOS), cr(CUR_BUF_CFG), cr(CUR_WM_0), cr(0x700A4u), cr(CUR_FBC_CTL),
	                fRegs ? (unsigned long long)pte(kCurGgtt) : 0ull, fRegs ? (unsigned long long)pte(kCurGgtt + 63 * 0x1000) : 0ull);
}

static int intelxefb_pm SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gThumbFB->pagingOn();
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	return gThumbFB->pmCommand(v);
}

static int intelxefb_hpd SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = 0;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	return gThumbFB->hpdTrigger(v);
}

static int intelxefb_hpdinfo SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	char *b = (char *)IOMalloc(1024);
	if (!b) return ENOMEM;
	int n = gThumbFB->hpdInfo(b, 1024);
	if (n < 0) n = 0; if (n > 1023) n = 1023;
	int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, 1024);
	return err;
}

static int intelxefb_edid_reprobe SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = 0;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v != 1) return EINVAL;
	return gThumbFB->edidReprobe();
}

#if defined(INTELXE_DEBUG) && INTELXE_DEBUG
static int intelxefb_edid_test_drop_displayid SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	int v = gEdidDropDisplayId;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v != 0 && v != 1) return EINVAL;
	gEdidDropDisplayId = v;
	FBLOG("edid: test knob: re-reads %s", v ? "drop their DisplayID blocks" : "as read");
	return 0;
}
#endif

static int intelxefb_edidinfo SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	char *b = (char *)IOMalloc(1024);
	if (!b) return ENOMEM;
	int n = gThumbFB->edidInfo(b, 1024);
	if (n < 0) n = 0; if (n > 1023) n = 1023;
	int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, 1024);
	return err;
}

static int intelxefb_pminfo SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	char *b = (char *)IOMalloc(2048);
	if (!b) return ENOMEM;
	int n = gThumbFB->pmInfo(b, 2048);
	if (n < 0) n = 0; if (n > 2047) n = 2047;
	int err = SYSCTL_OUT(req, b, (size_t)n + 1);
	IOFree(b, 2048);
	return err;
}

static int intelxefb_irq SYSCTL_HANDLER_ARGS
{
	if (!rootOnly()) return EPERM;
	if (!gThumbFB) return ENODEV;
	int v = gThumbFB->irqState();
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v != 0 && v != 1) return EINVAL;
	return gThumbFB->irqSet(v);
}

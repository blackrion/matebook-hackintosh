// SPDX-License-Identifier: MIT
// IntelXeFB: what paces the display, as plain data and pure functions, so debug.intelxefb_pacing can be checked off the
// machine (tests/pacing_test.cpp).
//
// The VBL thread call (vblFire, vblFireVrr) is the only clock WindowServer gets from this framebuffer: it calls the VBL
// clients (IOFramebuffer's handleVBL, which keeps vblTime/vblDelta in the shared page, and the accelerator's display
// pipe) once per frame the pipe scans out, and completes the flip in flight (NMXAccel's present). It runs from the pipe's
// vblank interrupt (through IntelXe.kext) or, without one, from a timer on the pipe's own frame counter and timestamps;
// under VRR from a timer at the decision lines. A count since the last wake of each of these tells whether a report's
// low frame rate comes from the vblanks (the pipe, the interrupt, the clients) or from what is presented on them.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>   // snprintf (the kext has the kernel's)
#endif

namespace intelxepace {

// A display-only sleep (power 2 -> 1) can still receive a final composition.
// There is no surface latch to await until the plane is enabled again. Keep
// explicit home operations available for unmap/retirement while blanked.
static inline bool completeWithoutLatch(bool uma, bool blanked, bool suspended, bool restoring, uint32_t op)
{
	return suspended || restoring || (uma && blanked && op == 2);
}

static inline uint32_t sinceStamp(uint32_t stamp, uint32_t counter, uint64_t frameNs)
{
	const uint32_t elapsed = counter - stamp; // modulo 2^32 microseconds
	return frameNs && elapsed <= 2 * (frameNs / 1000) ? elapsed : ~0u;
}

// A vblank may latch a new timestamp between MMIO reads. Retry once, never spin.
struct PhaseSample { uint32_t us; bool reread; };
template<class Stamp, class Now>
static inline PhaseSample samplePhase(Stamp stamp, Now now, uint64_t frameNs)
{
	if (!frameNs) return {~0u, false};
	const uint32_t first = stamp();
	uint32_t counter = now();
	const uint32_t last = stamp();
	if (first != last) counter = now();
	return {sinceStamp(last, counter, frameNs), first != last};
}
template<class Stamp, class Now>
static inline uint32_t phaseUs(Stamp stamp, Now now, uint64_t frameNs)
{
	return samplePhase(stamp, now, frameNs).us;
}

// microsecond samples: count, sum, max
struct Lat {
	uint32_t n, max;
	uint64_t sum;
	void add(uint32_t us) { n++; sum += us; if (us > max) max = us; }
	uint32_t avg() const { return n ? (uint32_t)(sum / n) : 0; }
};

// One serialized MTL thread call serves both the IRQ and the watchdog. XNU
// lets a delayed enter replace an immediate one, even with OPTIONS_ONCE.
// Hold the same lock through the decision AND the corresponding enter.
struct Wake {
	bool pending, active, closed;
	uint64_t oldestVbl; // zero for a fault-only kick
	uint32_t merged, protectedIrqs;
	bool kick(uint64_t at) {
		if (closed) return false;
		if (pending) ++merged;
		pending = true;
		if (!oldestVbl) oldestVbl = at;
		return true;
	}
	uint64_t take() {
		const uint64_t at = oldestVbl;
		oldestVbl = 0;
		pending = false;
		return at;
	}
	bool allowDelay() {
		if (closed) return false;
		if (pending) ++protectedIrqs;
		return !pending;
	}
	bool begin() {
		if (closed || active) return false;
		active = true;
		return true;
	}
	bool finish() {
		const bool notify = active && closed;
		active = false;
		return notify;
	}
	void close() {
		closed = true;
		take();
	}
};

// Count one sample at entry to the first enabled client of each hardware
// frame. Preserve the old all-dispatch population separately, including
// empty passes and synthetic VRR ticks, for comparisons across boots.
struct CallbackLatency : Lat {
	uint32_t bins[5], empty, ticks, unknown, irqTail, timerTail;
	uint32_t worstQueueUs, worstWorkUs;
	bool worstIrq;
	Lat dispatch;
	void record(uint32_t us, bool delivered, bool hardware, bool irq, uint32_t queueUs, uint32_t workUs) {
		if (us != ~0u) dispatch.add(us);
		if (!delivered) { ++empty; return; }
		if (!hardware) { ++ticks; return; }
		if (us == ~0u) { ++unknown; return; }
		if (!n || us > max) { worstQueueUs = queueUs; worstWorkUs = workUs; worstIrq = irq; }
		add(us);
		++bins[us < 100 ? 0 : us < 500 ? 1 : us < 1000 ? 2 : us < 2000 ? 3 : 4];
		if (us >= 2000) ++(irq ? irqTail : timerTail);
	}
};

enum Source { kSrcIrq = 0, kSrcPoll, kSrcVrrIrq, kSrcVrrPoll };
static inline Source source(bool vrrOn, bool irqOn)
{
	return vrrOn ? (irqOn ? kSrcVrrIrq : kSrcVrrPoll) : (irqOn ? kSrcIrq : kSrcPoll);
}
static inline const char *sourceName(Source s)
{
	switch (s) {
	case kSrcIrq:     return "vblank interrupt";
	case kSrcPoll:    return "polling timer (frame counter)";
	case kSrcVrrIrq:  return "VRR timer + vblank interrupt";
	case kSrcVrrPoll: return "VRR timer (polling)";
	}
	return "?";
}

// events over ns as milli-Hz (0 when less than a microsecond passed). In microseconds, so 64 bits hold any count a
// framebuffer reaches (events * 1e9 stays below 2^64 up to 1.8e10 events).
static inline uint32_t rateMilliHz(uint64_t events, uint64_t ns)
{
	const uint64_t us = ns / 1000;
	if (!us || events > 18000000000ull) return 0;
	const uint64_t v = events * 1000000000ull / us;
	return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v;
}
static inline uint32_t milliHzFromFrameNs(uint64_t frameNs) { return frameNs ? (uint32_t)(1000000000000ull / frameNs) : 0; }

enum { kSlots = 4, kPipes = 4 };

// The counters a baseline is taken of (at start and at the end of every resume) and read against.
struct Counters {
	uint64_t ns;                   // mach time in ns
	uint32_t frame;                // the pipe's frame counter (PIPE_FRMCOUNT)
	uint32_t irqVbl[kPipes];       // vblank interrupts seen per pipe (any pipe whose IIR had PIPE_VBLANK)
	uint32_t irqCalls;             // display interrupts IntelXe.kext forwarded
	uint32_t vblCalls[kSlots];     // VBL client calls per slot
	uint32_t runs, kicks;          // VBL thread runs, and interrupt kicks of it
	uint32_t flips, flipLate;      // flips completed (PLANE_SURFLIVE showed them), and the late ones (100 ms)
};

struct Slot {
	bool registered, on;
	const char *cls;               // the client's class (IOFramebuffer itself, NMXAccel's display pipe ...)
};

struct Snapshot {
	Source src;
	int pipe;                      // 0 = A
	uint64_t frameNs;              // the period the timer and NMXAccel use (fFrameNs)
	uint32_t modeMilliHz;          // the current mode's refresh (pixel clock / totals)
	uint32_t flipWaitUs;           // NVRMFlipWaitUs
	bool vblLocked;                // timestamps live at start: the timer follows FRMTMSTMP
	uint32_t usSinceVbl;           // now - FRMTMSTMP (~0u: not live)
	const char *baseWhy;           // "start" or "resume"
	uint32_t resumes, suspends;
	Counters base, now;
	Slot slot[kSlots];
	CallbackLatency cbLate;
	bool serialized;
	uint32_t merged, protectedIrqs;
	Lat flipSeen;                  // flip completions: us after the start of vblank they latched at
	uint32_t irqFallbacks;         // times vblank interrupts stopped and polling took over
	uint64_t irqFallbackAgoMs;     // since the last one (0: none)
	uint32_t vblmWrites, vblm;     // kConnectionVBLMultiplier writes (IOGraphics scales IOFBCurrentPixelCount by vblm/65536)
	uint32_t evDidPowerOn, evWillPowerOff, evDidWake, evWillSleep;
};

// One line per topic. Rates are over the time since the baseline. Returns the length written (at most n - 1).
static inline int format(char *b, size_t n, const Snapshot &s)
{
	if (!n) return 0;
	b[0] = 0;
	size_t at = 0;
	auto put = [&](int r) { if (r > 0) at += (size_t)r; if (at >= n) at = n ? n - 1 : 0; };
	const uint64_t ns = s.now.ns > s.base.ns ? s.now.ns - s.base.ns : 0;
	const uint32_t mode = s.modeMilliHz, per = milliHzFromFrameNs(s.frameNs);
	put(snprintf(b + at, n - at, "source: %s, pipe %c, period %llu ns (%u.%03u Hz), mode %u.%03u Hz, flip wait %u us, timestamps %s (%u us since vblank)\n",
	       sourceName(s.src), 'A' + (s.pipe >= 0 && s.pipe < 26 ? s.pipe : 0), (unsigned long long)s.frameNs, per / 1000, per % 1000,
	       mode / 1000, mode % 1000, s.flipWaitUs, s.vblLocked ? "locked" : "free-running", s.usSinceVbl));
	const uint32_t frames = s.now.frame - s.base.frame, fr = rateMilliHz(frames, ns);
	put(snprintf(b + at, n - at, "since %s (%llu ms ago; %u resumes, %u suspends): pipe frames %u (%u.%03u Hz)\n", s.baseWhy ? s.baseWhy : "?",
	       (unsigned long long)(ns / 1000000), s.resumes, s.suspends, frames, fr / 1000, fr % 1000));
	put(snprintf(b + at, n - at, "vblank irqs per pipe:"));
	for (int p = 0; p < kPipes; p++) {
		const uint32_t d = s.now.irqVbl[p] - s.base.irqVbl[p], r = rateMilliHz(d, ns);
		put(snprintf(b + at, n - at, " %c %u (%u.%03u Hz)", 'A' + p, d, r / 1000, r % 1000));
	}
	put(snprintf(b + at, n - at, "; display irqs %u; total %c %u\n", s.now.irqCalls - s.base.irqCalls, 'A' + (s.pipe >= 0 && s.pipe < kPipes ? s.pipe : 0),
	       s.pipe >= 0 && s.pipe < kPipes ? s.now.irqVbl[s.pipe] : 0));
	const uint32_t runs = s.now.runs - s.base.runs, kicks = s.now.kicks - s.base.kicks;
	put(snprintf(b + at, n - at, "vbl thread: %u runs, %u from the interrupt, %u from the timer; interrupt fallbacks to polling %u",
	       runs, kicks, runs > kicks ? runs - kicks : 0, s.irqFallbacks));
	if (s.irqFallbacks) put(snprintf(b + at, n - at, " (last %llu ms ago)", (unsigned long long)s.irqFallbackAgoMs));
	put(snprintf(b + at, n - at, "\n"));
	for (int i = 0; i < kSlots; i++) {
		const Slot &c = s.slot[i];
		if (!c.registered) continue;
		const uint32_t d = s.now.vblCalls[i] - s.base.vblCalls[i], r = rateMilliHz(d, ns);
		put(snprintf(b + at, n - at, "vbl client %d %s: %s, %u calls (%u.%03u Hz)\n", i, c.cls ? c.cls : "?", c.on ? "on" : "OFF", d, r / 1000, r % 1000));
	}
	put(snprintf(b + at, n - at, "vbl calls after the start of vblank: %u, avg %u us, max %u us\n", s.cbLate.n, s.cbLate.avg(), s.cbLate.max));
	if (s.serialized) {
		const auto &c = s.cbLate;
		put(snprintf(b + at, n - at, "vbl client latency us: <100=%u 100-499=%u 500-999=%u 1000-1999=%u >=2000=%u"
		     " (irq=%u timer=%u); at max: wake=%s irq_to_thread_us=%u thread_to_client_us=%u\n",
		     c.bins[0], c.bins[1], c.bins[2], c.bins[3], c.bins[4], c.irqTail, c.timerTail,
		     !c.n ? "none" : c.worstIrq ? "irq" : "timer", c.worstQueueUs, c.worstWorkUs));
		put(snprintf(b + at, n - at, "vbl dispatch: valid=%u avg_us=%u max_us=%u empty=%u synthetic=%u unknown=%u"
		     " merged_kicks=%u protected_irqs=%u\n",
		     c.dispatch.n, c.dispatch.avg(), c.dispatch.max, c.empty, c.ticks, c.unknown, s.merged, s.protectedIrqs));
	}
	const uint32_t flips = s.now.flips - s.base.flips, frr = rateMilliHz(flips, ns);
	put(snprintf(b + at, n - at, "flips %u (%u.%03u Hz), late %u; seen after the start of vblank: avg %u us, max %u us\n", flips, frr / 1000, frr % 1000,
	       s.now.flipLate - s.base.flipLate, s.flipSeen.avg(), s.flipSeen.max));
	put(snprintf(b + at, n - at, "VBL multiplier (vblm) writes %u, last 0x%x; power events: DidPowerOn %u WillPowerOff %u DidWake %u WillSleep %u",
	       s.vblmWrites, s.vblm, s.evDidPowerOn, s.evWillPowerOff, s.evDidWake, s.evWillSleep));
	return (int)at;
}

} // namespace intelxepace

// SPDX-License-Identifier: MIT
// Host-testable handover and power-plane policy. Timestamps are monotonic
// microseconds, so the two kexts' absolute start times can be correlated.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>
#endif

namespace xelife {

// Synchronous "intelxePowerEvent" v1 extension. Older handlers ignore
// events other than suspend/resume and GT reset (1..4).
constexpr uint32_t kQuiesceDisplay = 5;

#ifdef KERNEL
inline uint64_t nowUs() {
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000;
}
#endif

struct Stamp {
	uint64_t value = 0;
	uint64_t get() const { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }
	bool mark(uint64_t us) {
		if (!us) return false; // zero is the unobserved sentinel
		uint64_t empty = 0;
		return __atomic_compare_exchange_n(&value, &empty, us, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
	}
	long long since(const Stamp &base) const {
		const uint64_t start = base.get(), end = get();
		return start && end >= start ? (long long)(end - start) : -1;
	}
};

// A live GOP surface was already checked page by page at adoption. Recheck
// the complete home layout after link setup, before accepting it as current.
struct GopPlane {
	uint32_t width, height, pitch, surface;
	uint32_t activeWidth, activeHeight, size, stride, pos, offset, auxDist, armed, live;
	bool enabled, linearBgra, scaled;
	bool reusable() const {
		return enabled && linearBgra && !scaled && width && width <= 65535u && height && height <= 65535u &&
		       activeWidth == width && activeHeight == height &&
		       size == (((height - 1) << 16) | (width - 1)) &&
		       pitch >= width * 4 && !(pitch & 63u) && (stride & 4095u) == pitch / 64 &&
		       !pos && !offset && !auxDist && armed == surface && live == surface;
	}
};

struct Framebuffer {
	Stamp start, gop, panel, mode, bpc10, published, firstFlip;
	Stamp shutdown, drained, dimmed, blanked, finished;
	bool inherited = false;
	uint32_t brightnessReplays = 0;
	enum Status : uint32_t {
		DrainTimeout = 1, NoAccess = 2, AlreadyBlank = 4, NoBacklight = 8, DimFailed = 16, BlankFailed = 32
	};
	uint32_t status = 0;
	void note(Status flag) { __atomic_fetch_or(&status, uint32_t(flag), __ATOMIC_RELAXED); }
	uint32_t flags() const { return __atomic_load_n(&status, __ATOMIC_RELAXED); }

	enum class PowerPath { Family, Direct, Terminal };
	PowerPath powerPath(bool opened) const {
		if (shutdown.get()) return PowerPath::Terminal;
		return opened ? PowerPath::Family : PowerPath::Direct;
	}

	bool sameBootBrightness(bool resumed, bool active, uint32_t goal, uint32_t raw,
	                        bool valid, uint32_t readback) const {
		return inherited && !resumed && !firstFlip.get() && active && goal &&
		       goal == raw && valid && readback == goal;
	}
	// Both PM siblings may initiate this pass. The caller serializes the
	// entire operation, including completion of the abandoned flip. Do not
	// release the scanout client's hold before trying to blank the plane.
	template<class Clock, class Drain, class Darken, class Retire>
	bool halt(bool uma, Clock now, Drain drain, Darken darken, Retire retire) {
		if (!uma || !shutdown.mark(now())) return false;
		if (drain()) drained.mark(now());
		else note(DrainTimeout);
		darken();
		retire();
		finished.mark(now());
		return true;
	}
	template<class Clock, class Dim, class Blank>
	void darken(bool accessible, bool alreadyBlank, bool backlight, Clock now, Dim dim, Blank blank) {
		if (alreadyBlank) { note(AlreadyBlank); return; }
		if (!accessible) { note(NoAccess); return; }
		if (!backlight) note(NoBacklight);
		else if (dim()) dimmed.mark(now());
		else note(DimFailed);
		// A lost AUX reply must not veto the plane disable.
		if (blank()) blanked.mark(now());
		else note(BlankFailed);
	}
	int format(char *out, size_t len) const {
		return snprintf(out, len, "fb_start_us=%llu gop_us=%lld panel_us=%lld mode_us=%lld bpc10_us=%lld"
		    " published_us=%lld first_flip_us=%lld inherited_gop=%u brightness_replays_skipped=%u"
		    " shutdown_start_us=%llu drained_us=%lld dimmed_us=%lld blanked_us=%lld finished_us=%lld halt_flags=0x%x",
		    (unsigned long long)start.get(), gop.since(start), panel.since(start), mode.since(start),
		    bpc10.since(start), published.since(start), firstFlip.since(start), (unsigned)inherited,
		    __atomic_load_n(&brightnessReplays, __ATOMIC_RELAXED), (unsigned long long)shutdown.get(),
		    drained.since(shutdown), dimmed.since(shutdown), blanked.since(shutdown), finished.since(shutdown), flags());
	}
};

enum class Request { Other, PowerOff, Restart };

struct Gpu {
	Stamp start, notice, shutdown, display, gt, finished;
	bool announce(Request request, uint64_t us) {
		return request != Request::Other && notice.mark(us);
	}
	// Called under the PM transition lock. Ordinary setPowerState(0) is
	// sleep. A terminal systemWillShutdown also works without a notifier.
	template<class Clock, class Display, class Stop>
	bool halt(bool powerPlane, bool uma, bool running, Clock now, Display quiesce, Stop stop) {
		if ((!powerPlane && !notice.get()) || !shutdown.mark(now())) return false;
		if (uma && quiesce()) display.mark(now());
		if (running) {
			gt.mark(now());
			stop();
		}
		finished.mark(now());
		return true;
	}
	int format(char *out, size_t len) const {
		return snprintf(out, len, "gpu_start_us=%llu priority_us=%llu shutdown_start_us=%llu"
		    " priority_to_shutdown_us=%lld display_done_us=%lld gt_begin_us=%lld finished_us=%lld",
		    (unsigned long long)start.get(), (unsigned long long)notice.get(), (unsigned long long)shutdown.get(),
		    shutdown.since(notice), display.since(shutdown), gt.since(shutdown), finished.since(shutdown));
	}
};

} // namespace xelife

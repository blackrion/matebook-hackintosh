// SPDX-License-Identifier: MIT
#include "IntelXeLifecycle.hpp"
#include "IntelXeFBPacing.h"
#include <cassert>
#include <cstring>
#include <string>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <chrono>

using namespace xelife;

static void boot()
{
	// FLMH firmware pipe A. A surface mismatch, scaling or a different
	// format must force the normal layout programming on the first home.
	const GopPlane native{2880, 1920, 11520, 0xfea00000, 2880, 1920, (1919u << 16) | 2879u,
	                      180, 0, 0, 0, 0xfea00000, 0xfea00000, true, true, false};
	assert(native.reusable());
	for (auto field : {&GopPlane::activeWidth, &GopPlane::activeHeight, &GopPlane::size,
	                   &GopPlane::stride, &GopPlane::pitch, &GopPlane::pos, &GopPlane::offset,
	                   &GopPlane::auxDist, &GopPlane::armed, &GopPlane::live}) {
		auto bad = native;
		++(bad.*field);
		assert(!bad.reusable());
	}
	for (auto field : {&GopPlane::enabled, &GopPlane::linearBgra, &GopPlane::scaled}) {
		auto bad = native;
		bad.*field = !(bad.*field);
		assert(!bad.reusable());
	}
	Framebuffer fb;
	assert(!fb.start.mark(0));
	assert(fb.start.mark(1000) && fb.gop.mark(1020));
	assert(fb.mode.mark(3020) && fb.published.mark(3050));
	assert(!fb.sameBootBrightness(false, true, 260, 260, true, 260));
	fb.inherited = true;
	assert(fb.sameBootBrightness(false, true, 260, 260, true, 260));
	assert(!fb.sameBootBrightness(true, true, 260, 260, true, 260));
	assert(!fb.sameBootBrightness(false, false, 260, 260, true, 260));
	assert(!fb.sameBootBrightness(false, true, 260, 260, false, 260));
	assert(!fb.sameBootBrightness(false, true, 260, 260, true, 250));
	assert(!fb.sameBootBrightness(false, true, 260, 256, true, 260));
	assert(!fb.sameBootBrightness(false, true, 0, 0, true, 0));
	assert(fb.firstFlip.mark(11000) && !fb.firstFlip.mark(31000));
	assert(!fb.sameBootBrightness(false, true, 260, 260, true, 260));
	char out[512]{};
	const auto n = fb.format(out, sizeof out);
	assert(n > 0 && size_t(n) == strlen(out));
	assert(strstr(out, "fb_start_us=1000 gop_us=20 panel_us=-1 mode_us=2020 bpc10_us=-1"));
	assert(strstr(out, "published_us=2050 first_flip_us=10000 inherited_gop=1"));
	assert(strstr(out, "finished_us=-1"));
}

struct Rig {
	Framebuffer fb;
	Gpu gpu;
	intelxepace::Wake worker{};
	bool uma = true, powered = true, alreadyBlank = false, backlight = true;
	bool clientStalled = false, dimOk = true, blankOk = true, pending = true;
	uint64_t time = 100;
	std::string actions;

	void display() {
		auto clock = [&] { return ++time; };
		fb.halt(uma, clock, [&] {
			actions += 'D';
			worker.close();
			return !clientStalled;
		}, [&] {
			fb.darken(powered, alreadyBlank, backlight, clock,
			          [&] { actions += 'L'; return dimOk; },
			          [&] { actions += 'B'; return blankOk; });
		}, [&] {
			if (pending) { actions += 'A'; pending = false; }
		});
	}
	bool halt(bool plane) {
		return gpu.halt(plane, uma, powered, [&] { return ++time; },
		    [&] { display(); return true; }, [&] { actions += 'G'; });
	}
};

static void shutdown()
{
	using Power = Framebuffer::PowerPath;
	for (auto msg : {Request::PowerOff, Request::Restart})
	for (bool fbFirst : {false, true})
	for (bool stateZero : {false, true})
	for (bool opened : {false, true}) {
		Rig r;
		assert(r.fb.powerPath(opened) == (opened ? Power::Family : Power::Direct));
		assert(!r.gpu.announce(Request::Other, 1));
		assert(!r.halt(false)); // ordinary sleep
		assert(r.worker.kick(2));
		assert(r.gpu.announce(msg, 10) && !r.gpu.announce(msg, 25));
		assert(r.actions.empty() && !r.worker.closed && r.worker.pending);
		if (fbFirst) r.display();
		assert(r.halt(!stateZero));
		r.display(); // possible later PM sibling, or duplicate notification
		assert(!r.halt(true) && !r.halt(false));
		assert(r.actions == "DLBAG" && !r.pending);
		assert(!r.fb.flags());
		assert(r.fb.powerPath(opened) == Power::Terminal);
		assert(!r.worker.pending && !r.worker.kick(42) && !r.worker.allowDelay());
		assert(r.fb.drained.get() < r.fb.dimmed.get() && r.fb.dimmed.get() < r.fb.blanked.get());
		assert(r.fb.finished.get() < r.gpu.gt.get() && r.gpu.display.get() < r.gpu.gt.get());
		assert(r.gpu.finished.get() > r.gpu.gt.get() && r.gpu.notice.get() == 10);
		char out[384];
		assert(r.gpu.format(out, sizeof out) > 0 && strstr(out, "priority_us=10 "));
	}
	Rig blank;
	blank.alreadyBlank = true;
	assert(blank.halt(true) && blank.actions == "DAG"); // missing priority notification
	assert(blank.fb.flags() == Framebuffer::AlreadyBlank);
	Rig noAux;
	noAux.backlight = false;
	noAux.pending = false;
	assert(noAux.halt(true) && noAux.actions == "DBG");
	assert(noAux.fb.flags() == Framebuffer::NoBacklight);
	Rig lost;
	lost.clientStalled = true;
	lost.dimOk = lost.blankOk = false;
	assert(lost.halt(true) && lost.actions == "DLBAG");
	assert(!lost.fb.drained.get() && !lost.fb.dimmed.get() && !lost.fb.blanked.get());
	assert(lost.fb.flags() == (Framebuffer::DrainTimeout | Framebuffer::DimFailed | Framebuffer::BlankFailed));
	Rig sleeping;
	sleeping.powered = false;
	assert(sleeping.halt(true) && sleeping.actions == "DA"); // no AUX, MMIO or GT reset in D3
	assert(sleeping.fb.flags() == Framebuffer::NoAccess);
	Rig bmg;
	bmg.uma = false;
	bmg.display();
	assert(bmg.gpu.announce(Request::Restart, 42) && bmg.actions.empty());
	assert(bmg.halt(true) && bmg.actions == "G" && !bmg.worker.closed);
	Gpu headless;
	bool stopped = false;
	assert(headless.halt(true, true, true, [] { return 20u; }, [] { return false; }, [&] { stopped = true; }));
	assert(stopped && !headless.display.get());
}

// An FB worker can still be waiting for the last client when the GPU worker
// arrives. Simulate the kernel's terminal mutex without waiting on IOGraphics.
static void concurrentSiblings()
{
	Framebuffer fb;
	Gpu gpu;
	std::mutex gate, signal;
	std::condition_variable changed;
	bool entered = false, joining = false;
	unsigned passes = 0;
	auto clock = [] { return 100ull; };
	auto display = [&] {
		std::lock_guard<std::mutex> held(gate);
		fb.halt(true, clock, [&] {
			std::unique_lock<std::mutex> lk(signal);
			entered = true;
			changed.notify_one();
			assert(changed.wait_for(lk, std::chrono::seconds(2), [&] { return joining; }));
			return true;
		}, [] {}, [&] { ++passes; });
		return true;
	};
	std::thread sibling(display);
	{
		std::unique_lock<std::mutex> lk(signal);
		assert(changed.wait_for(lk, std::chrono::seconds(2), [&] { return entered; }));
	}
	assert(gpu.halt(true, true, true, clock, [&] {
		{
			std::lock_guard<std::mutex> lk(signal);
			joining = true;
			changed.notify_one();
		}
		return display();
	}, [&] { assert(passes == 1 && fb.finished.get()); }));
	sibling.join();
	assert(passes == 1);
}

int main()
{
	boot();
	shutdown();
	concurrentSiblings();
	puts("lifecycle_test OK: GOP, boot brightness, terminal power ordering, concurrent siblings");
}

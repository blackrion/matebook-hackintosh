// SPDX-License-Identifier: MIT
#include "xe_mtl_dispatch.h"
#include "xe_waitlat.h"
#include "xe_tlbinring.h"
#include "xe_direct.h"
#include <cassert>
#include <cstdio>
#include <thread>

static void platformAndRecovery() {
	XePlatformDesc p;
	p.platform = XE_METEORLAKE;
	p.graphicsVerx100 = 1270;
	p.mediaVerx100 = 1300;
	p.gucMajor = 70;
	p.maxGtPerTile = 2;
	p.engineMask = 1;
	assert(xeMtlDispatchPlatform(&p, 0x7d55));
	assert(!xeMtlDispatchPlatform(nullptr, 0x7d55));
	assert(!xeMtlDispatchPlatform(&p, 0x7d67));
	for (unsigned mask = 1; mask < 128; ++mask) {
		auto other = p;
		if (mask & 1) other.isDgfx = true;
		if (mask & 2) other.platform = XE_BATTLEMAGE;
		if (mask & 4) other.graphicsVerx100 = 2001;
		if (mask & 8) other.mediaVerx100 = 1301;
		if (mask & 16) other.gucMajor = 0;
		if (mask & 32) other.maxGtPerTile = 1;
		if (mask & 64) other.engineMask = 0;
		assert(!xeMtlDispatchPlatform(&other, 0x7d55));
	}
	p.platform = XE_BATTLEMAGE;
	p.isDgfx = true;
	p.graphicsVerx100 = 2001;
	assert(!xeMtlDispatchPlatform(&p, 0xe20b));
	for (uint32_t bit = 1; bit <= kXeDispatchJobTimeout; bit <<= 1) {
		int ring = 1, bind = kXeBindBarriers, irq = 1;
		uint32_t faults = 0;
		auto fault = XeDispatchFault(bit);
		xeMtlFallback(false, fault, faults, ring, bind, irq);
		assert(!faults && ring == 1 && bind == 2 && irq == 1);
		xeMtlFallback(true, fault, faults, ring, bind, irq);
		assert(faults == bit);
		assert(irq == (fault == kXeDispatchTlbTimeout || fault == kXeDispatchBindError));
		assert(ring == (fault == kXeDispatchBindError || fault == kXeDispatchFilterFailure));
		assert(bind == ((fault == kXeDispatchMissedIrq || fault == kXeDispatchFilterFailure) ? 2 : 0));
		xeMtlFallback(true, kXeDispatchReset, faults, ring, bind, irq);
		assert(faults == (bit | kXeDispatchReset) && !ring && !bind && !irq);
	}
	assert(!xeIrqFilterWanted(true, true, "1"));
	assert(!xeIrqWakeActive(1, false));
}

static void fenceOrdering() {
	const XeFence deps[] = {xeTlbFence(9), xeTlbFence(11), xeTlbFence(10)};
	uint32_t target = 0, primary = 8, media = 8;
	auto plan = xeTlbInringPlan(deps, 3, 8, &target);
	assert(target == 11 && xeTlbInringPath(1, plan, true, true, true) == kXeTlbPathDirect);
	assert(xeTlbInringPath(1, plan, true, false, true) == kXeTlbPathOld);
	assert(xeTlbInringPath(1, plan, true, true, false) == kXeTlbPathOld);
	uint32_t pre[32] = {}, post[kXeDsPostBytes / 4] = {};
	assert(xeSemWaitGte(pre, 0, 0x800, target) == 5 && pre[1] == 11);
	assert(xeDsPostStub(post, true, true, 0x123456788ull, 0xfeed00000066ull) == 6);
	assert(post[1] == 0x23456788 && post[2] == 1 && post[3] == 0x66 && post[4] == 0xfeed);
	assert(xeMtlAdvanceTlb(&primary, 11, 11));
	assert(!xeMtlAdvanceTlb(&primary, 9, 11));
	assert(!xeMtlAdvanceTlb(&media, 12, 11));
	assert(xeMtlAdvanceTlb(&media, 10, 11));
	assert(xeTlbDoneBoth(primary, media, true) < target);
	uint64_t at[64] = {};
	at[11] = 500;
	auto limit = xeTlbTimeoutNs(4096);
	assert(xeTlbTimedOut(media, 11, at, 499 + limit, limit) == 10);
	assert(xeMtlAdvanceTlb(&media, xeTlbTimedOut(media, 11, at, 500 + limit, limit), 11));
	assert(xeTlbDoneBoth(primary, media, true) == target);
	assert(!xeMtlAdvanceTlb(&media, 10, 11));
	primary = ~1u;
	assert(xeMtlAdvanceTlb(&primary, 1, 1));
	assert(!xeMtlAdvanceTlb(&primary, ~0u, 1));
	auto advance = [&](uint32_t first) {
		for (uint32_t i = first; i <= 100000; i += 2) xeMtlAdvanceTlb(&primary, i, 100000);
	};
	std::thread late(advance, 3);
	advance(2);
	late.join();
	assert(primary == 100000);
}

static void targetedHints() {
	XeMtlEarlyWake table;
	XeWaitHub hub;
	XeWaitNode nodes[9];
	uint32_t seq[9] = {};
	assert(!table.claim(XeWaitTarget::surface()) && !table.claim(XeWaitTarget::tlb()));
	assert(!table.claim(XeWaitTarget::gpuSlot(kSlots, 1, 1)));
	for (uint32_t i = 0; i < 9; ++i) {
		auto &n = nodes[i];
		n.target = XeWaitTarget::gpuSlot(i, 1, 50);
		n.earlyEvent = table.claim(n.target);
		assert(bool(n.earlyEvent) == (i < 8));
		hub.linkLocked(&n);
	}
	auto read = [&](uint32_t slot) { assert(slot < 8); return seq[slot]; };
	auto wake = [&](uint64_t *e) { assert(e == nodes[3].event()); };
	assert(!table.notify(read, wake));
	seq[3] = seq[8] = 50;
	assert(table.notify(read, wake) == 1 && hub.sleepers == 9);
	// Work-loop delivery covers the sleep race and table overflow.
	uint32_t woken = 0;
	hub.wakeIrqLocked([&](uint32_t slot, uint32_t, uint32_t s) { return seq[slot] >= s; },
		[&](XeWaitNode *n) { assert(n == nodes + 3 || n == nodes + 8); ++woken; });
	assert(woken == 2 && hub.sleepers == 7);
	table.release(nodes[3].earlyEvent);
	assert(!table.notify(read, wake));
	auto *reused = table.claim(XeWaitTarget::gpuSlot(3, 2, 51));
	assert(reused == nodes[3].earlyEvent && !table.notify(read, wake));
	table.release(reused);
	hub.wakeAllLocked([&](XeWaitNode *n) { table.release(n->earlyEvent); });
	assert(!hub.sleepers && !table.notify(read, wake));
}

int main() {
	platformAndRecovery();
	fenceOrdering();
	targetedHints();
	for (int mode = 0; mode <= 2; ++mode)
		for (unsigned mask = 0; mask < 16; ++mask) {
			const bool healthy = mask & 1, barrier = mask & 2, deps = mask & 4, older = mask & 8;
			auto path = xeMtlBindPath(mode, healthy, barrier, deps, older);
			if (!older && !deps) assert(path == kXeBindNow);
			else if (healthy && (mode == 1 || (mode == 2 && barrier))) assert(path == kXeBindQueue);
			else assert(path == kXeBindWait);
		}
	puts("MTL dispatch: platform, reset, ordered TLB + user fence, IRQ hints and bind barriers passed");
}

// SPDX-License-Identifier: MIT
// waitchan_test: host golden-vector & concurrent ASAN/UBSan verification of XeWaitHub (xe_waitchan.h).
//   1. Thundering-herd elimination: 1000 surfaceAttach + 1000 unrelated surfaceImport/signalSyncsOut +
//      500 unrelated GPU slot IRQs + 200 TLB invalidations cause ZERO spurious wakeups on a sleeping
//      kWaitDomSlot waiter; only its own GPU slot completion (or matching syncobj signal / reset) wakes it.
//   2. Domain isolation across all 5 domains (Global, Slot, Sync, Tlb, Surf).
//   3. Lost-wakeup race guard: state mutation between predicate evaluation and locking gWaitLock causes
//      shouldSleepLocked() to return false for every domain (GPU seqno, ban, gen wrap, syncTag, TLB, surf, global).
//   4. Reset / ban / client-destroy wakeAllLocked() wakes every active waiter across every domain.
//   5. Multi-threaded real condition_variable concurrency stress test (ASAN + UBSan):
//      8 GPU-slot waiter threads + 2 syncobj-materialization waiter threads + 1 TLB waiter + 1 surface waiter
//      under heavy concurrent unrelated surfaceAttach / unrelated sync / unrelated IRQ noise:
//      verifies 0 lost wakeups, 0 deadlocks, and near-zero spurious wakeups (vs 5-6x global broadcast herd).
// c++ -std=c++17 -Wall -Wextra -Werror -pthread -fsanitize=address,undefined -I.. -o waitchan_test waitchan_test.cpp && ./waitchan_test
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdio.h>
#include <thread>
#include <vector>
#include "xe_waitchan.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
	printf("\n"); } } while (0)

struct FakeGpu {
	static constexpr uint32_t kSlots = 64;
	std::atomic<uint32_t> seqno[kSlots] {};
	std::atomic<uint32_t> startSeqno[kSlots] {};
	std::atomic<uint32_t> gen[kSlots] {};
	std::atomic<uint32_t> banGen[kSlots] {};
	std::atomic<uint32_t> banSeq[kSlots] {};
	std::atomic<uint32_t> tlbDone {0};
	std::atomic<bool> wedged {false};

	FakeGpu() {
		for (uint32_t i = 0; i < kSlots; i++) gen[i].store(1, std::memory_order_relaxed);
	}
	bool slotReady(uint32_t slot, uint32_t g, uint32_t s) const {
		if (wedged.load(std::memory_order_acquire) || slot >= kSlots) return true;
		if (gen[slot].load(std::memory_order_acquire) != g) return true;
		if (banGen[slot].load(std::memory_order_acquire) == g &&
		    (int32_t)(banSeq[slot].load(std::memory_order_acquire) - s) >= 0) return true;
		return (int32_t)(seqno[slot].load(std::memory_order_acquire) - s) >= 0;
	}
	bool slotStarted(uint32_t slot, uint32_t g, uint32_t s) const {
		if (wedged.load(std::memory_order_acquire) || slot >= kSlots) return true;
		if (gen[slot].load(std::memory_order_acquire) != g) return true;
		return (int32_t)(startSeqno[slot].load(std::memory_order_acquire) - s) >= 0;
	}
	bool tlbReady(uint32_t s) const {
		return (int32_t)(tlbDone.load(std::memory_order_acquire) - s) >= 0;
	}
};

static void deterministicTests() {
	FakeGpu gpu;
	XeWaitHub hub;
	auto slotReady = [&](uint32_t sl, uint32_t g, uint32_t s) { return gpu.slotReady(sl, g, s); };
	auto tlbReady = [&](uint32_t s) { return gpu.tlbReady(s); };

	// 1. Reproduces the exact 6.68M surfaceAttach + 6.23M surfaceImport + 1.55M unrelated IRQ herd:
	//    a waiter on slot 7 / syncTag 0x1000 must receive 0 spurious wakeups until slot 7 completes.
	{
		const uintptr_t myTag = 0x100000u;
		XeWaitSnap snap = hub.captureBase();
		snap.syncGen = hub.loadSyncGen(myTag);
		XeWaitNode n;
		n.target = XeWaitTarget::gpuSlot(7, 1, 42, myTag);
		CHECK(hub.shouldSleepLocked(n.target, snap, slotReady, tlbReady), "slot 7 seq 42 not done -> should sleep");
		hub.linkLocked(&n);
		uint32_t woken = 0;
		auto wake = [&](XeWaitNode *p) { if (p == &n) woken++; };

		for (int i = 0; i < 1000; i++) CHECK(hub.wakeSurfaceLocked(wake) == 0, "surfaceAttach must not wake slot waiter");
		for (int i = 0; i < 1000; i++) {
			const uintptr_t other = 0x200000u + (uintptr_t)i * 64u;
			CHECK(hub.wakeSyncLocked(&other, 1, wake) == 0, "unrelated surfaceImport/signal must not wake slot waiter");
		}
		for (int i = 0; i < 200; i++) {
			gpu.tlbDone.store((uint32_t)(i + 1), std::memory_order_release);
			CHECK(hub.wakeTlbLocked(tlbReady, wake) == 0, "TLB done must not wake slot waiter");
		}
		for (int i = 0; i < 500; i++) {
			// Other queues complete, and slot 7 makes partial progress (< 42)
			gpu.seqno[(uint32_t)(i % 6)].store((uint32_t)(i + 1), std::memory_order_release);
			if (i < 41) gpu.seqno[7].store((uint32_t)i, std::memory_order_release);
			CHECK(hub.wakeIrqLocked(slotReady, wake) == 0, "unrelated IRQ or seq < 42 must not wake slot 7");
		}
		CHECK(woken == 0 && n.linked && hub.sleepers == 1, "zero spurious wakes after 2700 unrelated events");

		// Now slot 7 reaches seqno 42 -> exact precision wake!
		gpu.seqno[7].store(42, std::memory_order_release);
		CHECK(hub.wakeIrqLocked(slotReady, wake) == 1 && woken == 1 && !n.linked && n.woken && hub.sleepers == 0,
			"slot 7 seq 42 wakes exactly once and unlinks");
		// Repeating IRQ does not double-wake
		CHECK(hub.wakeIrqLocked(slotReady, wake) == 0 && woken == 1, "no double wake after unlink");
	}

	// 2. Domain isolation across all 5 domains + matching syncTag wake on kWaitDomSlot
	{
		const uintptr_t tagA = 0x300000u, tagB = 0x400000u, tagOther = 0x500000u;
		XeWaitNode nSlot, nSync, nTlb, nSurf, nGlob;
		nSlot.target = XeWaitTarget::gpuSlot(10, 1, 5, tagA);
		nSync.target = XeWaitTarget::sync(tagB);
		nTlb.target = XeWaitTarget::tlb(500);
		nSurf.target = XeWaitTarget::surface();
		nGlob.target = XeWaitTarget::global();
		hub.linkLocked(&nSlot);
		hub.linkLocked(&nSync);
		hub.linkLocked(&nTlb);
		hub.linkLocked(&nSurf);
		hub.linkLocked(&nGlob);
		CHECK(hub.sleepers == 5, "5 sleepers linked");

		// surfaceAttach wakes ONLY nSurf (not even nGlob!)
		uint32_t cnt = 0;
		XeWaitNode *last = nullptr;
		auto wake = [&](XeWaitNode *p) { cnt++; last = p; };
		CHECK(hub.wakeSurfaceLocked(wake) == 1 && cnt == 1 && last == &nSurf && !nSurf.linked && hub.sleepers == 4,
			"wakeSurface wakes ONLY kWaitDomSurf");

		// Unrelated sync wakes ONLY nGlob (not nSlot, not nSync, not nTlb)
		cnt = 0; last = nullptr;
		CHECK(hub.wakeSyncLocked(&tagOther, 1, wake) == 1 && cnt == 1 && last == &nGlob && !nGlob.linked && hub.sleepers == 3,
			"unrelated sync wakes only global, never slot/sync/tlb");

		// Matching sync tagA wakes nSlot (CPU SYNCOBJ_SIGNAL overriding GPU fence)
		cnt = 0; last = nullptr;
		CHECK(hub.wakeSyncLocked(&tagA, 1, wake) == 1 && cnt == 1 && last == &nSlot && !nSlot.linked && hub.sleepers == 2,
			"matching syncTag wakes kWaitDomSlot waiter");

		// Matching sync tagB wakes nSync
		cnt = 0; last = nullptr;
		CHECK(hub.wakeSyncLocked(&tagB, 1, wake) == 1 && cnt == 1 && last == &nSync && !nSync.linked && hub.sleepers == 1,
			"matching syncTag wakes kWaitDomSync waiter");

		// TLB below 500 does not wake nTlb; TLB == 500 wakes nTlb
		gpu.tlbDone.store(499, std::memory_order_release);
		CHECK(hub.wakeTlbLocked(tlbReady, wake) == 0 && nTlb.linked, "TLB 499 < 500 stays asleep");
		gpu.tlbDone.store(500, std::memory_order_release);
		cnt = 0; last = nullptr;
		CHECK(hub.wakeTlbLocked(tlbReady, wake) == 1 && last == &nTlb && hub.sleepers == 0, "TLB 500 wakes nTlb");
	}

	// 3. Lost-wakeup prevention (state races between capture and locking)
	{
		const uintptr_t tag = 0x600000u;
		auto noop = [](XeWaitNode *) {};

		// (a) GPU seqno races before sleep
		XeWaitSnap s1 = hub.captureBase();
		s1.syncGen = hub.loadSyncGen(tag);
		XeWaitTarget t1 = XeWaitTarget::gpuSlot(11, 1, 9, tag);
		CHECK(hub.shouldSleepLocked(t1, s1, slotReady, tlbReady), "initially sleeps");
		gpu.seqno[11].store(9, std::memory_order_release);
		CHECK(!hub.shouldSleepLocked(t1, s1, slotReady, tlbReady), "raced GPU seqno prevents sleep");

		// (b) Queue ban races before sleep
		XeWaitSnap s2 = hub.captureBase();
		XeWaitTarget t2 = XeWaitTarget::gpuSlot(12, 1, 99);
		gpu.banSeq[12].store(99, std::memory_order_release);
		gpu.banGen[12].store(1, std::memory_order_release);
		CHECK(!hub.shouldSleepLocked(t2, s2, slotReady, tlbReady), "raced queue ban prevents sleep");

		// (c) Queue teardown (gen bump) races before sleep
		XeWaitSnap s3 = hub.captureBase();
		XeWaitTarget t3 = XeWaitTarget::gpuSlot(13, 1, 99);
		gpu.gen[13].store(2, std::memory_order_release);
		CHECK(!hub.shouldSleepLocked(t3, s3, slotReady, tlbReady), "raced queue teardown prevents sleep");

		// (d) Matching syncobj CPU signal races before sleep
		XeWaitSnap s4 = hub.captureBase();
		s4.syncGen = hub.loadSyncGen(tag);
		XeWaitTarget t4 = XeWaitTarget::sync(tag);
		hub.wakeSyncLocked(&tag, 1, noop);
		CHECK(!hub.shouldSleepLocked(t4, s4, slotReady, tlbReady), "raced sync signal prevents sleep");

		// (e) Unrelated surfaceAttach does NOT falsely cancel a slot sleep
		XeWaitSnap s5 = hub.captureBase();
		s5.syncGen = hub.loadSyncGen(tag);
		XeWaitTarget t5 = XeWaitTarget::gpuSlot(14, 1, 10, tag);
		hub.wakeSurfaceLocked(noop);
		CHECK(hub.shouldSleepLocked(t5, s5, slotReady, tlbReady), "unrelated surfaceAttach does not bounce slot waiter");

		// (f) wakeAll (reset/destroy) prevents sleep for every domain
		XeWaitSnap s6 = hub.captureBase();
		s6.syncGen = hub.loadSyncGen(tag);
		hub.wakeAllLocked(noop);
		CHECK(!hub.shouldSleepLocked(t5, s6, slotReady, tlbReady), "raced wakeAll prevents slot sleep");
		CHECK(!hub.shouldSleepLocked(XeWaitTarget::surface(), s6, slotReady, tlbReady), "raced wakeAll prevents surf sleep");
		CHECK(!hub.shouldSleepLocked(XeWaitTarget::tlb(999), s6, slotReady, tlbReady), "raced wakeAll prevents tlb sleep");
	}

	// 4. Reset / ban wakeAll wakes EVERY active waiter across all domains
	{
		XeWaitNode nodes[5];
		nodes[0].target = XeWaitTarget::gpuSlot(20, 1, 999, 0x700000u);
		nodes[1].target = XeWaitTarget::sync(0x700040u);
		nodes[2].target = XeWaitTarget::tlb(9999);
		nodes[3].target = XeWaitTarget::surface();
		nodes[4].target = XeWaitTarget::global();
		for (auto &n : nodes) hub.linkLocked(&n);
		uint32_t woken = 0;
		CHECK(hub.wakeAllLocked([&](XeWaitNode *) { woken++; }) == 5 && woken == 5 && hub.sleepers == 0,
			"wakeAll wakes all 5 domains (%u)", woken);
		for (auto &n : nodes) CHECK(!n.linked && n.woken, "every node unlinked & marked woken");
	}

	// 4b. kWaitDomImmediate: fence signaled between sig check and target scan must never sleep
	{
		XeWaitSnap s = hub.captureBase();
		XeWaitTarget t = XeWaitTarget::immediate();
		CHECK(!hub.shouldSleepLocked(t, s, slotReady, tlbReady), "kWaitDomImmediate never sleeps");
		CHECK(hub.eventRaced(t, s), "kWaitDomImmediate always reports eventRaced=true");
	}

	// 4c. eventRaced() domain accuracy (prevents false missedBy[kWaitSync] on sync/tlb/surf/global races)
	{
		auto noop = [](XeWaitNode *) {};
		const uintptr_t tagA = 0x710000u, tagB = 0x720000u;

		// kWaitDomSync: matching wakeSyncLocked -> true; unrelated sync / surface / irq -> false
		XeWaitSnap sSync = hub.captureBase();
		sSync.syncGen = hub.loadSyncGen(tagA);
		XeWaitTarget tSync = XeWaitTarget::sync(tagA);
		CHECK(!hub.eventRaced(tSync, sSync), "sync initially not raced");
		hub.wakeSurfaceLocked(noop);
		hub.wakeSyncLocked(&tagB, 1, noop);
		hub.wakeIrqLocked(slotReady, noop);
		CHECK(!hub.eventRaced(tSync, sSync), "unrelated surf/sync/irq does not mark kWaitDomSync raced");
		hub.wakeSyncLocked(&tagA, 1, noop);
		CHECK(hub.eventRaced(tSync, sSync), "matching wakeSyncLocked marks kWaitDomSync raced");

		// kWaitDomTlb: wakeTlbLocked -> true; surface -> false; matching syncTag -> true
		XeWaitSnap sTlb = hub.captureBase();
		sTlb.syncGen = hub.loadSyncGen(tagA);
		XeWaitTarget tTlb = XeWaitTarget::tlb(800, tagA);
		CHECK(!hub.eventRaced(tTlb, sTlb), "tlb initially not raced");
		hub.wakeSurfaceLocked(noop);
		CHECK(!hub.eventRaced(tTlb, sTlb), "surface does not mark kWaitDomTlb raced");
		hub.wakeTlbLocked(tlbReady, noop);
		CHECK(hub.eventRaced(tTlb, sTlb), "wakeTlbLocked marks kWaitDomTlb raced");

		XeWaitSnap sTlb2 = hub.captureBase();
		sTlb2.syncGen = hub.loadSyncGen(tagA);
		hub.wakeSyncLocked(&tagA, 1, noop);
		CHECK(hub.eventRaced(tTlb, sTlb2), "matching syncTag marks kWaitDomTlb raced");

		// kWaitDomSlot: matching syncTag marks raced even without irqGen change
		XeWaitSnap sSlot = hub.captureBase();
		sSlot.syncGen = hub.loadSyncGen(tagA);
		XeWaitTarget tSlot = XeWaitTarget::gpuSlot(15, 1, 50, tagA, 0);
		hub.wakeSurfaceLocked(noop);
		CHECK(!hub.eventRaced(tSlot, sSlot), "surface does not mark kWaitDomSlot raced");
		hub.wakeSyncLocked(&tagA, 1, noop);
		CHECK(hub.eventRaced(tSlot, sSlot), "matching syncTag marks kWaitDomSlot raced");

		// kWaitDomSurf: wakeSurfaceLocked marks raced
		XeWaitSnap sSurf = hub.captureBase();
		XeWaitTarget tSurf = XeWaitTarget::surface();
		CHECK(!hub.eventRaced(tSurf, sSurf), "surf initially not raced");
		hub.wakeSurfaceLocked(noop);
		CHECK(hub.eventRaced(tSurf, sSurf), "wakeSurfaceLocked marks kWaitDomSurf raced");

		// kWaitDomGlobal: wakeSyncLocked marks raced; wakeSurfaceLocked does not
		XeWaitSnap sGlob = hub.captureBase();
		XeWaitTarget tGlob = XeWaitTarget::global();
		hub.wakeSurfaceLocked(noop);
		CHECK(!hub.eventRaced(tGlob, sGlob), "surface does not mark kWaitDomGlobal raced");
		hub.wakeSyncLocked(&tagB, 1, noop);
		CHECK(hub.eventRaced(tGlob, sGlob), "wakeSyncLocked marks kWaitDomGlobal raced");
	}

	// 4d. wakeIrqLocked(engineClassMask, ...) Pass 2 posted-write rescue & strict engine-class isolation
	{
		auto slotStarted = [&](uint32_t sl, uint32_t g, uint32_t s) { return gpu.slotStarted(sl, g, s); };
		// Slot 21 (RCS=0): started seqno 10, done seqno 9 (posted MI_STORE_DATA_IMM still in flight behind MSI)
		// Slot 22 (RCS=0): queued seqno 11 (NOT started: startSeqno=10 < 11)
		// Slot 23 (BCS=3): started seqno 5, done seqno 4
		gpu.startSeqno[21].store(10, std::memory_order_release);
		gpu.seqno[21].store(9, std::memory_order_release);
		gpu.startSeqno[22].store(10, std::memory_order_release);
		gpu.seqno[22].store(9, std::memory_order_release);
		gpu.startSeqno[23].store(5, std::memory_order_release);
		gpu.seqno[23].store(4, std::memory_order_release);

		XeWaitNode nRcsStarted, nRcsQueued, nBcsStarted;
		nRcsStarted.target = XeWaitTarget::gpuSlot(21, 1, 10, 0, 0 /*RCS*/);
		nRcsQueued.target  = XeWaitTarget::gpuSlot(22, 1, 11, 0, 0 /*RCS*/);
		nBcsStarted.target = XeWaitTarget::gpuSlot(23, 1, 5,  0, 3 /*BCS*/);
		hub.linkLocked(&nRcsStarted);
		hub.linkLocked(&nRcsQueued);
		hub.linkLocked(&nBcsStarted);

		// RCS (cls=0) IRQ fires while slot 21's posted seqno store is still 1 us behind MSI:
		// wakes ONLY nRcsStarted; nRcsQueued (not started) and nBcsStarted (different engine class) stay asleep!
		uint32_t cnt = 0;
		XeWaitNode *last = nullptr;
		auto wake = [&](XeWaitNode *p) { cnt++; last = p; };
		CHECK(hub.wakeIrqLocked(1u << 0, slotReady, slotStarted, wake) == 1 && cnt == 1 && last == &nRcsStarted,
			"RCS pass-2 rescue wakes started RCS sleeper only");
		CHECK(!nRcsStarted.linked && nRcsQueued.linked && nBcsStarted.linked && hub.sleepers == 2,
			"unstarted RCS and started BCS sleepers stay asleep");

		// Slot 24 is visible. That says nothing about the posted write for slot 21.
		gpu.startSeqno[24].store(7, std::memory_order_release);
		gpu.seqno[24].store(7, std::memory_order_release);
		XeWaitNode nRcsReady;
		nRcsReady.target = XeWaitTarget::gpuSlot(24, 1, 7, 0, 0 /*RCS*/);
		hub.linkLocked(&nRcsStarted);
		hub.linkLocked(&nRcsReady);
		cnt = 0; last = nullptr;
		CHECK(hub.wakeIrqLocked(1u, slotReady, slotStarted, wake, 1000) == 2 && cnt == 2 &&
			nRcsReady.woken && nRcsStarted.woken, "visible slot cannot suppress another slot's rescue");
		CHECK(nRcsQueued.linked && nBcsStarted.linked && hub.sleepers == 2, "queued and unrelated slots stay asleep");
		CHECK(hub.recheckDeadlineLocked(nRcsStarted.target, 1000, slotStarted) == 26000,
			"still waiting for slot 21 after slot 24 completed");
		CHECK(!hub.recheckDeadlineLocked(nRcsQueued.target, 1000, slotStarted) &&
		      !hub.recheckDeadlineLocked(nBcsStarted.target, 1000, slotStarted), "recheck is selective");
		hub.linkLocked(&nRcsStarted);

		// identTimeouts (~0u): wakes all started sleepers across all classes (nRcsStarted + nBcsStarted),
		// still leaves unstarted nRcsQueued asleep!
		cnt = 0;
		CHECK(hub.wakeIrqLocked(~0u, slotReady, slotStarted, wake) == 2 && cnt == 2,
			"identTimeouts (~0u) wakes started sleepers across all classes");
		CHECK(!nRcsStarted.linked && !nBcsStarted.linked && nRcsQueued.linked && hub.sleepers == 1,
			"unstarted sleeper still stays asleep on identTimeouts");
		hub.unlinkLocked(&nRcsQueued);
	}

	// The only MSI races either before link or after link. Force the waiter to see the
	// old value twice. Only the scheduled recheck can observe the final write.
	for (bool beforeLink : {false, true}) {
		XeWaitHub h;
		XeWaitNode n;
		n.target = XeWaitTarget::gpuSlot(25, 1, 8, 0, 3);
		gpu.startSeqno[25] = 8;
		gpu.seqno[25] = 7;
		auto started = [&](uint32_t sl, uint32_t g, uint32_t s) { return gpu.slotStarted(sl, g, s); };
		auto snap = h.captureBase();
		CHECK(!slotReady(25, 1, 8), "predicate initially false");
		if (!beforeLink) h.linkLocked(&n);
		h.wakeIrqLocked(8, slotReady, started, [](XeWaitNode *) {}, 1000);
		CHECK(n.woken == !beforeLink, "IRQ delivered only to linked waiter");
		CHECK(!h.shouldSleepLocked(n.target, snap, slotReady, tlbReady), "MSI invalidated snapshot before link");
		uint64_t now = 1000;
		for (int step = 0; step < 2; ++step) {
			snap = h.captureBase();
			CHECK(h.shouldSleepLocked(n.target, snap, slotReady, tlbReady), "posted write still pending");
			const auto check = h.recheckDeadlineLocked(n.target, now, started);
			CHECK(check > now && check < 100000, "short recheck survives fresh predicate snapshot");
			h.linkLocked(&n);
			if (step == 1) gpu.seqno[25] = 8; // no wake
			now = check;
			h.unlinkLocked(&n);
		}
		CHECK(!h.shouldSleepLocked(n.target, h.captureBase(), slotReady, tlbReady), "final store observed without MSI");
		CHECK(!h.recheckDeadlineLocked(n.target, 2001000, started), "recheck window bounded");
	}
	{
		XeWaitNode surf;
		surf.target = XeWaitTarget::surface();
		const auto snap = hub.captureBase();
		hub.linkLocked(&surf);
		gpu.tlbDone = 801;
		CHECK(hub.wakeTlbLocked(tlbReady, [](XeWaitNode *) {}) == 1 && surf.woken, "TLB wakes dependent surface");
		CHECK(!hub.shouldSleepLocked(surf.target, snap, slotReady, tlbReady), "pre-link TLB cancels surface sleep");
		CHECK(hub.eventRaced(surf.target, snap), "TLB at surface timeout counts as raced");
	}
	{
		XeSyncHandleWait *head = nullptr;
		const uint32_t handles[] = {5, 9};
		XeSyncHandleWait other(head, handles, 1);
		{
			XeSyncHandleWait old(head, handles, 2);
			XeWaitNode n;
			n.target = XeWaitTarget::sync(0x1234);
			auto snap = hub.captureBase();
			snap.syncGen = hub.loadSyncGen(n.target.syncTag);
			hub.linkLocked(&n);
			XeSyncHandleWait::invalidate(head, 9);
			hub.wakeAllLocked([](XeWaitNode *) {});
			XeSyncHandleWait reused(head, handles + 1, 1);
			CHECK(n.woken && old.retired && !reused.retired && !other.retired, "destroy invalidates only old bindings");
			CHECK(!hub.shouldSleepLocked(n.target, snap, slotReady, tlbReady), "destroy before link cancels submit sleep");
		}
		CHECK(head == &other, "wait registration removed on return");
	}

	// 4e. xeWaitFallbackSliceNs: BMG keeps 2 ms (zero-regression); MTL uses 50 ms first slice, 100 ms subsequent
	{
		CHECK(xeWaitFallbackSliceNs(0, true) == 2000000ull, "BMG iter 0 slice stays 2 ms");
		CHECK(xeWaitFallbackSliceNs(5, true) == 2000000ull, "BMG iter >0 slice stays 2 ms");
		CHECK(xeWaitFallbackSliceNs(0, false) == 50000000ull, "MTL iter 0 slice is 50 ms");
		CHECK(xeWaitFallbackSliceNs(1, false) == 100000000ull, "MTL iter 1 slice is 100 ms");
		CHECK(xeWaitFallbackSliceNs(9, false) == 100000000ull, "MTL iter >1 slice is 100 ms");
	}
}

// 5. Real multi-threaded stress test (emulates IOLockSleepDeadline / IOLockWakeup(oneThread=true) per &node)
struct NodeCv {
	XeWaitNode node;
	std::condition_variable cv;
};

static void concurrentStressTest() {
	FakeGpu gpu;
	XeWaitHub hub;
	std::mutex waitLock;
	auto slotReady = [&](uint32_t sl, uint32_t g, uint32_t s) { return gpu.slotReady(sl, g, s); };
	auto tlbReady = [&](uint32_t s) { return gpu.tlbReady(s); };
	auto wakeCv = [](XeWaitNode *n) {
		static_cast<NodeCv *>(reinterpret_cast<NodeCv *>(n))->cv.notify_one();
	};
	static_assert(offsetof(NodeCv, node) == 0, "NodeCv::node must be at offset 0");

	constexpr uint32_t kWorkers = 8;
	constexpr uint32_t kIters = 150;
	std::atomic<bool> stopNoise {false};
	std::atomic<uint64_t> totalSleeps {0}, spuriousWakes {0}, totalWaits {0};

	// Noise thread: hammers wakeSurfaceLocked + unrelated syncobj signals + unrelated GPU IRQs (slots 32..63)
	std::thread noise([&] {
		uint32_t step = 0;
		while (!stopNoise.load(std::memory_order_relaxed)) {
			step++;
			const uintptr_t noisyTag = 0x900000u + (uintptr_t)((step & 31u) * 64u);
			gpu.seqno[32u + (step & 31u)].fetch_add(1u, std::memory_order_release);
			{
				std::lock_guard<std::mutex> lk(waitLock);
				hub.wakeSurfaceLocked(wakeCv);
				hub.wakeSyncLocked(&noisyTag, 1, wakeCv);
				hub.wakeIrqLocked(slotReady, wakeCv);
			}
			if ((step & 7u) == 0) std::this_thread::yield();
		}
	});

	// Producer thread: advances slots 0..7 one by one and wakes via wakeIrqLocked
	std::thread producer([&] {
		for (uint32_t it = 1; it <= kIters; it++) {
			for (uint32_t w = 0; w < kWorkers; w++) {
				gpu.seqno[w].store(it, std::memory_order_release);
				std::lock_guard<std::mutex> lk(waitLock);
				hub.wakeIrqLocked(slotReady, wakeCv);
			}
			std::this_thread::sleep_for(std::chrono::microseconds(50));
		}
	});

	// 8 waiter threads: each waits on its own slot w (0..7) and unique syncTag
	std::vector<std::thread> waiters;
	for (uint32_t w = 0; w < kWorkers; w++) {
		waiters.emplace_back([&, w] {
			const uintptr_t myTag = 0x100000u + (uintptr_t)w * 64u;
			for (uint32_t it = 1; it <= kIters; it++) {
				totalWaits.fetch_add(1, std::memory_order_relaxed);
				for (;;) {
					XeWaitSnap snap = hub.captureBase();
					snap.syncGen = hub.loadSyncGen(myTag);
					if (gpu.slotReady(w, 1, it)) break;
					XeWaitTarget target = XeWaitTarget::gpuSlot(w, 1, it, myTag);
					std::unique_lock<std::mutex> lk(waitLock);
					if (hub.shouldSleepLocked(target, snap, slotReady, tlbReady)) {
						NodeCv ncv;
						ncv.node.target = target;
						hub.linkLocked(&ncv.node);
						totalSleeps.fetch_add(1, std::memory_order_relaxed);
						const bool woken = ncv.cv.wait_for(lk, std::chrono::milliseconds(500),
							[&] { return ncv.node.woken; });
						hub.unlinkLocked(&ncv.node);
						if (!woken) {
							// Timeout indicates a lost wakeup!
							CHECK(false, "worker %u iter %u LOST WAKEUP (timed out)", w, it);
							break;
						}
						if (!gpu.slotReady(w, 1, it)) spuriousWakes.fetch_add(1, std::memory_order_relaxed);
					}
				}
			}
		});
	}

	producer.join();
	for (auto &th : waiters) th.join();
	stopNoise.store(true, std::memory_order_relaxed);
	noise.join();

	CHECK(hub.sleepers == 0, "all sleepers cleanly unlinked after stress test");
	CHECK(spuriousWakes.load() == 0, "0 spurious wakeups under heavy cross-domain noise (got %llu across %llu sleeps / %llu waits)",
		(unsigned long long)spuriousWakes.load(), (unsigned long long)totalSleeps.load(),
		(unsigned long long)totalWaits.load());
	printf("  concurrent stress: %llu waits, %llu sleeps, %llu spurious wakes\n",
		(unsigned long long)totalWaits.load(), (unsigned long long)totalSleeps.load(),
		(unsigned long long)spuriousWakes.load());

	// 6. Concurrent reset (wakeAllLocked) + CPU sync signal (wakeSyncLocked) + TLB (wakeTlbLocked) + surface (wakeSurfaceLocked)
	{
		std::atomic<bool> resetDone {false};
		std::atomic<uint32_t> syncReady {0};
		const uintptr_t syncTag = 0x800000u;
		std::atomic<uint32_t> wokeAllCount {0};

		// 3 waiters parked on long-running fences woken by simulated GT reset (wakeAllLocked)
		std::vector<std::thread> resetWaiters;
		for (uint32_t i = 0; i < 3; i++) {
			resetWaiters.emplace_back([&, i] {
				for (;;) {
					XeWaitSnap snap = hub.captureBase();
					if (resetDone.load(std::memory_order_acquire)) break;
					XeWaitTarget t = (i == 0) ? XeWaitTarget::gpuSlot(50, 1, 999999)
					               : (i == 1) ? XeWaitTarget::tlb(999999)
					                          : XeWaitTarget::surface();
					std::unique_lock<std::mutex> lk(waitLock);
					if (hub.shouldSleepLocked(t, snap, slotReady, tlbReady)) {
						NodeCv ncv;
						ncv.node.target = t;
						hub.linkLocked(&ncv.node);
						const bool ok = ncv.cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return ncv.node.woken; });
						hub.unlinkLocked(&ncv.node);
						CHECK(ok, "reset waiter %u woken by wakeAllLocked (no timeout)", i);
					}
				}
				wokeAllCount.fetch_add(1, std::memory_order_relaxed);
			});
		}
		// 1 sync-materialization waiter woken by matching wakeSyncLocked
		std::thread syncWaiter([&] {
			for (;;) {
				XeWaitSnap snap = hub.captureBase();
				snap.syncGen = hub.loadSyncGen(syncTag);
				if (syncReady.load(std::memory_order_acquire)) break;
				XeWaitTarget t = XeWaitTarget::sync(syncTag);
				std::unique_lock<std::mutex> lk(waitLock);
				if (hub.shouldSleepLocked(t, snap, slotReady, tlbReady)) {
					NodeCv ncv;
					ncv.node.target = t;
					hub.linkLocked(&ncv.node);
					const bool ok = ncv.cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return ncv.node.woken; });
					hub.unlinkLocked(&ncv.node);
					CHECK(ok, "sync materialization waiter woken by wakeSyncLocked");
				}
			}
		});

		std::this_thread::sleep_for(std::chrono::milliseconds(10));
		syncReady.store(1, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lk(waitLock);
			hub.wakeSyncLocked(&syncTag, 1, wakeCv);
		}
		syncWaiter.join();

		resetDone.store(true, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lk(waitLock);
			hub.wakeAllLocked(wakeCv);
		}
		for (auto &th : resetWaiters) th.join();
		CHECK(wokeAllCount.load() == 3 && hub.sleepers == 0, "all 3 reset waiters woken and unlinked");
	}

	// 7. Concurrent delayed-seqno visibility test (simulates MTL posted MI_STORE_DATA_IMM landing AFTER MSI):
	//    GPU raises RCS MI_USER_INTERRUPT while seqno is still old, then seqno lands 30 us later.
	//    Pass-2 rescue must wake the started RCS waiter immediately without hitting the 500 ms fallback timeout.
	{
		auto slotStarted = [&](uint32_t sl, uint32_t g, uint32_t s) { return gpu.slotStarted(sl, g, s); };
		constexpr uint32_t kSlot = 29;
		constexpr uint32_t kRounds = 40;
		gpu.seqno[kSlot].store(0, std::memory_order_release);
		gpu.startSeqno[kSlot].store(0, std::memory_order_release);

		std::atomic<uint32_t> timeouts {0};
		std::atomic<uint32_t> rescuedWakes {0};
		std::atomic<uint32_t> recheckRound {0};
		std::atomic<uint32_t> shortRechecks {0};
		std::atomic<uint32_t> waiterRound {0};
		std::atomic<uint64_t> roundIrqNs {0};
		std::thread delayedProd([&] {
			for (uint32_t r = 1; r <= kRounds; r++) {
				// Wait deterministically until waiter is parked on round r
				for (;;) {
					{
						std::lock_guard<std::mutex> lk(waitLock);
						if (waiterRound.load(std::memory_order_acquire) == r && hub.sleepers == 1) break;
					}
					std::this_thread::yield();
				}
				gpu.startSeqno[kSlot].store(r, std::memory_order_release);
				// MSI arrives BEFORE posted MI_STORE_DATA_IMM lands in DRAM
				const uint64_t irqNs = 10000000ull * r;
				uint32_t w = 0;
				{
					std::lock_guard<std::mutex> lk(waitLock);
					roundIrqNs.store(irqNs, std::memory_order_release);
					w = hub.wakeIrqLocked(1u << 0 /*RCS*/, slotReady, slotStarted, wakeCv, irqNs);
				}
				rescuedWakes.fetch_add(w, std::memory_order_relaxed);
				// Hold the posted seqno store until the waiter actually enters the short-recheck
				// path, then land it with no second MSI.
				while (recheckRound.load(std::memory_order_acquire) < r) {
					std::this_thread::yield();
				}
				// Posted seqno store lands after MSI — no second MSI is emitted!
				gpu.seqno[kSlot].store(r, std::memory_order_release);
			}
		});

		for (uint32_t r = 1; r <= kRounds; r++) {
			waiterRound.store(r, std::memory_order_release);
			uint64_t simNow = 0;
			for (;;) {
				XeWaitSnap snap = hub.captureBase();
				if (gpu.slotReady(kSlot, 1, r)) break;
				XeWaitTarget t = XeWaitTarget::gpuSlot(kSlot, 1, r, 0, 0 /*RCS*/);
				std::unique_lock<std::mutex> lk(waitLock);
				if (hub.shouldSleepLocked(t, snap, slotReady, tlbReady)) {
					NodeCv ncv;
					ncv.node.target = t;
					hub.linkLocked(&ncv.node);
					const uint64_t irqNs = roundIrqNs.load(std::memory_order_acquire);
					if (irqNs && simNow < irqNs) simNow = irqNs;
					const auto check = simNow ? hub.recheckDeadlineLocked(t, simNow, slotStarted) : 0ull;
					if (check) {
						recheckRound.store(r, std::memory_order_release);
						shortRechecks.fetch_add(1, std::memory_order_relaxed);
					}
					// Scale real wait_for slice (0.5..32 ms across the 7 backoff steps) so a 10+ ms
					// CI VM hypervisor stall never expires the 2 ms virtual recheck window early.
					const auto delay = check
						? std::chrono::nanoseconds(std::max<uint64_t>(500000ull, (check - simNow) * 20ull))
						: std::chrono::milliseconds(500);
					const bool ok = ncv.cv.wait_for(lk, delay, [&] { return ncv.node.woken; });
					hub.unlinkLocked(&ncv.node);
					if (check) simNow = check;
					if (!ok && !check) {
						timeouts.fetch_add(1, std::memory_order_relaxed);
						break;
					}
				}
			}
		}
		delayedProd.join();
		CHECK(timeouts.load() == 0 && rescuedWakes.load() == kRounds && shortRechecks.load() >= kRounds && hub.sleepers == 0,
			"delayed MI_STORE_DATA_IMM rescued by Pass-2 engine-class wake: timeouts=%u rescued=%u/%u rechecks=%u",
			timeouts.load(), rescuedWakes.load(), kRounds, shortRechecks.load());
	}
}

int main() {
	deterministicTests();
	concurrentStressTest();
	printf("waitchan_test: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}

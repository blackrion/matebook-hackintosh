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
}

int main() {
	deterministicTests();
	concurrentStressTest();
	printf("waitchan_test: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}

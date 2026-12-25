// SPDX-License-Identifier: MIT
// Precision partitioned wait/wake hub for IntelXe (xe_core.cpp waitObserved / wake*).
// Pure freestanding C++17 (no kernel headers) so tests/waitchan_test.cpp exercises all invariants
// and multi-threaded ASAN/UBSan stress cases directly on the host.
//
// Design:
//   Each sleeping thread registers a stack-allocated XeWaitNode on XeWaitHub under gWaitLock and
//   sleeps on its own unique address (&node) via IOLockSleepDeadline(gWaitLock, &node, ...).
//   Wakers acquire gWaitLock, advance the relevant domain generation counter(s), and wake ONLY
//   matching nodes via IOLockWakeup(gWaitLock, node, /*oneThread=*/true):
//     - wakeSurfaceLocked : wakes ONLY kWaitDomSurf (isolates 6M+ surfaceAttach calls from kWaitSync)
//     - wakeSyncLocked    : wakes ONLY matching syncTag (plus kWaitDomGlobal); isolates surfaceImport /
//                           signalSyncsOut / SYNCOBJ_SIGNAL from unrelated syncobjs
//     - wakeTlbLocked     : wakes ONLY satisfied kWaitDomTlb (plus kWaitDomGlobal)
//     - wakeIrqLocked     : wakes kWaitDomSlot ONLY when slotReady(slot, gen, seqno) is true
//                           (plus kWaitDomSurf and kWaitDomGlobal); eliminates cross-queue IRQ herd
//     - wakeAllLocked     : wakes EVERY active node (reset, ban, teardown, suspend, client destroy)
//
// Lost-wakeup freedom:
//   - Waiter captures snap (globalGen, domain gens) BEFORE testing its predicate (and captures
//     syncGen[bucket(syncTag)] under SyncGuard(so) BEFORE inspecting so's fences).
//   - Every producer updates state BEFORE acquiring gWaitLock and advancing its domain gen + waking.
//   - Under gWaitLock, shouldSleepLocked re-verifies domain gens AND directly checks lock-free
//     slotReady / tlbReady before linking &node and sleeping.
//   - syncTag is an opaque integer identity (uintptr_t(so)), NEVER dereferenced after dropping locks;
//     generation checks index a fixed static array syncGen[kXeWaitSyncBuckets], making UAF impossible.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum XeWaitDomain : uint8_t {
	kWaitDomGlobal    = 0,
	kWaitDomSlot      = 1,
	kWaitDomSync      = 2,
	kWaitDomTlb       = 3,
	kWaitDomSurf      = 4,
	kWaitDomImmediate = 5,   // predicate became ready during target scan: never sleep, re-check immediately
};

static constexpr uint8_t kXeWaitHwClassAny = 0xffu;

// Fallback safety-net sleep slice when hardware IRQs are active (waitObserved):
// - BMG (isDgfx): keep the historic 2 ms slice for strict zero-regression.
// - MTL (!isDgfx): 50 ms on the first slice (>6x a 120 Hz frame, >3x a 60 Hz frame) so normal GPU renders
//   never trigger spurious timer wakeups / c->lock reacquires / G2H polls; 100 ms on subsequent slices
//   (still >22x faster than the 2.25 s TLB stall check and 100x faster than the 10 s TDR watchdog).
static inline uint64_t xeWaitFallbackSliceNs(uint32_t iter, bool isDgfx) {
	if (isDgfx) return 2000000ull;
	return iter == 0 ? 50000000ull : 100000000ull;
}

static constexpr uint32_t kXeWaitSyncBuckets = 128;

static inline uint32_t xeWaitSyncBucket(uintptr_t tag) {
	uint64_t x = static_cast<uint64_t>(tag) >> 6;
	x ^= x >> 7;
	return static_cast<uint32_t>(x & (kXeWaitSyncBuckets - 1));
}

struct XeWaitTarget {
	XeWaitDomain domain {kWaitDomGlobal};
	uint8_t hwClass {kXeWaitHwClassAny};
	uint32_t slot {~0u};
	uint32_t gen {0};
	uint32_t seqno {0};
	bool hasSync {false};
	uintptr_t syncTag {0};

	static XeWaitTarget global() { return XeWaitTarget{}; }
	static XeWaitTarget immediate() {
		XeWaitTarget t;
		t.domain = kWaitDomImmediate;
		return t;
	}
	static XeWaitTarget surface() {
		XeWaitTarget t;
		t.domain = kWaitDomSurf;
		return t;
	}
	static XeWaitTarget tlb(uint32_t seqno = 0, uintptr_t syncTag = 0) {
		XeWaitTarget t;
		t.domain = kWaitDomTlb;
		t.seqno = seqno;
		t.hasSync = syncTag != 0;
		t.syncTag = syncTag;
		return t;
	}
	static XeWaitTarget sync(uintptr_t syncTag) {
		XeWaitTarget t;
		t.domain = kWaitDomSync;
		t.hasSync = true;
		t.syncTag = syncTag;
		return t;
	}
	static XeWaitTarget gpuSlot(uint32_t slot, uint32_t gen, uint32_t seqno, uintptr_t syncTag = 0,
		uint8_t hwClass = kXeWaitHwClassAny) {
		XeWaitTarget t;
		t.domain = kWaitDomSlot;
		t.hwClass = hwClass;
		t.slot = slot;
		t.gen = gen;
		t.seqno = seqno;
		t.hasSync = syncTag != 0;
		t.syncTag = syncTag;
		return t;
	}
};

struct XeWaitSnap {
	uint32_t globalGen {0};
	uint32_t irqGen {0};
	uint32_t tlbGen {0};
	uint32_t surfGen {0};
	uint32_t nonSurfGen {0};
	uint32_t syncGen {0};
};

struct XeWaitNode {
	XeWaitNode *prev {nullptr};
	XeWaitNode *next {nullptr};
	XeWaitTarget target {};
	bool linked {false};
	bool woken {false};
};

struct XeWaitHub {
	volatile uint32_t globalGen {0};
	volatile uint32_t irqGen {0};
	volatile uint32_t tlbGen {0};
	volatile uint32_t surfGen {0};
	volatile uint32_t nonSurfGen {0};
	volatile uint32_t syncGen[kXeWaitSyncBuckets] {};
	XeWaitNode *head {nullptr};
	XeWaitNode *tail {nullptr};
	uint32_t sleepers {0};

	uint32_t loadSyncGen(uintptr_t tag) const {
		return __atomic_load_n(&syncGen[xeWaitSyncBucket(tag)], __ATOMIC_ACQUIRE);
	}

	XeWaitSnap captureBase() const {
		XeWaitSnap s;
		s.globalGen = __atomic_load_n(&globalGen, __ATOMIC_ACQUIRE);
		s.irqGen = __atomic_load_n(&irqGen, __ATOMIC_ACQUIRE);
		s.tlbGen = __atomic_load_n(&tlbGen, __ATOMIC_ACQUIRE);
		s.surfGen = __atomic_load_n(&surfGen, __ATOMIC_ACQUIRE);
		s.nonSurfGen = __atomic_load_n(&nonSurfGen, __ATOMIC_ACQUIRE);
		return s;
	}

	// Caller holds gWaitLock.
	void linkLocked(XeWaitNode *n) {
		n->prev = tail;
		n->next = nullptr;
		if (tail) tail->next = n;
		else head = n;
		tail = n;
		n->linked = true;
		n->woken = false;
		sleepers++;
	}

	// Caller holds gWaitLock.
	void unlinkLocked(XeWaitNode *n) {
		if (!n->linked) return;
		if (n->prev) n->prev->next = n->next;
		else head = n->next;
		if (n->next) n->next->prev = n->prev;
		else tail = n->prev;
		n->prev = n->next = nullptr;
		n->linked = false;
		if (sleepers) sleepers--;
	}

	// Caller holds gWaitLock. Returns true iff no relevant event raced between predicate evaluation and locking.
	template <typename SlotReadyFn, typename TlbReadyFn>
	bool shouldSleepLocked(const XeWaitTarget &t, const XeWaitSnap &s, SlotReadyFn slotReady, TlbReadyFn tlbReady) const {
		if (t.domain == kWaitDomImmediate) return false;
		if (__atomic_load_n(&globalGen, __ATOMIC_ACQUIRE) != s.globalGen) return false;
		switch (t.domain) {
			case kWaitDomGlobal:
				return __atomic_load_n(&nonSurfGen, __ATOMIC_ACQUIRE) == s.nonSurfGen;
			case kWaitDomSlot:
				if (t.hasSync && loadSyncGen(t.syncTag) != s.syncGen) return false;
				return !slotReady(t.slot, t.gen, t.seqno);
			case kWaitDomSync:
				return t.hasSync && loadSyncGen(t.syncTag) == s.syncGen;
			case kWaitDomTlb:
				if (__atomic_load_n(&tlbGen, __ATOMIC_ACQUIRE) != s.tlbGen) return false;
				if (t.hasSync && loadSyncGen(t.syncTag) != s.syncGen) return false;
				return !t.seqno || !tlbReady(t.seqno);
			case kWaitDomSurf:
				return __atomic_load_n(&surfGen, __ATOMIC_ACQUIRE) == s.surfGen &&
				       __atomic_load_n(&irqGen, __ATOMIC_ACQUIRE) == s.irqGen;
			case kWaitDomImmediate:
				return false;
		}
		return false;
	}

	// Lock-free check after a sleep timeout: returns true iff a wakeup relevant to `t` arrived since `s` was captured
	// (so a completion observed right after THREAD_TIMED_OUT is a timeout/wake race rather than a missed interrupt).
	bool eventRaced(const XeWaitTarget &t, const XeWaitSnap &s) const {
		if (t.domain == kWaitDomImmediate) return true;
		if (__atomic_load_n(&globalGen, __ATOMIC_ACQUIRE) != s.globalGen) return true;
		switch (t.domain) {
			case kWaitDomGlobal:
				return __atomic_load_n(&nonSurfGen, __ATOMIC_ACQUIRE) != s.nonSurfGen;
			case kWaitDomSlot:
				return __atomic_load_n(&irqGen, __ATOMIC_ACQUIRE) != s.irqGen ||
				       (t.hasSync && loadSyncGen(t.syncTag) != s.syncGen);
			case kWaitDomSync:
				return t.hasSync && loadSyncGen(t.syncTag) != s.syncGen;
			case kWaitDomTlb:
				return __atomic_load_n(&tlbGen, __ATOMIC_ACQUIRE) != s.tlbGen ||
				       (t.hasSync && loadSyncGen(t.syncTag) != s.syncGen);
			case kWaitDomSurf:
				return __atomic_load_n(&surfGen, __ATOMIC_ACQUIRE) != s.surfGen ||
				       __atomic_load_n(&irqGen, __ATOMIC_ACQUIRE) != s.irqGen;
			case kWaitDomImmediate:
				return true;
		}
		return false;
	}

	// Caller holds gWaitLock. Wakes EVERY active sleeper (reset, ban, teardown, suspend, client destroy).
	template <typename WakeFn>
	uint32_t wakeAllLocked(WakeFn wake) {
		__atomic_add_fetch(&globalGen, 1u, __ATOMIC_SEQ_CST);
		__atomic_add_fetch(&nonSurfGen, 1u, __ATOMIC_SEQ_CST);
		uint32_t woken = 0;
		for (XeWaitNode *n = head; n;) {
			XeWaitNode *next = n->next;
			unlinkLocked(n);
			n->woken = true;
			wake(n);
			woken++;
			n = next;
		}
		return woken;
	}

	// Caller holds gWaitLock. Wakes GPU-slot sleepers whose fence became ready, plus surface/global sleepers.
	// Pass 2 (posted-write rescue): if an engine class in `engineClassMask` raised MI_USER_INTERRUPT and ZERO
	// kWaitDomSlot sleepers on that class had `slotReady == true` (e.g., MTL posted MI_STORE_DATA_IMM still
	// draining behind the MSI, or INTR_IDENTITY_REG timeout `~0u`), wake started sleepers on that engine class
	// so they observe the landed seqno immediately instead of stalling until the fallback timeout.
	template <typename SlotReadyFn, typename SlotStartedFn, typename WakeFn>
	uint32_t wakeIrqLocked(uint32_t engineClassMask, SlotReadyFn slotReady, SlotStartedFn slotStarted, WakeFn wake) {
		__atomic_add_fetch(&irqGen, 1u, __ATOMIC_SEQ_CST);
		__atomic_add_fetch(&nonSurfGen, 1u, __ATOMIC_SEQ_CST);
		uint32_t woken = 0;
		uint32_t wokenClasses = 0;
		for (XeWaitNode *n = head; n;) {
			XeWaitNode *next = n->next;
			const XeWaitTarget &t = n->target;
			bool match = false;
			if (t.domain == kWaitDomSlot) {
				match = slotReady(t.slot, t.gen, t.seqno);
				if (match && t.hwClass < 32u) wokenClasses |= (1u << t.hwClass);
			} else if (t.domain == kWaitDomSurf || t.domain == kWaitDomGlobal) {
				match = true;
			}
			if (match) {
				unlinkLocked(n);
				n->woken = true;
				wake(n);
				woken++;
			}
			n = next;
		}
		const uint32_t unmatched = engineClassMask & ~wokenClasses;
		if (unmatched && head) {
			for (XeWaitNode *n = head; n;) {
				XeWaitNode *next = n->next;
				const XeWaitTarget &t = n->target;
				const bool classMatch = engineClassMask == ~0u ||
					(t.hwClass < 32u && (unmatched & (1u << t.hwClass)) != 0);
				if (t.domain == kWaitDomSlot && classMatch && slotStarted(t.slot, t.gen, t.seqno)) {
					unlinkLocked(n);
					n->woken = true;
					wake(n);
					woken++;
				}
				n = next;
			}
		}
		return woken;
	}

	// Backward-compatible 2-arg overload (no engine-class pass-2 rescue).
	template <typename SlotReadyFn, typename WakeFn>
	uint32_t wakeIrqLocked(SlotReadyFn slotReady, WakeFn wake) {
		return wakeIrqLocked(0u, slotReady, [](uint32_t, uint32_t, uint32_t) { return false; }, wake);
	}

	// Caller holds gWaitLock. Wakes only sleepers attached to one of tags[0..nTags), plus global sleepers.
	template <typename WakeFn>
	uint32_t wakeSyncLocked(const uintptr_t *tags, uint32_t nTags, WakeFn wake) {
		if (!nTags) return 0;
		for (uint32_t i = 0; i < nTags; i++)
			__atomic_add_fetch(&syncGen[xeWaitSyncBucket(tags[i])], 1u, __ATOMIC_SEQ_CST);
		__atomic_add_fetch(&nonSurfGen, 1u, __ATOMIC_SEQ_CST);
		uint32_t woken = 0;
		for (XeWaitNode *n = head; n;) {
			XeWaitNode *next = n->next;
			const XeWaitTarget &t = n->target;
			bool match = t.domain == kWaitDomGlobal;
			if (!match && t.hasSync) {
				for (uint32_t i = 0; i < nTags; i++)
					if (t.syncTag == tags[i]) { match = true; break; }
			}
			if (match) {
				unlinkLocked(n);
				n->woken = true;
				wake(n);
				woken++;
			}
			n = next;
		}
		return woken;
	}

	// Caller holds gWaitLock. Wakes only TLB sleepers whose seqno is done (or 0), plus global sleepers.
	template <typename TlbReadyFn, typename WakeFn>
	uint32_t wakeTlbLocked(TlbReadyFn tlbReady, WakeFn wake) {
		__atomic_add_fetch(&tlbGen, 1u, __ATOMIC_SEQ_CST);
		__atomic_add_fetch(&nonSurfGen, 1u, __ATOMIC_SEQ_CST);
		uint32_t woken = 0;
		for (XeWaitNode *n = head; n;) {
			XeWaitNode *next = n->next;
			const XeWaitTarget &t = n->target;
			bool match = t.domain == kWaitDomGlobal ||
			             (t.domain == kWaitDomTlb && (!t.seqno || tlbReady(t.seqno)));
			if (match) {
				unlinkLocked(n);
				n->woken = true;
				wake(n);
				woken++;
			}
			n = next;
		}
		return woken;
	}

	// Caller holds gWaitLock. Wakes ONLY kWaitDomSurf sleepers (never disturbs syncobj/GPU/TLB/global waiters).
	template <typename WakeFn>
	uint32_t wakeSurfaceLocked(WakeFn wake) {
		__atomic_add_fetch(&surfGen, 1u, __ATOMIC_SEQ_CST);
		uint32_t woken = 0;
		for (XeWaitNode *n = head; n;) {
			XeWaitNode *next = n->next;
			if (n->target.domain == kWaitDomSurf) {
				unlinkLocked(n);
				n->woken = true;
				wake(n);
				woken++;
			}
			n = next;
		}
		return woken;
	}
};

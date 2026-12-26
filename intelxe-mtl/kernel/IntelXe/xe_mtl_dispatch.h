// SPDX-License-Identifier: MIT
#pragma once
#include "xe_m1a.h"
#include "xe_bindq.h"
#include "xe_waitchan.h"

// XE_METEORLAKE also describes ARL. Keep the defaults local to the tested PCI ID.
static inline bool xeMtlDispatchPlatform(const XePlatformDesc *p, uint16_t id) {
	return p && p->platform == XE_METEORLAKE && id == 0x7d55 && !p->isDgfx &&
		xeIsMtlGfx(p->graphicsVerx100) && p->mediaVerx100 == 1300 && p->maxGtPerTile == 2 &&
		p->gucMajor == 70 && xePlatformEngines(p, XE_HW_ENGINE_RCS0, 1);
}

enum XeDispatchFault : uint32_t {
	kXeDispatchTlbTimeout = 1, kXeDispatchReset = 2, kXeDispatchMissedIrq = 4,
	kXeDispatchBindError = 8, kXeDispatchFilterFailure = 16, kXeDispatchJobTimeout = 32
};

static inline void xeMtlFallback(bool mtl, XeDispatchFault fault, uint32_t &faults,
	int &inring, int &bind, int &irq) {
	if (!mtl) return;
	__atomic_fetch_or(&faults, uint32_t(fault), __ATOMIC_RELAXED);
	if (fault != kXeDispatchMissedIrq && fault != kXeDispatchFilterFailure)
		__atomic_store_n(&bind, 0, __ATOMIC_RELEASE);
	if (fault != kXeDispatchBindError && fault != kXeDispatchFilterFailure)
		__atomic_store_n(&inring, 0, __ATOMIC_RELEASE);
	if (fault != kXeDispatchBindError && fault != kXeDispatchTlbTimeout)
		__atomic_store_n(&irq, 0, __ATOMIC_RELEASE);
}

// Mode 2 only queues barriers. A MAP, UNMAP or PREFETCH may fail when applied,
// and the worker has no channel for delivering that errno to the submitting task.
static constexpr int kXeBindBarriers = 2;
static inline XeBindPathKind xeMtlBindPath(int mode, bool healthy, bool barrier, bool deps, uint32_t pending) {
	if (!deps && !pending) return kXeBindNow;
	if (!healthy || (mode != 1 && !(mode == kXeBindBarriers && barrier))) return kXeBindWait;
	return kXeBindQueue;
}

// G2H and the timeout worker can race. A late reply must never undo the
// watchdog's progress or move a GT beyond the last invalidation sent to it.
static inline bool xeMtlAdvanceTlb(volatile uint32_t *done, uint32_t seq, uint32_t issued) {
	if (!xeSeqDone(issued, seq)) return false;
	uint32_t prev = __atomic_load_n(done, __ATOMIC_ACQUIRE);
	while ((int32_t)(seq - prev) > 0) {
		if (__atomic_compare_exchange_n(done, &prev, seq, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
	}
	return false;
}

// Static event addresses for the MSI filter. The filter never follows a
// waiter's stack pointer or takes the wait lock. Hardware reads here are hints
// only. The normal hub still links, rechecks and wakes every waiter, including
// when the table is full or the posted seqno has not reached the CPU yet.
struct XeMtlEarlyWake {
	uint64_t events[8] {};

	// Claim/release are serialized by gWaitLock. Reserve zero for a free cell.
	uint64_t *claim(const XeWaitTarget &t) {
		if (t.domain != kWaitDomSlot || t.slot >= kSlots) return nullptr;
		for (auto &e : events) {
			if (__atomic_load_n(&e, __ATOMIC_RELAXED)) continue;
			__atomic_store_n(&e, (uint64_t(t.slot + 1) << 32) | t.seqno, __ATOMIC_RELEASE);
			return &e;
		}
		return nullptr;
	}
	static void release(uint64_t *event) {
		if (event) __atomic_store_n(event, 0ull, __ATOMIC_RELEASE);
	}
	template <typename Read, typename Wake>
	uint32_t notify(Read read, Wake wake) {
		uint32_t n = 0;
		for (auto &e : events) {
			const auto token = __atomic_load_n(&e, __ATOMIC_ACQUIRE);
			if (!token || !xeSeqDone(read(uint32_t(token >> 32) - 1), uint32_t(token))) continue;
			if (__atomic_load_n(&e, __ATOMIC_ACQUIRE) == token) {
				wake(&e);
				++n;
			}
		}
		return n;
	}
};

// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "../IntelXe/xe_completion_v2.hpp"
namespace xft {
enum Flags : uint32_t { IRQ=1, Polling=2, VRR=4, Tile4=8, DPT=16, Home=32, Immediate=64,
                        Aborted=128, Timeout=256, Fault=512, Scan=1024, Present=2048,
                        PsrIdle=4096, Capacity=256 };
struct Record {
	uint64_t seq, epoch, periodNs;
	uint32_t hwFrame, hwStampUs, dhwScan, dhwPresent, flipUs, phaseUs, flags, pipe;
};
struct Header {
	uint32_t magic, version, recordSize, capacity;
	uint64_t writeSeq, epoch, scanTotal, presentTotal;
	uint64_t scanSamples, scan1, presentSamples, flip1, flip2, flipMore, tile4, dpt;
	uint32_t lastHwFrame, pipe;
};
struct Snapshot { Header h; Record rows[Capacity]; };
static constexpr uint32_t kAbiVersion = 1;
static_assert(sizeof(Record) == 56 && alignof(Record) == 8, "xft::Record ABI");
static_assert(sizeof(Header) == 120 && alignof(Header) == 8, "xft::Header ABI");
static_assert(sizeof(Snapshot) == 120 + 256 * 56 && alignof(Snapshot) == 8, "xft::Snapshot ABI");
static inline uint64_t rate(uint64_t one, uint64_t n) { return n > 1 ? one * 1000 / (n - 1) : 0; }
static inline uint32_t psrIdleCount(const Snapshot &s) {
	uint32_t n = 0;
	for (const auto &r : s.rows) if (r.epoch == s.h.epoch && (r.flags & PsrIdle)) ++n;
	return n;
}

// Atomic payload words avoid data races even on a failed read. Odd generation
// protects replacement. The outer generation also covers same-frame updates.
template<class T> struct Slot {
	static_assert(sizeof(T)%8 == 0, "whole words");
	uint64_t generation, data[sizeof(T)/8];
	void put(const T &v) {
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_ACQ_REL);
		for (unsigned i=0; i<sizeof(T)/8; ++i) {
			uint64_t x;
			__builtin_memcpy(&x, (const char *)&v + 8*i, 8);
			__atomic_store_n(data+i, x, __ATOMIC_RELAXED);
		}
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_RELEASE);
	}
	bool get(T &v) const {
		const uint64_t a = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
		if (a & 1) return false;
		for (unsigned i=0; i<sizeof(T)/8; ++i) {
			uint64_t x = __atomic_load_n(data+i, __ATOMIC_RELAXED);
			__builtin_memcpy((char *)&v + 8*i, &x, 8);
		}
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		return a == __atomic_load_n(&generation, __ATOMIC_RELAXED);
	}
};
// Zero-initialize once. Writers are serialized by the pipe owner.
struct IntelXeFrameTrace {
	Header h;
	Record last;
	uint32_t prevScan, prevFlip;
	uint64_t generation;
	Slot<Header> published;
	Slot<Record> slots[Capacity];
	void reset(uint32_t pipe) {
		h = {0x31544658, 1, sizeof(Record), Capacity, h.writeSeq, h.epoch+1, h.scanTotal, h.presentTotal,
		     0,0,0,0,0,0,0,0,0,pipe};
		last = {};
	}
	void newEpoch(uint32_t pipe) {
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_ACQ_REL);
		reset(pipe);
		published.put(h);
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_RELEASE);
	}
	void add(Record r) {
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_ACQ_REL);
		if (!h.epoch || (last.seq && last.periodNs != r.periodNs) ||
		    ((r.flags & Scan) && h.scanSamples && r.hwFrame - prevScan > 1024)) reset(r.pipe);
		if (r.flags & (Immediate | Aborted | Timeout | Fault)) r.flags &= ~Present;
		if ((r.flags & Scan) && h.scanSamples && prevScan == r.hwFrame) r.flags &= ~Scan;
		if ((r.flags & Present) && h.presentSamples && prevFlip == r.hwFrame) r.flags &= ~Present;
		if (r.flags & Scan) {
			if (h.scanSamples++) r.dhwScan = r.hwFrame - prevScan;
			prevScan = r.hwFrame;
			++h.scanTotal;
			if (r.dhwScan == 1) ++h.scan1;
		}
		if (r.flags & Present) {
			if (h.presentSamples++) r.dhwPresent = r.hwFrame - prevFlip;
			prevFlip = r.hwFrame;
			++h.presentTotal;
			if (r.dhwPresent == 1) ++h.flip1;
			if (r.dhwPresent == 2) ++h.flip2;
			if (r.dhwPresent > 2) ++h.flipMore;
			if (r.flags & Tile4) ++h.tile4;
			if (r.flags & DPT) ++h.dpt;
		}
		if (r.flags & (Scan | Present | Immediate | Aborted | Timeout | Fault | PsrIdle)) {
			if (last.seq && last.hwFrame == r.hwFrame && (((r.flags & Scan) && (last.flags & Present)) ||
			    ((r.flags & Present) && (last.flags & Scan)))) {
				if (r.flags & Scan) { r.dhwPresent = last.dhwPresent; r.flipUs = last.flipUs; }
				else r.dhwScan = last.dhwScan;
				r.flags |= last.flags;
			} else ++h.writeSeq;
			r.seq = h.writeSeq;
			r.epoch = h.epoch;
			last = r;
			if (r.flags & (Scan | Present)) h.lastHwFrame = r.hwFrame;
			slots[(r.seq-1)%Capacity].put(r);
			published.put(h);
		}
		__atomic_add_fetch(&generation, 1ull, __ATOMIC_RELEASE);
	}
	// Caller serializes add and join with the same pipe lock. presentTotal
	// survives epoch changes and only advances for an accepted Present.
	void addJoined(Record r, uint64_t cookie, xev2::Ring<xev2::Fb> &ring) {
		const uint64_t before = h.presentTotal;
		add(r);
		if (!cookie || before == h.presentTotal || !(last.flags & Present) ||
		    (last.flags & (Home | Immediate | Aborted | Timeout | Fault))) return;
		xev2::Fb row = {0, cookie, last.epoch, last.seq, last.pipe, last.hwFrame, 1, last.flags};
		ring.push(row);
	}
	bool snapshot(Snapshot &s) const {
		for (unsigned tries=0; tries<8; ++tries) {
			const uint64_t a = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
			if ((a & 1) || !published.get(s.h)) continue;
			unsigned i=0;
			while (i<Capacity && slots[i].get(s.rows[i])) ++i;
			__atomic_thread_fence(__ATOMIC_ACQUIRE);
			if (i == Capacity && a == __atomic_load_n(&generation, __ATOMIC_RELAXED)) return true;
		}
		return false;
	}
};
static inline uint32_t p99(const Snapshot &s) {
	uint32_t us[Capacity];
	unsigned n=0;
	for (const auto &r : s.rows) if (r.epoch == s.h.epoch && (r.flags & Present)) {
		unsigned j=n++;
		while (j && us[j-1] > r.flipUs) { us[j] = us[j-1]; --j; }
		us[j] = r.flipUs;
	}
	return n ? us[(99*n-1)/100] : 0;
}
}

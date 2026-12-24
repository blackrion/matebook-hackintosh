#pragma once
#include "xe_tlbinval.h"

// One locked snapshot. Only the hardware word is reusable. The caller still
// checks generation, failure history and ban state on every fence.
struct XeSyncSample {
	struct Row { uint32_t slot, gen, done; } rows[8];
	uint32_t used = 0, scans = 0, reads = 0;
	template<class Read> uint32_t read(const XeFence &f, Read load) {
		for (uint32_t i = 0; i < used; ++i)
			if (rows[i].slot == f.slot && rows[i].gen == f.gen) return rows[i].done;
		++reads;
		const uint32_t done = load(f.slot);
		if (used < 8) rows[used++] = {f.slot, f.gen, done};
		return done;
	}
};

// Keep equal-point groups stable, including binary sync-file arrays. Normal
// submissions and surface imports append in O(1), so import rollback is still
// a tail truncation. Wait failure classification also relies on this order.
static inline void xeSyncInsert(XeFence *f, uint32_t n, XeFence x) {
	while (n && f[n - 1].point > x.point) {
		f[n] = f[n - 1];
		--n;
	}
	f[n] = x;
}

// The retained highest point can acquire another fence. Preserve the highest
// distinct lower point removed by compaction independently of that group.
// Late fences still participate in waits above this immutable lower bound.
struct XeSyncHistory {
	uint64_t completed;
	bool covers(uint64_t p) const { return p && p <= completed; }
	bool find(const XeFence *f, uint32_t n, uint64_t p, XeFence *out) const {
		if (covers(p)) {
			*out = XeFence{completed, ~0u, 0, 0};
			return true;
		}
		for (uint32_t i = 0; i < n; ++i) if (f[i].point >= p) {
			*out = f[i];
			return true;
		}
		return false;
	}
	// EXEC, surface attachment and TRANSFER must consume the same group,
	// including every tie and every earlier dependency. Binary uses its own span.
	uint32_t span(const XeFence *f, uint32_t n, uint64_t p, const XeFence &found) const {
		if (covers(p)) return 0;
		uint32_t k = 0;
		while (k < n && f[k].point <= found.point) ++k;
		return k;
	}
	uint64_t compact(XeFence *f, uint32_t n, uint32_t drop, uint64_t value) {
		if (drop) {
			for (uint32_t i = 0; i <= drop; ++i) {
				const uint64_t p = f[i].point;
				if (p < value && p > completed) completed = p;
			}
			for (uint32_t i = drop; i < n; ++i) f[i - drop] = f[i];
			f[0].point = value;
		}
		return value < completed ? completed : value;
	}
};

// Tickets name (syncobj, point), never an array index. For a raw unordered
// snapshot only remove leading entries strictly below every pending group.
template<class Sig> static inline uint64_t xeSyncPrefix(const XeFence *f, uint32_t n, Sig sig, uint32_t *drop) {
	*drop = 0;
	for (uint32_t i = 1; i < n; ++i) if (f[i].point < f[i - 1].point) {
		uint64_t floor = ~0ull, value = 0;
		bool blocked = false;
		for (uint32_t j = 0; j < n; ++j) if (!sig(f[j])) {
			blocked = true;
			if (f[j].point < floor) floor = f[j].point;
		}
		for (uint32_t j = 0; j < n; ++j)
			if ((!blocked || f[j].point < floor) && f[j].point > value) value = f[j].point;
		uint32_t ready = 0;
		while (ready < n && (!blocked || f[ready].point < floor)) ++ready;
		if (ready > 1) *drop = ready - 1;
		return value;
	}
	uint32_t counted;
	const uint64_t value = xeTimelineValue(f, n, sig, &counted);
	if (counted > 1) *drop = counted - 1;
	return value;
}

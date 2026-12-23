#pragma once
#include <stdint.h>
namespace XeBatch {
inline bool migration(bool mtl, bool vram) { return mtl && !vram; }
// One scope per ascending leaf walk. Drain even on a failed physical lookup.
template<class Flush> struct Leaves {
	Flush flush;
	uintptr_t first, end;
	explicit Leaves(Flush fn) : flush(fn), first(0), end(0) {}
	void add(uintptr_t p) {
		if (!end) first = p & ~uintptr_t(63);
		end = (p & ~uintptr_t(63)) + 64;
	}
	~Leaves() { if (end) flush(first, end - first); }
};
struct Owner { unsigned op, phase; uint64_t since; };
inline uint64_t elapsed(Owner o, uint64_t now) { return o.since && now >= o.since ? now - o.since : 0; }
inline bool sameVm(uintptr_t expected, uint64_t generation, uintptr_t current, uint64_t currentGeneration) {
	return expected == current && generation == currentGeneration;
}
template<class Drop, class Work, class Acquire>
inline void outside(Drop drop, Work work, Acquire acquire) {
	auto owner = drop();
	work();
	acquire(owner);
}
template<class Drop, class Prepare, class Acquire, class Validate>
inline int prepare(Drop drop, Prepare work, Acquire acquire, Validate validate, int failure) {
	drop();
	bool ok = work();
	acquire();
	int err = validate();
	return err ? err : ok ? 0 : failure;
}
}

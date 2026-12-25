// SPDX-License-Identifier: MIT
// IntelXeFB: bounded reuse pool for physically contiguous nvAllocVram buffers.
//
// NMXAccel's NVVidMemory describes its backing to IOAcceleratorFamily2 with one contiguous physical range
// (NVVidMemory::getPhysicalSegment, NVResource::getApertureMemoryDescriptor -> IODeviceMemory::withRange,
// IOAccelVidMemory +0xc8), so buffers handed out by nvAllocVram must remain kIOMemoryPhysicallyContiguous.
// After long uptime physical memory is fragmented; allocating a fresh 22-32 MiB contiguous buffer during
// mode switches or CGXShutdownDisplays triggers XNU cpm_allocate() compaction stalls (>2 s, shutdownStall).
//
// This header keeps the pool data structure, matching/eviction policy, pre-warm sizing, and stats formatting
// free of kernel APIs so every invariant can be verified offline with ASan/UBSan (tests/vram_pool_test.cpp).
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>   // snprintf (the kext has the kernel's)
#endif

namespace intelxevram {

static constexpr uint64_t kAlign = 0x10000ull;                  // 64 KiB alignment (matches nvAllocVram)
static constexpr size_t   kMaxEntries = 8;                      // bounded slot count, zero heap allocation under lock
static constexpr uint64_t kMaxBytes = 96ull * 1024ull * 1024ull; // 96 MiB total wired cache cap
static constexpr size_t   kMaxPrewarmCount = 2;                 // boot-time contiguous reserves (double-buffered transition)
static constexpr uint64_t kMaxPrewarmTotalBytes = 64ull * 1024ull * 1024ull; // 64 MiB total pre-warm budget

static inline uint64_t alignSize(uint64_t size)
{
	if (!size || size > UINT64_MAX - (kAlign - 1)) return 0;
	return (size + (kAlign - 1)) & ~(kAlign - 1);
}

// Maximum buffer size accepted for a wantLen request (2x cap): keeps small allocations from stealing
// large display-sized contiguous reserves while letting 21-32 MiB modes reuse 30-42 MiB buffers.
static inline uint64_t maxFitLen(uint64_t wantLen)
{
	return wantLen <= UINT64_MAX / 2 ? wantLen * 2 : UINT64_MAX;
}

static inline uint64_t canvasBytes(uint32_t w, uint32_t h, uint32_t bpp = 4)
{
	if (!w || !h || !bpp) return 0;
	const uint64_t rawRow = (uint64_t)w * bpp;
	if (rawRow > UINT64_MAX - 63ull) return 0;
	const uint64_t row = (rawRow + 63ull) & ~63ull;
	if (row > UINT64_MAX / h) return 0;
	return alignSize(row * h);
}

struct PrewarmPlan {
	uint64_t len = 0;
	size_t   count = 0;
};

// Stack-friendly accumulator for choosing boot-time pre-warm buffer size & count without
// allocating a temporary mode-size array on the kernel stack.
struct PrewarmSizer {
	uint64_t maxTotalBytes = kMaxPrewarmTotalBytes;
	size_t   maxCount = kMaxPrewarmCount;
	uint64_t target = 0;

	void considerBytes(uint64_t bytes)
	{
		const uint64_t aligned = alignSize(bytes);
		if (aligned > target && aligned <= maxTotalBytes) target = aligned;
	}

	void considerCanvas(uint32_t w, uint32_t h, uint32_t bpp = 4)
	{
		considerBytes(canvasBytes(w, h, bpp));
	}

	PrewarmPlan finish() const
	{
		if (!target || !maxTotalBytes || !maxCount) return {};
		size_t cnt = (size_t)(maxTotalBytes / target);
		if (cnt > maxCount) cnt = maxCount;
		return { target, cnt };
	}
};

// Choose boot-time pre-warm buffer size & count from the native framebuffer and advertised driver modes.
// Picks the largest eligible mode canvas within maxTotalBytes so switching modes later (e.g. mode 1 2880x1920 ->
// mode 2 3072x2048 at CGXShutdownDisplays) hits a pre-allocated contiguous buffer instead of cpm_allocate().
static inline PrewarmPlan computePrewarmPlan(uint32_t panelRowBytes, uint32_t panelHeight,
                                             const uint64_t *modeSizes, size_t numModes,
                                             uint64_t maxTotalBytes = kMaxPrewarmTotalBytes,
                                             size_t maxCount = kMaxPrewarmCount)
{
	PrewarmSizer sizer{ maxTotalBytes, maxCount, 0 };
	if (panelRowBytes && panelHeight && (uint64_t)panelRowBytes <= UINT64_MAX / panelHeight) {
		sizer.considerBytes((uint64_t)panelRowBytes * panelHeight);
	}
	if (modeSizes) {
		for (size_t i = 0; i < numModes; i++) sizer.considerBytes(modeSizes[i]);
	}
	return sizer.finish();
}

struct Entry {
	void    *handle = nullptr;
	void    *kva = nullptr;
	uint64_t phys = 0;
	uint64_t len = 0;
	uint64_t seq = 0;
};

enum class PutStatus {
	kCached = 0,
	kRejected = 1,
	kDuplicate = 2,
};

struct Stats {
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t puts = 0;
	uint64_t rejects = 0;
	uint64_t evictions = 0;
	uint64_t prewarmed = 0;
	uint64_t prewarmFailed = 0;
	uint64_t pressureDrains = 0;
	uint64_t drained = 0;
	uint64_t duplicates = 0;
	uint64_t cachedBytes = 0;
	uint64_t peakCachedBytes = 0;
	size_t   cachedCount = 0;
	bool     closed = false;
};

// Bounded fixed-capacity pool. Caller serializes all access with an external lock (fVramPoolLock)
// and performs blocking work (IOBufferMemoryDescriptor allocation, bzero, complete/release) outside the lock.
struct Pool {
	Entry    slots[kMaxEntries] = {};
	size_t   count = 0;
	size_t   maxEntries = kMaxEntries;
	uint64_t maxBytes = kMaxBytes;
	uint64_t cachedBytes = 0;
	uint64_t nextSeq = 0;
	bool     closed = false;
	Stats    stats = {};

	size_t effectiveMaxEntries() const { return maxEntries < kMaxEntries ? maxEntries : kMaxEntries; }

	// Pop best-fit cached buffer with entry.len in [wantLen, maxFitLen(wantLen)].
	// Tie-break: most recently returned (highest seq) for warmer CPU cache / TLB locality.
	bool take(uint64_t wantLen, Entry &out)
	{
		out = {};
		if (closed || !wantLen) return false;
		const uint64_t limit = maxFitLen(wantLen);
		size_t best = kMaxEntries;
		for (size_t i = 0; i < count; i++) {
			const Entry &e = slots[i];
			if (e.len < wantLen || e.len > limit) continue;
			if (best == kMaxEntries || e.len < slots[best].len ||
			    (e.len == slots[best].len && e.seq > slots[best].seq)) {
				best = i;
			}
		}
		if (best == kMaxEntries) {
			stats.misses++;
			return false;
		}
		out = slots[best];
		slots[best] = slots[--count];
		slots[count] = {};
		cachedBytes -= out.len;
		stats.hits++;
		return true;
	}

	// Return a prepared contiguous buffer to the pool.
	// Eviction is all-or-nothing and size-protected: an incoming buffer of size in.len may only evict
	// cached buffers with len <= in.len (smallest first, then oldest seq) so small churn can never
	// evict large display-sized contiguous reserves. Evicted handles are returned to caller to release
	// outside the lock.
	PutStatus put(const Entry &in, void **evictedHandles, size_t evictedCap, size_t &evictedCount,
	              bool isPrewarm = false)
	{
		evictedCount = 0;
		if (!in.handle) {
			stats.rejects++;
			return PutStatus::kRejected;
		}
		for (size_t i = 0; i < count; i++) {
			if (slots[i].handle == in.handle) {
				stats.duplicates++;
				return PutStatus::kDuplicate;
			}
		}
		const size_t cap = effectiveMaxEntries();
		if (closed || !in.kva || !in.phys || !in.len || in.len > maxBytes || cap == 0) {
			stats.rejects++;
			return PutStatus::kRejected;
		}

		// Fast path: fits directly without eviction.
		if (count < cap && in.len <= maxBytes - cachedBytes) {
			insertUnchecked(in, isPrewarm);
			return PutStatus::kCached;
		}

		// Collect eligible eviction candidates (slots[i].len <= in.len), sorted by (len asc, seq asc).
		size_t order[kMaxEntries];
		size_t nCand = 0;
		for (size_t i = 0; i < count; i++) {
			if (slots[i].len <= in.len) order[nCand++] = i;
		}
		for (size_t i = 1; i < nCand; i++) {
			const size_t key = order[i];
			size_t j = i;
			while (j > 0) {
				const Entry &a = slots[order[j - 1]];
				const Entry &b = slots[key];
				if (a.len < b.len || (a.len == b.len && a.seq <= b.seq)) break;
				order[j] = order[j - 1];
				j--;
			}
			order[j] = key;
		}

		// Simulate eviction before mutating state so rejection never discards existing reserves.
		uint64_t freedBytes = 0;
		size_t needEvict = 0;
		bool fits = false;
		const uint64_t byteTarget = maxBytes - in.len;
		for (size_t i = 0; i < nCand && i < evictedCap; i++) {
			freedBytes += slots[order[i]].len;
			needEvict = i + 1;
			if ((count - needEvict < cap) && (cachedBytes - freedBytes <= byteTarget)) {
				fits = true;
				break;
			}
		}
		if (!fits) {
			stats.rejects++;
			return PutStatus::kRejected;
		}

		bool drop[kMaxEntries] = {};
		for (size_t i = 0; i < needEvict; i++) {
			const size_t idx = order[i];
			drop[idx] = true;
			evictedHandles[evictedCount++] = slots[idx].handle;
			cachedBytes -= slots[idx].len;
		}
		stats.evictions += needEvict;

		size_t write = 0;
		for (size_t i = 0; i < count; i++) {
			if (!drop[i]) {
				if (write != i) slots[write] = slots[i];
				write++;
			}
		}
		for (size_t i = write; i < count; i++) slots[i] = {};
		count = write;

		insertUnchecked(in, isPrewarm);
		return PutStatus::kCached;
	}

	// Drain cached buffers without closing the pool (e.g. low-memory fallback before retrying a miss).
	size_t drain(void **outHandles, size_t cap, bool forPressure = false)
	{
		size_t n = 0;
		while (count > 0 && n < cap) {
			const Entry &e = slots[count - 1];
			outHandles[n++] = e.handle;
			cachedBytes -= e.len;
			slots[--count] = {};
		}
		if (n > 0) {
			stats.drained += n;
			if (forPressure) stats.pressureDrains++;
		}
		return n;
	}

	// Close the pool permanently (stop/free) and drain all remaining cached buffers.
	size_t closeAndDrain(void **outHandles, size_t cap)
	{
		closed = true;
		return drain(outHandles, cap, false);
	}

	Stats snapshot() const
	{
		Stats s = stats;
		s.cachedBytes = cachedBytes;
		s.cachedCount = count;
		s.closed = closed;
		return s;
	}

private:
	void insertUnchecked(const Entry &in, bool isPrewarm)
	{
		Entry &dst = slots[count++];
		dst = in;
		dst.seq = ++nextSeq;
		cachedBytes += dst.len;
		if (cachedBytes > stats.peakCachedBytes) stats.peakCachedBytes = cachedBytes;
		if (isPrewarm) stats.prewarmed++;
		else stats.puts++;
	}
};

static inline int formatStats(char *buf, size_t cap, const Stats &s, int64_t activeBytes)
{
	if (!buf || !cap) return 0;
	const int n = snprintf(
		buf, cap,
		"closed=%u active_bytes=%lld cached_count=%zu cached_bytes=%llu peak_cached_bytes=%llu "
		"hits=%llu misses=%llu puts=%llu rejects=%llu evictions=%llu prewarmed=%llu "
		"prewarm_failed=%llu pressure_drains=%llu drained=%llu duplicates=%llu",
		s.closed ? 1u : 0u,
		(long long)activeBytes,
		s.cachedCount,
		(unsigned long long)s.cachedBytes,
		(unsigned long long)s.peakCachedBytes,
		(unsigned long long)s.hits,
		(unsigned long long)s.misses,
		(unsigned long long)s.puts,
		(unsigned long long)s.rejects,
		(unsigned long long)s.evictions,
		(unsigned long long)s.prewarmed,
		(unsigned long long)s.prewarmFailed,
		(unsigned long long)s.pressureDrains,
		(unsigned long long)s.drained,
		(unsigned long long)s.duplicates);
	if (n < 0) { buf[0] = 0; return 0; }
	return (size_t)n >= cap ? (int)(cap - 1) : n;
}

} // namespace intelxevram

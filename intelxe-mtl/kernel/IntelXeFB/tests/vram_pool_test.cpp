// SPDX-License-Identifier: MIT
// vram_pool_test: offline golden host unit test for IntelXeVramPool.h.
// Covers: 64 KiB alignment/overflow guards, boot pre-warm sizing (MTL UMA 2880x1920..3456x2304, BMG 4K/5K/8K),
// best-fit size matching + 2x anti-steal guard, size-protected all-or-nothing eviction, duplicate-free protection,
// pressure drain + retry, stop() close-and-drain (zero leaks), stats formatting, and multi-threaded ASan/UBSan stress.
//
// c++ -std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror -pthread -fsanitize=address,undefined -I.. -o vram_pool_test vram_pool_test.cpp && ./vram_pool_test
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mutex>
#include <thread>
#include <vector>
#include "IntelXeVramPool.h"

using namespace intelxevram;

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
	printf("\n"); } } while (0)
#define EQ(a, b) CHECK((uint64_t)(a) == (uint64_t)(b), "%s = %llu, want %llu", #a, (unsigned long long)(a), (unsigned long long)(b))
#define HAS(text, needle) CHECK(strstr(text, needle) != nullptr, "missing \"%s\" in:\n%s", needle, text)

struct FakeBuf {
	uint64_t len;
	uint64_t phys;
	uint8_t *data;
	std::atomic<int> prepared{1};
	std::atomic<int> live{1};
};

static std::atomic<int64_t> gLiveBufs{0};
static std::atomic<uint64_t> gNextPhys{0x100000000ull};

static FakeBuf *allocFake(uint64_t len, bool touchData = false)
{
	auto *b = new FakeBuf();
	b->len = len;
	b->phys = gNextPhys.fetch_add((len + 0xFFFFull) & ~0xFFFFull, std::memory_order_relaxed);
	// Keep small backing allocation in tests for multi-MiB virtual sizes unless touchData is requested.
	const size_t allocSz = touchData ? (size_t)len : 64u;
	b->data = new uint8_t[allocSz];
	memset(b->data, 0xA5, allocSz);
	gLiveBufs.fetch_add(1, std::memory_order_relaxed);
	return b;
}

static void freeFake(void *handle)
{
	auto *b = static_cast<FakeBuf *>(handle);
	CHECK(b != nullptr, "freeFake(nullptr)");
	if (!b) return;
	const int prevPrep = b->prepared.fetch_sub(1, std::memory_order_acq_rel);
	const int prevLive = b->live.fetch_sub(1, std::memory_order_acq_rel);
	CHECK(prevPrep == 1, "complete() called with prepared=%d", prevPrep);
	CHECK(prevLive == 1, "double free detected (live=%d)", prevLive);
	delete[] b->data;
	delete b;
	gLiveBufs.fetch_sub(1, std::memory_order_relaxed);
}

static void freeAll(void *const *handles, size_t n)
{
	for (size_t i = 0; i < n; i++) freeFake(handles[i]);
}

static Entry entryOf(FakeBuf *b)
{
	Entry e = {};
	e.handle = b;
	e.kva = b->data;
	e.phys = b->phys;
	e.len = b->len;
	return e;
}

static void testAlignAndCanvas()
{
	EQ(alignSize(0), 0);
	EQ(alignSize(1), 0x10000ull);
	EQ(alignSize(0x10000ull), 0x10000ull);
	EQ(alignSize(0x10001ull), 0x20000ull);
	EQ(alignSize(UINT64_MAX), 0);
	EQ(alignSize(UINT64_MAX - 0xFFFEull), 0);
	EQ(alignSize(UINT64_MAX - 0xFFFFull), UINT64_MAX - 0xFFFFull);

	// MateBook 14 2024 MTL UMA modes (2880x1920..3456x2304, 4 Bpp)
	EQ(canvasBytes(2880, 1920, 4), 22151168ull);
	EQ(canvasBytes(3072, 2048, 4), 25165824ull);
	EQ(canvasBytes(3360, 2240, 4), 30146560ull);
	EQ(canvasBytes(3456, 2304, 4), 31850496ull);
	// BMG 4K & 5K
	EQ(canvasBytes(3840, 2160, 4), 33226752ull);
	EQ(canvasBytes(5120, 2880, 4), 58982400ull);
	EQ(canvasBytes(0, 1920, 4), 0);
	EQ(canvasBytes(2880, 0, 4), 0);
}

static void testPrewarmPlans()
{
	// 1. MateBook 14 2024 MTL UMA: native 2880x1920 + umaCanvases up to 3456x2304 -> 2 x 30.375 MiB (60.75 MiB <= 64 MiB)
	{
		PrewarmSizer s;
		s.considerBytes(11520ull * 1920ull);
		s.considerCanvas(2880, 1920);
		s.considerCanvas(3072, 2048);
		s.considerCanvas(3360, 2240);
		s.considerCanvas(3456, 2304);
		const PrewarmPlan p = s.finish();
		EQ(p.len, 31850496ull);
		EQ(p.count, 2);
		// Must satisfy mode 1 (2880x1920), mode 2 (3072x2048, shutdownStall mode!), mode 3, and mode 4 within 2x cap
		CHECK(p.len >= canvasBytes(2880, 1920) && p.len <= maxFitLen(canvasBytes(2880, 1920)), "mode 1 must hit");
		CHECK(p.len >= canvasBytes(3072, 2048) && p.len <= maxFitLen(canvasBytes(3072, 2048)), "mode 2 must hit");
		CHECK(p.len >= canvasBytes(3360, 2240) && p.len <= maxFitLen(canvasBytes(3360, 2240)), "mode 3 must hit");
		CHECK(p.len >= canvasBytes(3456, 2304) && p.len <= maxFitLen(canvasBytes(3456, 2304)), "mode 4 must hit");
	}
	// 2. BMG 4K (3840x2160): 2 x 31.69 MiB = 63.38 MiB <= 64 MiB
	{
		const uint64_t modes[] = { canvasBytes(1920, 1080), canvasBytes(2560, 1440), canvasBytes(3840, 2160) };
		const PrewarmPlan p = computePrewarmPlan(3840 * 4, 2160, modes, 3);
		EQ(p.len, 33226752ull);
		EQ(p.count, 2);
	}
	// 3. BMG 5K (5120x2880): 56.25 MiB -> count clamped to 1 (2 x 56.25 > 64 MiB)
	{
		const uint64_t modes[] = { canvasBytes(5120, 2880) };
		const PrewarmPlan p = computePrewarmPlan(5120 * 4, 2880, modes, 1);
		EQ(p.len, 58982400ull);
		EQ(p.count, 1);
	}
	// 4. Oversized 8K mode ignored; falls back to native 4K instead of disabling prewarm
	{
		const uint64_t modes[] = { canvasBytes(7680, 4320) };
		const PrewarmPlan p = computePrewarmPlan(3840 * 4, 2160, modes, 1);
		EQ(p.len, 33226752ull);
		EQ(p.count, 2);
	}
}

static void testShutdownScenarioAndMatching()
{
	Pool pool;
	void *evicted[kMaxEntries];
	size_t nEv = 0;

	const uint64_t szMode1 = canvasBytes(2880, 1920); // 21.125 MiB
	const uint64_t szMode2 = canvasBytes(3072, 2048); // 24.000 MiB (CGXShutdownDisplays mode 0x2)
	const uint64_t szMax   = canvasBytes(3456, 2304); // 30.375 MiB

	// Boot prewarm: 2 x 30.375 MiB
	FakeBuf *pw0 = allocFake(szMax);
	FakeBuf *pw1 = allocFake(szMax);
	CHECK(pool.put(entryOf(pw0), evicted, kMaxEntries, nEv, true) == PutStatus::kCached, "prewarm 0");
	EQ(nEv, 0);
	CHECK(pool.put(entryOf(pw1), evicted, kMaxEntries, nEv, true) == PutStatus::kCached, "prewarm 1");
	EQ(nEv, 0);

	// Small 1 MiB request must NOT steal the 30.375 MiB reserve
	Entry got = {};
	CHECK(!pool.take(1024ull * 1024ull, got), "small request must miss instead of stealing 30 MiB reserve");
	EQ(pool.count, 2);

	// Boot WindowServer allocates mode 1 surface (21.125 MiB) -> hits prewarmed 30.375 MiB (MRU pw1)
	CHECK(pool.take(szMode1, got), "mode 1 must hit prewarmed reserve");
	CHECK(got.handle == pw1, "MRU tie-break should pick pw1");
	EQ(got.len, szMax);
	EQ(pool.count, 1);

	// Hours later, tiny churn arrives & is freed: must NEVER evict remaining 30.375 MiB reserve
	for (int i = 0; i < 20; i++) {
		FakeBuf *tiny = allocFake(256ull * 1024ull);
		const auto st = pool.put(entryOf(tiny), evicted, kMaxEntries, nEv, false);
		freeAll(evicted, nEv);
		if (st == PutStatus::kRejected) freeFake(tiny);
	}
	// Verify pw0 is STILL intact in the pool!
	bool pw0StillCached = false;
	for (size_t i = 0; i < pool.count; i++) if (pool.slots[i].handle == pw0) pw0StillCached = true;
	CHECK(pw0StillCached, "tiny churn must never evict large 30 MiB shutdown reserve");

	// CGXShutdownDisplays switches to mode 0x2 (3072x2048, 24 MiB) BEFORE freeing mode 1 surface!
	CHECK(pool.take(szMode2, got), "shutdown mode 0x2 must hit second prewarmed reserve with 0 cpm_allocate");
	CHECK(got.handle == pw0, "must receive pw0");
	EQ(got.len, szMax);

	// Both surfaces freed back -> returned to pool
	CHECK(pool.put(entryOf(pw1), evicted, kMaxEntries, nEv) == PutStatus::kCached, "return pw1");
	freeAll(evicted, nEv);
	CHECK(pool.put(entryOf(pw0), evicted, kMaxEntries, nEv) == PutStatus::kCached, "return pw0");
	freeAll(evicted, nEv);

	// stop(): close & drain releases everything cleanly
	void *drained[kMaxEntries];
	const size_t nDrained = pool.closeAndDrain(drained, kMaxEntries);
	CHECK(nDrained >= 2, "drained at least the 2 reserves");
	freeAll(drained, nDrained);
	EQ(pool.count, 0);
	EQ(pool.cachedBytes, 0);
	CHECK(pool.closed, "pool must be closed");

	// Late nvAllocVram / nvFreeVram after stop()
	CHECK(!pool.take(szMode2, got), "take after close must fail");
	FakeBuf *late = allocFake(szMode1);
	CHECK(pool.put(entryOf(late), evicted, kMaxEntries, nEv) == PutStatus::kRejected, "put after close must reject");
	EQ(nEv, 0);
	freeFake(late);
	EQ(gLiveBufs.load(), 0);
}

static void testBestFitAndEvictionPolicy()
{
	Pool pool;
	pool.maxEntries = 3;
	pool.maxBytes = 10ull * 1024ull * 1024ull; // 10 MiB tight cap
	void *evicted[kMaxEntries];
	size_t nEv = 0;

	const uint64_t M = 1024ull * 1024ull;
	FakeBuf *b2 = allocFake(2 * M);
	FakeBuf *b3 = allocFake(3 * M);
	FakeBuf *b4 = allocFake(4 * M);
	CHECK(pool.put(entryOf(b2), evicted, kMaxEntries, nEv) == PutStatus::kCached, "put 2M");
	CHECK(pool.put(entryOf(b3), evicted, kMaxEntries, nEv) == PutStatus::kCached, "put 3M");
	CHECK(pool.put(entryOf(b4), evicted, kMaxEntries, nEv) == PutStatus::kCached, "put 4M");
	EQ(pool.cachedBytes, 9 * M);

	// Duplicate free of b3 is detected and does NOT mutate pool or trigger release
	CHECK(pool.put(entryOf(b3), evicted, kMaxEntries, nEv) == PutStatus::kDuplicate, "duplicate detected");
	EQ(nEv, 0);
	EQ(pool.cachedBytes, 9 * M);

	// Incoming 1 MiB (< all cached entries 2M, 3M, 4M) when full: rejected without evicting anything (all-or-nothing)
	FakeBuf *b1 = allocFake(1 * M);
	CHECK(pool.put(entryOf(b1), evicted, kMaxEntries, nEv) == PutStatus::kRejected, "1M must not evict larger buffers");
	EQ(nEv, 0);
	EQ(pool.count, 3);
	EQ(pool.cachedBytes, 9 * M);
	freeFake(b1);

	// Incoming 5 MiB (> 2M, 3M, 4M; needs 4M freed so total <= 10M AND count < 3):
	// Smallest-first eviction drops 2M and 3M (5M freed -> 4M + 5M = 9M <= 10M, count = 2 <= 3)
	FakeBuf *b5 = allocFake(5 * M);
	CHECK(pool.put(entryOf(b5), evicted, kMaxEntries, nEv) == PutStatus::kCached, "5M evicts 2M+3M");
	EQ(nEv, 2);
	CHECK((evicted[0] == b2 && evicted[1] == b3) || (evicted[0] == b3 && evicted[1] == b2), "must evict 2M and 3M");
	freeAll(evicted, nEv);
	EQ(pool.count, 2);
	EQ(pool.cachedBytes, 9 * M);

	// Best-fit take for 3.5 MiB must pick 4M (not 5M)
	Entry got = {};
	CHECK(pool.take(3 * M + 512 * 1024, got), "3.5M hits 4M");
	CHECK(got.handle == b4, "best-fit picks 4M over 5M");
	freeFake(got.handle);

	// Oversized buffer (> maxBytes) rejected cleanly without evicting 5M
	FakeBuf *b12 = allocFake(12 * M);
	CHECK(pool.put(entryOf(b12), evicted, kMaxEntries, nEv) == PutStatus::kRejected, "oversized rejected");
	EQ(nEv, 0);
	EQ(pool.count, 1);
	freeFake(b12);

	// Pressure drain (keeps pool open!)
	void *drained[kMaxEntries];
	const size_t nd = pool.drain(drained, kMaxEntries, true);
	EQ(nd, 1);
	CHECK(drained[0] == b5, "pressure drain returns b5");
	freeAll(drained, nd);
	CHECK(!pool.closed, "pressure drain must keep pool open");
	EQ(pool.stats.pressureDrains, 1);

	// Pool still usable after pressure drain
	FakeBuf *b2b = allocFake(2 * M);
	CHECK(pool.put(entryOf(b2b), evicted, kMaxEntries, nEv) == PutStatus::kCached, "put after pressure drain");
	const size_t nd2 = pool.closeAndDrain(drained, kMaxEntries);
	EQ(nd2, 1);
	freeAll(drained, nd2);
	EQ(gLiveBufs.load(), 0);
}

static void testFormatStats()
{
	Pool pool;
	pool.stats.hits = 7;
	pool.stats.misses = 2;
	pool.stats.puts = 5;
	pool.stats.prewarmed = 2;
	pool.stats.peakCachedBytes = 63700992ull;
	char buf[512];
	const int n = formatStats(buf, sizeof buf, pool.snapshot(), 22151168ll);
	CHECK(n > 0 && (size_t)n < sizeof buf && strlen(buf) == (size_t)n, "formatStats length mismatch");
	HAS(buf, "closed=0");
	HAS(buf, "active_bytes=22151168");
	HAS(buf, "hits=7");
	HAS(buf, "misses=2");
	HAS(buf, "prewarmed=2");
	HAS(buf, "peak_cached_bytes=63700992");
}

static void testMultithreadedStress()
{
	Pool pool;
	std::mutex mu;
	std::atomic<bool> stopping{false};
	constexpr int kThreads = 6;
	constexpr int kIters = 1500;
	const uint64_t sizes[] = {
		64ull * 1024ull,
		256ull * 1024ull,
		4ull * 1024ull * 1024ull,
		canvasBytes(2880, 1920),
		canvasBytes(3072, 2048),
		canvasBytes(3456, 2304),
		42ull * 1024ull * 1024ull,
	};

	std::vector<std::thread> workers;
	for (int t = 0; t < kThreads; t++) {
		workers.emplace_back([&, t]() {
			uint64_t rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(t + 1) * 0xBF58476D1CE4E5B9ull;
			auto next = [&]() {
				rng ^= rng >> 12;
				rng ^= rng << 25;
				rng ^= rng >> 27;
				return rng * 2685821657736338717ull;
			};
			for (int i = 0; i < kIters; i++) {
				const uint64_t want = sizes[next() % (sizeof(sizes) / sizeof(sizes[0]))];
				Entry e = {};
				bool hit = false;
				{
					std::lock_guard<std::mutex> lk(mu);
					if (pool.closed) break;
					hit = pool.take(want, e);
				}
				if (!hit) {
					if (stopping.load(std::memory_order_acquire)) break;
					FakeBuf *b = allocFake(want);
					e = entryOf(b);
				} else {
					CHECK(e.len >= want && e.len <= maxFitLen(want), "pool returned out-of-range size");
				}
				// Simulate caller zeroing/using memory outside the lock
				memset(e.kva, (int)(i & 0xFF), 64);

				// Occasional pressure drain
				if ((next() & 255) == 0) {
					void *dr[kMaxEntries];
					size_t nd = 0;
					{
						std::lock_guard<std::mutex> lk(mu);
						if (!pool.closed) nd = pool.drain(dr, kMaxEntries, true);
					}
					freeAll(dr, nd);
				}

				void *ev[kMaxEntries];
				size_t nev = 0;
				PutStatus st = PutStatus::kRejected;
				{
					std::lock_guard<std::mutex> lk(mu);
					st = pool.put(e, ev, kMaxEntries, nev);
					CHECK(pool.count <= pool.effectiveMaxEntries(), "count invariant violated");
					CHECK(pool.cachedBytes <= pool.maxBytes, "bytes invariant violated");
				}
				freeAll(ev, nev);
				if (st == PutStatus::kRejected) freeFake(e.handle);
			}
		});
	}

	// Halfway through, simulate stop() racing with active threads
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	stopping.store(true, std::memory_order_release);
	{
		void *dr[kMaxEntries];
		size_t nd = 0;
		{
			std::lock_guard<std::mutex> lk(mu);
			nd = pool.closeAndDrain(dr, kMaxEntries);
		}
		freeAll(dr, nd);
	}

	for (auto &w : workers) w.join();

	// Defensive second closeAndDrain (simulating free() after stop())
	{
		void *dr[kMaxEntries];
		size_t nd = 0;
		{
			std::lock_guard<std::mutex> lk(mu);
			nd = pool.closeAndDrain(dr, kMaxEntries);
		}
		EQ(nd, 0);
	}
	EQ(pool.count, 0);
	EQ(pool.cachedBytes, 0);
	EQ(gLiveBufs.load(), 0);
}

int main()
{
	testAlignAndCanvas();
	testPrewarmPlans();
	testShutdownScenarioAndMatching();
	testBestFitAndEvictionPolicy();
	testFormatStats();
	testMultithreadedStress();
	printf("vram_pool_test: %d checks, %d failures\n", checks, fails);
	return fails ? 1 : 0;
}

// SPDX-License-Identifier: MIT
// dispboost_test: offline check of the display boost lease (xe_slpcboost.h, XeDispLease; docs/design/DESIGN-display-boost.md).
//   1. the streak: one late frame does not boost; the second within a lease length does; misses far apart never do;
//      disp_boost_misses 1 boosts on the first (i915's rule)
//   2. the floor: the ceiling (RP0, or slpc_max) or disp_boost_mhz clamped to it; never below slpc_min; the higher of the
//      display lease and slpc_boost's; the GuC told once, and back to the administrator's floor at the end
//   3. renewal: misses during the lease move its end; it ends a lease length after the last miss; the time boosted
//   4. rate limit: 5 new leases a second, renewals not counted; a new second takes them again
//   5. gates: off, freq_manual, the power-saving profile, a GT that cannot take it: counted, nothing changes
//   6. sleep and switching off end the lease at once (time counted to then); sleep leaves nothing to send
//   7. slpc_max lowered during a lease: the floor follows it at once
//   8. the timer late: a miss after the lease's end but before its timer ran starts a new streak, the old lease's time
//      counted to its end; xeBoostNextNs names the earlier of the two leases' ends
//  dispadapt (16 Nov 2026, the adaptive miss trigger: xeDispAdaptMiss, debug.intelxe.disp_boost_adapt 1; third version
//  after the B580 runs of v1 and v2):
//   9. the rules one by one: the grant at the lowest step and its base; settle; a lone miss (200 ms, no verdict); four
//      misses within 150 ms step up, pairs and triples do not; the epoch verdicts: ineffective against a known base with
//      hold-offs growing to 30 s, one inconclusive verdict with an unknown base and its measuring hold-off that ends at 8
//      misses; sparse misses carry the epoch across leases; effective only with the misses gone (failures forgotten),
//      partial (one step up; with few left on the second such epoch), the top tried once; the step-down only after the step's first verdict; a proven lease started again at once; mode 2,
//      slpc_max, gates, the rate limit
//  10. switch-off, the adaptive trigger off, sleep: the adaptive lease ends at once, the floor goes back
//  11-15. simulated workloads (1 ms ticks; the GT follows the GuC's minimum 10 ms later; misses per second from the
//      clock, the B580 measurements of 16 Nov at 2560x1440 180 Hz; the timer runs at xeBoostNextNs):
//      11. blur like cab12-web (1200: 80 misses/s, 1800: 45, 2000: 30, 2400 and up: none): ~180 fps, never RP0, the
//          clock never back at 1200; the same with a stray pair at 2400 every 3 s: still never RP0
//      11c. the B580 v2 case: 2000 halves the misses (80 -> 40/s, also -> 20/s), 2400 clears them (0.5/s), Poisson, 5
//          seeds each, and evenly spread 20/s (no fast step-up): partial steps up, settles at 2400, >= 178 fps, RP0 rarely
//      12. heavier blur that needs RP0, lighter blur that 2000 fixes: each held at the step it needs;
//          12b: Poisson misses, 5 seeds: blur with 1.5 stray misses/s at 2400 (at most one short measuring hold-off,
//          RP0 under 10% of the 2400 time) and the measured HEVC10 case (4.1 misses/s unboosted, 2.8 boosted, single
//          misses): verdicts reached, hold-offs growing, under 10% of 180 s boosted
//      13. video at 58 misses/s whatever the clock (14 Nov): under 10% boosted (the plain trigger: all of it)
//      14. idle desktop: no misses, no lease; a stray miss every 2.5 s: one 200 ms lease each, nothing held
//      15. the idle-exit lease: its floor and length as before, misses under it start no adaptive lease, and a hold-off
//          does not stop it
// c++ -std=c++17 -Wall -Wextra -I.. -o dispboost_test dispboost_test.cpp && ./dispboost_test
#include <initializer_list>
#include <stdio.h>
#include "xe_slpcboost.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
	printf("\n"); } } while (0)

static constexpr uint64_t s = 1000000000ull, ms = 1000000ull;
static constexpr uint64_t L = 50 * ms;   // debug.intelxe.disp_boost_ms default

// xe_core.cpp boostSync as far as the GuC is concerned: send what is owed.
static uint32_t sync(XeSlpcBoost &b, const XeSlpcBounds &bd, uint64_t now) {
	const uint32_t m = xeBoostToSend(b, bd, now);
	if (m) {
		b.sentMhz = m;
		b.sends++;
	}
	return m;
}
// A booted GT: slpcParams sent the administrator's floor.
static XeSlpcBoost fresh(const XeSlpcBounds &bd) {
	XeSlpcBoost b = {};
	b.sentMhz = xeSlpcUserFloor(bd);
	b.sentMaxMhz = xeSlpcCeiling(bd);
	return b;
}
static XeDispVerdict miss(XeSlpcBoost &b, uint64_t now, uint32_t misses = 2, uint32_t mhz = 0, XeDispGate g = kXeDispGateOk) {
	xeBoostExpire(b, now);   // the glue (dispRun) runs the timer's work first
	return xeDispMiss(b.disp, now, L, misses, mhz, g);
}

// ─── dispadapt ────────────────────────────────────────────────────────────────────────────────────────────────────────
static XeDispAdaptCfg acfg(uint32_t nSteps = 3) {
	XeDispAdaptCfg c = {};
	if (nSteps == 1) {
		c.steps[0] = 2850;
	} else {
		c.steps[0] = 2000;   // what xe_core.cpp dispAdaptCfg gives the B580 with RPe <= slpc_min 1200: (1200+2850)/2, (2000+2850)/2
		c.steps[1] = 2400;
		c.steps[2] = 2850;
	}
	c.nSteps = nSteps;
	c.misses = 1;
	c.pct = 50;
	c.leaseNs = 200 * ms;
	c.sustainNs = 500 * ms;
	c.evalNs = 1000 * ms;
	c.downNs = 1000 * ms;
	c.holdNs = 2000 * ms;
	c.holdMaxNs = 30000 * ms;
	return c;
}
static XeDispVerdict amiss(XeSlpcBoost &b, uint64_t now, const XeDispAdaptCfg &c, XeDispGate g = kXeDispGateOk) {
	xeBoostExpire(b, now);
	return xeDispAdaptMiss(b.disp, now, c, g);
}
// n unboosted misses every gap before *now (held off), so that the next miss starts a lease with a known base (the
// rate over the 3 s before it, per second).
static void preload(XeSlpcBoost &b, uint64_t &now, int n, uint64_t gap, const XeDispAdaptCfg &c) {
	for (int i = 0; i < n; i++) {
		b.disp.a.holdUntilNs = now + 10 * s;
		amiss(b, now, c);
		now += gap;
	}
	b.disp.a.holdUntilNs = 0;
}

// A workload: misses per second at a GT clock.
typedef double (*RateFn)(uint32_t mhz);
static double rateBlur(uint32_t m) { return m >= 2400 ? 0 : m >= 2000 ? 30 : m >= 1800 ? 45 : 80; }
static double rateHeavy(uint32_t m) { return m >= 2850 ? 1 : m >= 2400 ? 25 : m >= 2000 ? 60 : 90; }
static double rateLight(uint32_t m) { return m >= 2000 ? 0 : 60; }
static double rateVideo(uint32_t) { return 58; }
static double rateIdle(uint32_t) { return 0; }
static double rateBlurNoisy(uint32_t m) { return m >= 2400 ? 1.5 : rateBlur(m); }   // a stray miss now and then at 2400
static double rateHevc(uint32_t m) { return m >= 2000 ? 2.8 : 4.1; }   // B580 16 Nov, HEVC10 4K60: 4.1/s off, 2.8/s boosted
// B580 16 Nov night (v2): cab12-web settled at 2000, where its misses were halved, not gone; 2400 clears them
static double rateCabHalf(uint32_t m) { return m >= 2400 ? 0.5 : m >= 2000 ? 40 : 80; }
static double rateCab20(uint32_t m) { return m >= 2400 ? 0.5 : m >= 2000 ? 20 : 80; }   // 2000 at ~160 fps, as seen

// Poisson misses (seeded LCG) instead of evenly spaced ones: simulate(..., seed != 0).
static uint64_t gRng;
static double rnd() {
	gRng = gRng * 6364136223846793005ull + 1442695040888963407ull;
	return (double)(gRng >> 11) / 9007199254740992.0;
}

struct SimOut {
	uint64_t misses, missesAfter1s;        // misses overall, after the first second
	uint64_t floorMs[4];                   // ms with the GuC's minimum at 1200 / step 0 / 1 / 2
	uint64_t lowAfter1s;                   // ms after the first second at the 1200 floor
	double fpsAfter1s;                     // 180 - misses a second (each miss costs a refresh)
};
// secs of a workload, 1 ms ticks. adapt 0: the plain trigger (xeDispMiss, 200 ms lease at RP0) for comparison.
static SimOut simulate(XeSlpcBoost &b, const XeSlpcBounds &bd, RateFn rate, uint64_t t0, uint64_t secs,
                       const XeDispAdaptCfg &c, int adapt = 1, uint64_t seed = 0, uint64_t pairEveryMs = 0) {
	SimOut o = {};
	gRng = seed;
	uint64_t timerAt = 0;
	double phase = 0.5;
	uint32_t hist[16];   // the GuC's minimum over the last 16 ms (the clock follows it 10 ms later)
	for (uint32_t &h : hist) h = b.sentMhz;
	for (uint64_t i = 0; i < secs * 1000; i++) {
		const uint64_t now = t0 + i * ms;
		if (timerAt && now >= timerAt) {   // gBoostCall
			xeBoostExpire(b, now);
			sync(b, bd, now);
			timerAt = xeBoostNextNs(b, bd, now);
		}
		const uint32_t clk = hist[(i + 16 - 10) % 16];
		bool hit;
		if (seed) {
			hit = rnd() < rate(clk) / 1000.0;
		} else {
			phase += rate(clk) / 1000.0;
			hit = phase >= 1.0;
			if (hit) phase -= 1.0;
		}
		if (pairEveryMs && i >= 1000 && clk >= 2400 && (i % pairEveryMs == 0 || i % pairEveryMs == 100)) hit = true;   // a stray pair
		if (hit) {
			o.misses++;
			if (i >= 1000) o.missesAfter1s++;
			xeBoostExpire(b, now);
			if (adapt) xeDispAdaptMiss(b.disp, now, c, kXeDispGateOk);
			else xeDispMiss(b.disp, now, 200 * ms, 1, 0, kXeDispGateOk);
			sync(b, bd, now);
			timerAt = xeBoostNextNs(b, bd, now);
		}
		const uint32_t m = b.sentMhz;
		hist[i % 16] = m;
		const int k = m >= 2850 ? 3 : m >= 2400 ? 2 : m >= 2000 ? 1 : 0;
		o.floorMs[k]++;
		if (i >= 1000 && !k) o.lowAfter1s++;
	}
	o.fpsAfter1s = secs > 1 ? 180.0 - (double)o.missesAfter1s / (double)(secs - 1) : 0;
	return o;
}

static void adaptTests() {
	const XeSlpcBounds def = {400, 2850, 0, 0};
	const XeDispAdaptCfg c = acfg();
	const uint64_t t = 7 * s;

	// 9. the rules
	{   // the grant, settle, a lone miss
		XeSlpcBoost b = fresh(def);
		CHECK(amiss(b, t, c) == kXeDispGranted && b.disp.a.mhz == 2000 && b.disp.a.base == 1, "first miss: lease at step 0, base 1");
		CHECK(sync(b, def, t) == 2000 && !xeDispActive(b.disp, t), "the GuC gets 2000; the plain lease untouched");
		CHECK(xeBoostNextNs(b, def, t) == t + 200 * ms, "a lone miss: ends after disp_boost_ms");
		CHECK(amiss(b, t + 10 * ms, c) == kXeDispRenewed && b.disp.a.settling == 1 && !b.disp.a.epochMisses,
			"a miss in the settle time: not judged");
		CHECK(b.disp.a.untilNs == t + 10 * ms + 500 * ms, "a second miss: a stream, sustain_ms");
		XeSlpcBoost l = fresh(def);
		amiss(l, t, c);
		CHECK(xeBoostExpire(l, t + 200 * ms) && !l.disp.a.mhz && xeDispAdaptBoostedNs(l.disp.a, t + s) == 200 * ms,
			"a lone miss: 200 ms");
		CHECK(!l.disp.a.effective && !l.disp.a.partial && !l.disp.a.ineffective && !l.disp.a.inconclusive, "and no verdict");
	}
	{   // fast step up: four judged misses within 150 ms; pairs and triples do not
		XeSlpcBoost b = fresh(def);
		amiss(b, t, c);
		CHECK(amiss(b, t + 30 * ms, c) == kXeDispRenewed && amiss(b, t + 60 * ms, c) == kXeDispRenewed &&
			amiss(b, t + 90 * ms, c) == kXeDispRenewed && !b.disp.a.step, "three: no step");
		CHECK(amiss(b, t + 120 * ms, c) == kXeDispStepUp && b.disp.a.mhz == 2400 && sync(b, def, t + 120 * ms) == 2400,
			"the fourth within 150 ms: 2400");
		CHECK(xeBoostNextNs(b, def, t + 120 * ms) == t + 120 * ms + 20 * ms + 1000 * ms &&
			b.disp.a.downAtNs == t + 1140 * ms, "the timer: the epoch's end; the step-down not before it");
		XeSlpcBoost p = fresh(def);
		amiss(p, t, c);
		const uint64_t pairs[] = {30, 60, 400, 430, 800, 830, 900, 1230, 1260};
		for (uint64_t x : pairs) amiss(p, t + x * ms, c);
		CHECK(!p.disp.a.step && !p.disp.a.stepUps, "pairs and a triple: no step up");
	}
	{   // epoch verdicts: ineffective against a known base, hold-offs growing to 30 s, the quiet reset
		XeSlpcBoost b = fresh(def);
		const XeDispAdaptCfg one = acfg(1);   // the top only, so that the steps do not enter
		uint64_t now = t;
		preload(b, now, 15, 200 * ms, one);   // 16 in 3 s with the one that starts it: base 5
		CHECK(amiss(b, now, one) == kXeDispGranted && b.disp.a.base == 5 && xeDispAdaptThr(b.disp.a) == 2,
			"base 5, thr 2 (a small base: 25%%) (%u)", b.disp.a.base);
		for (int i = 0; i < 8 && !b.disp.a.ineffective; i++) {   // the same rate under the lease
			now += 300 * ms;
			amiss(b, now, one);
		}
		CHECK(b.disp.a.ineffective == 1 && !b.disp.a.inconclusive && b.disp.a.holdFails == 1 && !b.disp.a.mhz,
			"misses on at the same rate: ineffective after one epoch");
		CHECK(b.disp.a.holdUntilNs - b.disp.a.holdStartNs == 2000 * ms && xeBoostEffectiveMin(b, def, now) == 1200,
			"2 s hold-off, floor back");
		const uint64_t h[] = {4000, 8000, 16000, 30000, 30000};
		for (uint64_t want : h) {
			const uint64_t n0 = b.disp.a.ineffective;
			for (int i = 0; i < 200 && b.disp.a.ineffective == n0; i++) {
				now += 300 * ms;
				amiss(b, now, one);
			}
			CHECK(b.disp.a.ineffective == n0 + 1 && b.disp.a.holdUntilNs - b.disp.a.holdStartNs == want * ms, "hold-off %llu ms",
				(unsigned long long)want);
		}
		CHECK(!b.disp.a.inconclusive && !b.disp.a.effective, "never effective, never inconclusive (base known)");
		now = b.disp.a.lastMissNs + kXeDispQuietNs + 1 * ms;
		CHECK(amiss(b, now, one) == kXeDispGranted && b.disp.a.quietResets == 1 && b.disp.a.holdFails == 0,
			"5 s quiet: the hold-off forgotten, a new lease");
	}
	{   // an unknown base: one inconclusive verdict, a measuring hold-off that ends at 8 misses
		XeSlpcBoost u = fresh(def);
		const XeDispAdaptCfg one = acfg(1);
		uint64_t now = t;
		amiss(u, now, one);
		for (int i = 0; i < 8 && !u.disp.a.inconclusive; i++) {
			now += 300 * ms;
			amiss(u, now, one);
		}
		CHECK(u.disp.a.inconclusive == 1 && !u.disp.a.ineffective && !u.disp.a.holdFails && u.disp.a.measuring &&
			u.disp.a.holdUntilNs - u.disp.a.holdStartNs == 1000 * ms, "unknown base: inconclusive, up to 1 s, no failure");
		const uint64_t h0 = u.disp.a.holdStartNs;
		XeDispVerdict v = kXeDispHeldOff;
		int n = 0;
		for (now = h0 + 10 * ms; v == kXeDispHeldOff && n < 20; now += 10 * ms, n++) v = amiss(u, now, one);
		CHECK(v == kXeDispGranted && (n == 7 || n == 8) && u.disp.a.base >= 100 && u.disp.a.base <= 114,
			"8 misses in 70-80 ms end it: base 100-114 a second (%d, %u)", n, u.disp.a.base);
		u.disp.a.holdUntilNs = 0;
	}
	{   // sparse misses: leases end between them, a carried epoch goes on
		XeSlpcBoost b = fresh(def);
		const XeDispAdaptCfg one = acfg(1);
		uint64_t now = t;
		amiss(b, now, one);
		now += 450 * ms;
		xeBoostExpire(b, now - 1 * ms);
		CHECK(!b.disp.a.mhz && amiss(b, now, one) == kXeDispGranted && b.disp.a.carried == 1 && b.disp.a.epochAcc == 180 * ms,
			"a miss 250 ms after the lone lease ended: carried, its 180 ms of epoch kept");
		for (int i = 0; i < 30 && !b.disp.a.inconclusive && !b.disp.a.ineffective; i++) {
			now += 450 * ms;
			amiss(b, now, one);
		}
		CHECK(b.disp.a.inconclusive + b.disp.a.ineffective == 1, "a verdict");
	}
	{   // effective, partial, trying the top
		XeSlpcBoost e = fresh(def);
		uint64_t now = t;
		preload(e, now, 39, 76 * ms, c);   // 40 in 3 s: base 13
		e.disp.a.holdFails = 3;
		CHECK(amiss(e, now, c) == kXeDispGranted && e.disp.a.base == 13, "base 13 (%u)", e.disp.a.base);
		amiss(e, now + 100 * ms, c);   // a stream: sustain_ms
		amiss(e, now + 450 * ms, c);
		amiss(e, now + 800 * ms, c);
		xeBoostExpire(e, now + 1020 * ms);
		CHECK(e.disp.a.effective == 1 && e.disp.a.proven && e.disp.a.holdFails == 0 && e.disp.a.mhz == 2000,
			"three misses in the epoch against 13: effective, failures forgotten, stays at 2000");
		XeSlpcBoost q = fresh(def);
		now = t;
		preload(q, now, 74, 40 * ms, c);   // base 25: thr 13, cleared at 3
		CHECK(amiss(q, now, c) == kXeDispGranted && q.disp.a.base == 25, "base 25 (%u)", q.disp.a.base);
		for (int i = 0; i < 7; i++) amiss(q, now + 100 * ms + (uint64_t)i * 130 * ms, c);   // 7 against 25: partial
		xeBoostExpire(q, now + 1020 * ms);
		CHECK(q.disp.a.partial == 1 && q.disp.a.step == 1 && q.disp.a.proven, "partial, 7 left: proven, one step up");
		XeSlpcBoost n2 = fresh(def);
		now = t;
		preload(n2, now, 74, 40 * ms, c);
		amiss(n2, now, c);
		for (int i = 0; i < 5; i++) amiss(n2, now + 100 * ms + (uint64_t)i * 180 * ms, c);   // 5 left (<= 2x cleared)
		xeBoostExpire(n2, now + 1020 * ms);
		CHECK(n2.disp.a.partial == 1 && n2.disp.a.step == 0 && n2.disp.a.nearUp, "partial, 5 left: wait one more epoch");
		for (int i = 0; i < 5; i++) amiss(n2, now + 1100 * ms + (uint64_t)i * 180 * ms, c);
		xeBoostExpire(n2, now + 2020 * ms);
		CHECK(n2.disp.a.partial == 2 && n2.disp.a.step == 1, "the second such epoch: one step up");
		XeSlpcBoost tt = fresh(def);
		now = t;
		amiss(tt, now, c);
		for (int i = 1; i <= 9; i++) amiss(tt, now + (uint64_t)i * 110 * ms, c);   // 9 in the epoch, never 4 in 150 ms
		xeBoostExpire(tt, now + 1020 * ms);
		CHECK(tt.disp.a.tops == 1 && tt.disp.a.step == 2 && tt.disp.a.mhz == 2850 && !tt.disp.a.inconclusive,
			"much missed below the top: the top once, before any hold-off");
	}
	{   // the step-down after the first verdict, the end at the lowest step, a proven lease started again at once
		XeSlpcBoost b = fresh(def);
		const uint64_t x[] = {0, 30, 40, 50};
		for (uint64_t y : x) amiss(b, t + y * ms, c);
		CHECK(amiss(b, t + 60 * ms, c) == kXeDispStepUp && b.disp.a.step == 1 && b.disp.a.downAtNs == t + 1080 * ms,
			"step 1 at 60 ms, step-down at its epoch's end");
		sync(b, def, t + 60 * ms);
		CHECK(xeBoostExpire(b, t + 1080 * ms) && b.disp.a.effective == 1 && b.disp.a.proven && b.disp.a.step == 0 &&
			b.disp.a.stepDowns == 1 && sync(b, def, t + 1080 * ms) == 2000, "proven at 2400 (no miss), then stepped down");
		const uint64_t end = b.disp.a.untilNs;
		CHECK(end == t + 1080 * ms + 500 * ms, "the end sustain_ms after the step-down");
		CHECK(xeBoostExpire(b, end) && !b.disp.a.mhz && b.disp.a.expiries == 1, "ended");
		CHECK(amiss(b, end + 20 * ms, c) == kXeDispGranted && b.disp.a.carried == 1 && b.disp.a.proven &&
			b.disp.a.shift[0] == 1 && b.disp.a.untilNs == end + 20 * ms + 1000 * ms, "started again at once: proven, 1 s");
	}
	{   // mode 2: the top only; floors clamped to slpc_max; gates; the rate limit
		XeSlpcBoost b = fresh(def);
		amiss(b, t, acfg(1));
		CHECK(sync(b, def, t) == 2850 && b.disp.a.step == 0, "one step: the top at once");
		const XeSlpcBounds capped = {400, 2850, 0, 2400};
		XeSlpcBoost k = fresh(capped);
		for (uint64_t y = 0; y <= 300; y += 10) amiss(k, t + y * ms, c);
		CHECK(k.disp.a.step == 2 && xeBoostEffectiveMin(k, capped, t + 300 * ms) == 2400, "never above slpc_max");
		XeSlpcBoost g = fresh(def);
		CHECK(amiss(g, t, c, kXeDispGateManual) == kXeDispIgnored && !g.disp.a.grants && g.disp.manual == 1, "gates as before");
		XeSlpcBoost r = fresh(def);
		XeDispAdaptCfg shortc = acfg();
		shortc.leaseNs = 50 * ms;
		uint64_t now = t;
		for (int i = 0; i < 5; i++) {
			CHECK(amiss(r, now, shortc) == kXeDispGranted, "lease %d", i);
			now += 51 * ms;
			xeBoostExpire(r, now);
			r.disp.a.endNs = 0;   // as if long ago (no carry)
			now += 20 * ms;
		}
		CHECK(now < t + s && amiss(r, now, shortc) == kXeDispRateLimited, "the sixth in a second refused");
	}
	// 10.
	{
		XeSlpcBoost b = fresh(def);
		amiss(b, t, c);
		sync(b, def, t);
		CHECK(xeDispSwitchOff(b.disp, t + 50 * ms) && !b.disp.a.mhz && b.disp.a.knobEnds == 1 && sync(b, def, t + 50 * ms) == 1200,
			"disp_boost 0: the adaptive lease ends");
		XeSlpcBoost o = fresh(def);
		amiss(o, t, c);
		sync(o, def, t);
		o.disp.a.holdUntilNs = t + 9 * s;
		CHECK(xeDispAdaptOff(o.disp, t + 60 * ms) && !o.disp.a.mhz && !o.disp.a.holdUntilNs && sync(o, def, t + 60 * ms) == 1200,
			"adaptive off: lease and hold-off gone");
		XeSlpcBoost z = fresh(def);
		amiss(z, t, c);
		xeBoostSleep(z, t + 70 * ms);
		CHECK(!z.disp.a.mhz && z.disp.a.sleepEnds == 1 && xeDispAdaptBoostedNs(z.disp.a, t + s) == 70 * ms &&
			xeBoostNextNs(z, def, t + 71 * ms) == 0, "sleep ends it");
	}
	// 11. blur like cab12-web; 11b the same with a stray pair at 2400 every 3 s
	{
		XeSlpcBoost b = fresh(def);
		const SimOut o = simulate(b, def, rateBlur, t, 20, c);
		const XeDispAdapt &a = b.disp.a;
		printf("  blur 20 s: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, grants %llu stepups %llu stepdowns %llu "
			"downfails %llu shift %u/%u/%u effective %llu partial %llu ineffective %llu\n", o.fpsAfter1s,
			(unsigned long long)o.floorMs[0], (unsigned long long)o.floorMs[1], (unsigned long long)o.floorMs[2],
			(unsigned long long)o.floorMs[3], (unsigned long long)a.grants, (unsigned long long)a.stepUps,
			(unsigned long long)a.stepDowns, (unsigned long long)a.downFails, a.shift[0], a.shift[1], a.shift[2],
			(unsigned long long)a.effective, (unsigned long long)a.partial, (unsigned long long)a.ineffective);
		CHECK(o.fpsAfter1s >= 179.0, "blur: ~180 fps after the first second (%.1f)", o.fpsAfter1s);
		CHECK(o.lowAfter1s == 0, "sustained: the floor never back at 1200 (%llu ms)", (unsigned long long)o.lowAfter1s);
		CHECK(o.floorMs[3] == 0 && o.floorMs[2] > 15000, "2400, never RP0");
		CHECK(!a.ineffective && !a.inconclusive && !a.held && a.effective >= 10, "effective, no hold-off");
		XeSlpcBoost p = fresh(def);
		const SimOut q = simulate(p, def, rateBlur, t, 20, c, 0);
		printf("  blur, plain trigger: %.1f fps, floor ms 1200/2850 %llu/%llu\n", q.fpsAfter1s,
			(unsigned long long)q.floorMs[0], (unsigned long long)q.floorMs[3]);
		CHECK(o.floorMs[3] < q.floorMs[3] && o.fpsAfter1s > q.fpsAfter1s, "better than the plain trigger, at a lower clock");

		XeSlpcBoost s2 = fresh(def);
		const SimOut r = simulate(s2, def, rateBlur, t, 30, c, 1, 0, 3000);
		printf("  blur + a stray pair at 2400 every 3 s, 30 s: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu\n",
			r.fpsAfter1s, (unsigned long long)r.floorMs[0], (unsigned long long)r.floorMs[1],
			(unsigned long long)r.floorMs[2], (unsigned long long)r.floorMs[3]);
		CHECK(r.floorMs[3] == 0 && r.fpsAfter1s >= 178.5 && !s2.disp.a.ineffective, "stray pairs: stays at 2400 (%.1f fps)",
			r.fpsAfter1s);
	}
	// 11c. the measured v2 case: 2000 halves the misses (80/s -> 40/s; also -> 20/s), 2400 clears them (0.5/s); Poisson
	for (int k = 0; k < 2; k++)
		for (uint64_t seed = 1; seed <= 5; seed++) {
			XeSlpcBoost b = fresh(def);
			const SimOut o = simulate(b, def, k ? rateCab20 : rateCabHalf, t, 30, c, 1, seed);
			const XeDispAdapt &a = b.disp.a;
			printf("  cab12 v2 case (2000: %s/s) seed %llu: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, "
				"eff/partial/ineff/inconcl %llu/%llu/%llu/%llu\n", k ? "20" : "40", (unsigned long long)seed, o.fpsAfter1s,
				(unsigned long long)o.floorMs[0], (unsigned long long)o.floorMs[1], (unsigned long long)o.floorMs[2],
				(unsigned long long)o.floorMs[3], (unsigned long long)a.effective, (unsigned long long)a.partial,
				(unsigned long long)a.ineffective, (unsigned long long)a.inconclusive);
			CHECK(o.fpsAfter1s >= 178.0 && o.floorMs[2] > 25000 && o.floorMs[3] * 10 < o.floorMs[2] && !a.ineffective,
				"cab12 v2 case %d/%llu: settles at 2400, >= 178 fps, RP0 rarely (%.1f fps)", k, (unsigned long long)seed,
				o.fpsAfter1s);
		}
	{   // the same without the fast step-up: misses at 2000 spread evenly at 20/s (never four in 150 ms)
		XeSlpcBoost b = fresh(def);
		const SimOut o = simulate(b, def, rateCab20, t, 30, c);
		printf("  cab12 v2 case, even 20/s at 2000: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, partial %llu "
			"tops %llu\n", o.fpsAfter1s, (unsigned long long)o.floorMs[0], (unsigned long long)o.floorMs[1],
			(unsigned long long)o.floorMs[2], (unsigned long long)o.floorMs[3], (unsigned long long)b.disp.a.partial,
			(unsigned long long)b.disp.a.tops);
		CHECK(o.fpsAfter1s >= 178.0 && o.floorMs[2] > 25000 && b.disp.a.partial + b.disp.a.tops >= 1 &&
			o.floorMs[3] * 10 < o.floorMs[2], "the verdict steps it up, settles at 2400 (%.1f fps)", o.fpsAfter1s);
	}
	// 12.
	{
		XeSlpcBoost h = fresh(def);
		const SimOut o = simulate(h, def, rateHeavy, t, 20, c);
		printf("  heavy blur 20 s: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, ineffective %llu\n",
			o.fpsAfter1s, (unsigned long long)o.floorMs[0], (unsigned long long)o.floorMs[1],
			(unsigned long long)o.floorMs[2], (unsigned long long)o.floorMs[3], (unsigned long long)h.disp.a.ineffective);
		CHECK(o.floorMs[3] > 17000 && !h.disp.a.ineffective && h.disp.a.held < 20 && o.fpsAfter1s >= 176.5,
			"heavy blur: held at RP0 (%.1f fps)", o.fpsAfter1s);
		XeSlpcBoost l = fresh(def);
		const SimOut q = simulate(l, def, rateLight, t, 20, c);
		printf("  light blur 20 s: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, grants %llu carried %llu "
			"inconclusive %llu\n", q.fpsAfter1s, (unsigned long long)q.floorMs[0], (unsigned long long)q.floorMs[1],
			(unsigned long long)q.floorMs[2], (unsigned long long)q.floorMs[3], (unsigned long long)l.disp.a.grants,
			(unsigned long long)l.disp.a.carried, (unsigned long long)l.disp.a.inconclusive);
		CHECK(!q.floorMs[2] && !q.floorMs[3] && q.fpsAfter1s >= 179.0 && !l.disp.a.ineffective, "light blur: 2000 only (%.1f fps)",
			q.fpsAfter1s);
	}
	// 12b. Poisson misses (5 seeds): blur with 1.5 stray misses/s at 2400; the measured HEVC10 case
	for (uint64_t seed = 1; seed <= 5; seed++) {
		XeSlpcBoost b = fresh(def);
		const SimOut o = simulate(b, def, rateBlurNoisy, t, 30, c, 1, seed);
		const XeDispAdapt &a = b.disp.a;
		printf("  noisy blur seed %llu: %.1f fps, floor ms 1200/2000/2400/2850 %llu/%llu/%llu/%llu, ineffective %llu "
			"inconclusive %llu held %llu\n", (unsigned long long)seed, o.fpsAfter1s, (unsigned long long)o.floorMs[0],
			(unsigned long long)o.floorMs[1], (unsigned long long)o.floorMs[2], (unsigned long long)o.floorMs[3],
			(unsigned long long)a.ineffective, (unsigned long long)a.inconclusive, (unsigned long long)a.held);
		CHECK(o.fpsAfter1s >= 176.5 && !a.ineffective && a.inconclusive <= 1 && a.held < 20, "noisy blur %llu: sustained, at most one short measuring hold-off (%.1f fps)",
			(unsigned long long)seed, o.fpsAfter1s);
		CHECK(o.floorMs[3] * 10 < o.floorMs[2], "noisy blur %llu: under 10%% of the 2400 time at RP0", (unsigned long long)seed);

		XeSlpcBoost v = fresh(def);
		const SimOut q = simulate(v, def, rateHevc, t, 180, c, 1, seed);
		const uint64_t boosted = q.floorMs[1] + q.floorMs[2] + q.floorMs[3];
		printf("  HEVC10-like seed %llu (4.1 misses/s, 2.8 boosted), 180 s: boosted %llu ms (%.1f%%), misses %llu, "
			"verdicts eff/partial/ineff/inconcl %llu/%llu/%llu/%llu holdfails %u\n", (unsigned long long)seed,
			(unsigned long long)boosted, boosted / 1800.0, (unsigned long long)q.misses,
			(unsigned long long)v.disp.a.effective, (unsigned long long)v.disp.a.partial,
			(unsigned long long)v.disp.a.ineffective, (unsigned long long)v.disp.a.inconclusive, v.disp.a.holdFails);
		CHECK(boosted < 27000 && v.disp.a.ineffective >= 4 && v.disp.a.holdFails >= 4,
			"HEVC10-like %llu: verdicts reached, under 15%% boosted (%llu ms)", (unsigned long long)seed,
			(unsigned long long)boosted);
	}
	{
		XeSlpcBoost p = fresh(def);
		const SimOut q = simulate(p, def, rateHevc, t, 180, c, 0, 1);
		printf("  HEVC10-like, plain trigger: boosted %llu ms of 180000\n",
			(unsigned long long)(q.floorMs[1] + q.floorMs[2] + q.floorMs[3]));
	}
	// 13. video, 58 misses/s whatever the clock (14 Nov)
	{
		XeSlpcBoost v = fresh(def);
		const SimOut o = simulate(v, def, rateVideo, t, 60, c);
		const XeDispAdapt &a = v.disp.a;
		const uint64_t boosted = o.floorMs[1] + o.floorMs[2] + o.floorMs[3];
		printf("  video 58/s 60 s: boosted %llu ms (2000/2400/2850 %llu/%llu/%llu), grants %llu inconclusive %llu "
			"ineffective %llu held %llu holdfails %u hold_total %llu ms\n", (unsigned long long)boosted,
			(unsigned long long)o.floorMs[1], (unsigned long long)o.floorMs[2], (unsigned long long)o.floorMs[3],
			(unsigned long long)a.grants, (unsigned long long)a.inconclusive, (unsigned long long)a.ineffective,
			(unsigned long long)a.held, a.holdFails, (unsigned long long)(a.holdTotalNs / ms));
		CHECK(boosted < 6000 && a.ineffective >= 4 && a.holdFails >= 4 && a.held > o.misses * 8 / 10,
			"video: under 10%% of 60 s boosted (%llu ms), hold-offs grow", (unsigned long long)boosted);
		XeSlpcBoost p = fresh(def);
		const SimOut q = simulate(p, def, rateVideo, t, 60, c, 0);
		CHECK(q.floorMs[3] > 59000, "the plain trigger: boosted all the time (the 14 Nov measurement)");
	}
	// 14. idle desktop
	{
		XeSlpcBoost b = fresh(def);
		const SimOut o = simulate(b, def, rateIdle, t, 10, c);
		CHECK(!o.misses && !b.disp.a.grants && o.floorMs[0] == 10000 && !b.sends, "idle: no misses, no lease, nothing sent");
		XeSlpcBoost r = fresh(def);
		uint64_t now = t;
		uint32_t n = 0;
		for (; now < t + 30 * s; now += 2500 * ms, n++) {   // a stray miss every 2.5 s
			amiss(r, now, c);
			sync(r, def, now);
		}
		xeBoostExpire(r, now);
		CHECK(r.disp.a.grants == n && !r.disp.a.held && !r.disp.a.ineffective && !r.disp.a.effective &&
			xeDispAdaptBoostedNs(r.disp.a, now) == n * 200 * ms, "stray misses: %u leases of 200 ms at 2000, nothing held", n);
	}
	// 15. the idle-exit lease
	{
		XeSlpcBoost b = fresh(def);
		CHECK(xeDispMiss(b.disp, t, 400 * ms, 1, 0, kXeDispGateOk) == kXeDispGranted && sync(b, def, t) == 2850,
			"idle exit: RP0 for 400 ms");
		for (uint64_t i = 1; i < 40; i++)
			CHECK(amiss(b, t + i * 10 * ms, c) == kXeDispIdleLease, "a miss under it (%llu)", (unsigned long long)i);
		CHECK(!b.disp.a.grants && b.disp.a.idleMisses == 39 && !b.disp.renewals && b.disp.untilNs == t + 400 * ms,
			"no adaptive lease, the idle lease not renewed");
		CHECK(xeBoostNextNs(b, def, t + 395 * ms) == t + 400 * ms && xeBoostExpire(b, t + 400 * ms) &&
			sync(b, def, t + 400 * ms) == 1200, "it ends at 400 ms as before");
		CHECK(amiss(b, t + 410 * ms, c) == kXeDispGranted && sync(b, def, t + 410 * ms) == 2000, "then the adaptive trigger");
		XeSlpcBoost h = fresh(def);
		h.disp.a.holdUntilNs = t + 30 * s;
		CHECK(amiss(h, t, c) == kXeDispHeldOff, "held off");
		CHECK(xeDispMiss(h.disp, t + 1 * ms, 400 * ms, 1, 0, kXeDispGateOk) == kXeDispGranted && sync(h, def, t + 1 * ms) == 2850,
			"the idle exit still boosts");
	}
}

static void mtlSwapBursts() {
	const XeSlpcBounds bounds = {800, 2200, 800, 0};
	auto c = acfg();
	c.mtl = true; c.misses = 2;
	c.steps[0] = 1500; c.steps[1] = 1850; c.steps[2] = 2200;
	const uint64_t t = 10 * s, frame = s / 120;
	auto swap = [&](XeSlpcBoost &b, uint64_t at) {
		xeDispSwap(b, c, kXeDispGateOk, at, 120, 45, 800, 0, 0);
		xeBoostExpire(b, at);
		sync(b, bounds, at);
	};
	{
		// Reproduce the collapse without seeding controller state. A stream
		// of frequency-insensitive stalls exhausts the one-shot escape and
		// drives the reactive trigger into its longest hold. Then switch to
		// a 120 Hz workload that fits at step 0, allowing two frames to ramp.
		auto stalled = fresh(bounds);
		uint64_t at = t;
		for (; at < t + 90 * s && stalled.disp.a.holdFails < 5; at += s / 58) {
			swap(stalled, at);
			amiss(stalled, at + ms, c);
		}
		const auto &a = stalled.disp.a;
		CHECK(a.escaped && a.holdFails == 5 && a.holdUntilNs > at + 29 * s, "reached 30 s hold after real verdicts");
		at += 250 * ms; // short lull, well below the 5 s history reset
		auto run = [&](bool deliverSwaps) {
			auto b = stalled;
			uint32_t clock[2] = {800, 800};
			for (unsigned i = 0; i < 120; ++i) {
				const auto begin = at + i * frame;
				if (deliverSwaps) swap(b, begin); // legacy hold dropped every hint
				else { xeBoostExpire(b, begin); sync(b, bounds, begin); }
				if (clock[i % 2] < 1500) amiss(b, begin + frame - 1, c);
				clock[i % 2] = b.sentMhz;
			}
			return b.disp.a.held - a.held;
		};
		const auto old = run(false), current = run(true);
		printf("  MTL stall -> 120 Hz transition, simulated held misses %llu -> %llu\n",
		       (unsigned long long)old, (unsigned long long)current);
		CHECK(old == 120 && current == 2, "protect the new workload even after the reactive escape was spent");
	}
	{
		// An actual failed epoch at the top, after the single reactive escape
		// has been spent. Formerly this suppressed even the next swap wake.
		auto b = fresh(bounds);
		auto &a = b.disp.a;
		a.cfg = c; a.holdFails = 4; a.measured = a.escaped = true;
		a.base = 20; a.epochMisses = 15; a.epochAcc = c.evalNs;
		a.step = 2; a.mhz = c.steps[2]; a.lastMissNs = t;
		CHECK(xeDispAdaptJudge(a, t) == kXeDispJudgeEnded && a.holdUntilNs == t + 30 * s, "30 s reactive backoff");
		XeDispEvents events = {}, misses = {};
		uint64_t lastEnter = 0, tick = 0;
		unsigned protectedFrames = 0, wakes = 0;
		auto drain = [&](uint64_t at) {
			xeDispDrainTimed(events, misses, [&](uint64_t when, bool hint) {
				CHECK(hint, "burst contained no misses");
				xeDispSwap(b, c, kXeDispGateOk, when, 120, 45, 800, 0, 0);
			});
			xeBoostExpire(b, at); sync(b, bounds, at);
			tick = xeBoostNextNs(b, bounds, at);
		};
		for (unsigned i = 0; i < 120; ++i) {
			const uint64_t at = t + 200 * ms + i * frame;
			CHECK(events.push([&] { return at; }) == at, "timestamp preserved");
			const bool wake = at - lastEnter >= xeSwapBatchNs(120);
			if (wake || (tick && at >= tick)) {
				if (wake) { lastEnter = at; ++wakes; }
				drain(at);
			}
			if (b.sentMhz >= 1500) ++protectedFrames;
			if (i == 0) CHECK(b.sentMhz == 1850, "wake before any new miss");
		}
		const auto tail = t + 200 * ms + 119 * frame;
		drain(tail);
		printf("  MTL 120 Hz during 30 s hold: %u/120 frames >=1500 MHz, %u swap worker wakes\n", protectedFrames, wakes);
		CHECK(protectedFrames == 120 && wakes == 30 && !events.pending() && !events.dropped, "coalesced cadence");
		CHECK(b.disp.swap.bursts == 1 && b.sentMhz == 1500 && a.holdUntilNs == t + 30 * s &&
		      !a.grants && !b.disp.misses, "interactive floor independent of the reactive trigger");
		CHECK(xeBoostEffectiveMin(b, bounds, tail + 119 * ms) == 1500 &&
		      xeBoostNextNs(b, bounds, tail) == tail + 120 * ms, "last real swap covers short sleeps");
		CHECK(xeBoostExpire(b, tail + 120 * ms) && sync(b, bounds, tail + 120 * ms) == 800 &&
		      !xeBoostNextNs(b, bounds, tail + 120 * ms), "quiet ends hold with no polling");
		CHECK(xeDispHoldElapsedNs(a, t + 2 * s) == 2 * s && a.holdTotalNs == 30 * s, "elapsed versus scheduled hold");
		xeDispAdaptOff(b.disp, t + 3 * s);
		CHECK(xeDispHoldElapsedNs(a, t + 40 * s) == 3 * s, "early cancellation never charges the unused 27 s");
	}
	{
		// The timer can win the race with the display worker. The miss must
		// still land between its two swaps, including at a ring wrap.
		XeDispEvents swaps{}, misses{};
		swaps.head = swaps.tail = ~0u;
		swaps.push([&] { return t; });
		misses.push([&] { return t + ms; });
		swaps.push([&] { return t + 2 * ms; });
		misses.push([&] { return t + 2 * ms; });
		const uint64_t expect[] = {t, t + ms, t + 2 * ms, t + 2 * ms};
		unsigned n = 0;
		xeDispDrainTimed(swaps, misses, [&](uint64_t at, bool hint) {
			CHECK(n < 4 && at == expect[n] && hint == !(n & 1), "ordered sample %u", n);
			++n;
		});
		CHECK(n == 4 && !swaps.pending() && !misses.pending(), "all events consumed exactly once");
		for (unsigned i = 0; i < 32; ++i) swaps.push([&] { return t + i; });
		swaps.discard();
		CHECK(!swaps.pending() && swaps.push([&] { return t + s; }) == t + s && !swaps.dropped,
		      "a full stale queue cannot drop the first post-wake swap");
	}
	{
		auto b = fresh(bounds);
		for (unsigned i = 0; i < 9; ++i) swap(b, t + i * frame);
		const auto last = t + 8 * frame;
		CHECK(b.sentMhz == 1500 && b.disp.swap.bursts == 1, "rapid swaps sustain the first step");
		CHECK(amiss(b, last + ms, c) == kXeDispStreak, "pressure before reactive grant");
		swap(b, last + frame);
		CHECK(b.sentMhz == 1850 && !b.disp.a.grants, "recent pressure lifts the estimate before a second miss");
		swap(b, last + 80 * ms);
		CHECK(b.sentMhz == 1850, "short producer pause retains the estimate");
		CHECK(xeBoostNextNs(b, bounds, last + 80 * ms) == last + frame + 120 * ms, "slow swaps cannot extend hot tail");
		xeBoostExpire(b, last + frame + 120 * ms);
		CHECK(sync(b, bounds, last + frame + 120 * ms) == 800, "estimate decays while sparse swaps continue");
	}
	{
		auto b = fresh(bounds);
		for (unsigned i = 0; i < 18; ++i) {
			swap(b, t + i * frame);
			amiss(b, t + i * frame + ms, c);
		}
		CHECK(b.disp.a.step == 2, "sustained heavy GPU work reaches the top");
		const auto end = t + 17 * frame + 120 * ms;
		xeBoostExpire(b, end); sync(b, bounds, end);
		CHECK(!b.disp.a.mhz && b.sentMhz == 800 && !xeBoostNextNs(b, bounds, end), "no multi-second step-down after idle");
	}
	for (unsigned hz : {24u, 30u, 60u}) {
		auto b = fresh(bounds);
		for (unsigned i = 0; i < hz; ++i) swap(b, t + i * s / hz);
		CHECK(b.sentMhz == 800 && !b.disp.swap.bursts && b.disp.swap.starts == 1, "%u Hz only wakes once", hz);
	}
	{
		auto b = fresh(bounds);
		for (unsigned i = 0; i < 9; ++i) xeDispSwap(b, c, kXeDispGateOk, t + i * frame, 120, 45, 800, 975, 1600);
		CHECK(xeBoostEffectiveMin(b, bounds, t + 9 * frame) == 975, "explicit floor disables auto estimate");
		for (unsigned i = 9; i < 15; ++i) swap(b, t + i * frame);
		CHECK(xeBoostEffectiveMin(b, {800, 2200, 800, 1150}, t + 15 * frame) == 1150, "SLPC ceiling wins");
		xeDispSwap(b, c, kXeDispGateOk, t + 15 * frame, 120, 45, 800, 975, 1600);
		CHECK(xeBoostEffectiveMin(b, bounds, t + 15 * frame) == 975, "override replaces an active estimate");
		xeBoostSleep(b, t + 15 * frame);
		CHECK(!b.disp.swap.burstUntilNs && !b.disp.swap.lastNs && !b.disp.swap.rapid, "sleep clears cadence");
		for (auto gate : {kXeDispGateOff, kXeDispGateManual, kXeDispGatePowerSaving, kXeDispGateNotReady}) {
			swap(b, t); xeDispSwap(b, c, gate, t + ms, 120, 45, 800, 0, 0);
			CHECK(!b.disp.swap.untilNs, "gate %d prevents interactive boost", gate);
		}
		c.mtl = false;
		for (unsigned i = 0; i < 120; ++i) swap(b, t + i * frame);
		CHECK(!b.disp.swap.untilNs && xeBoostEffectiveMin(b, bounds, t + s) == 800, "BMG ignores the MTL estimator");
	}
	{
		auto b = fresh(bounds);
		CHECK(xeDispMiss(b.disp, t, 400 * ms, 1, 0, kXeDispGateOk, true) == kXeDispGranted &&
		      !b.disp.misses && !b.disp.a.lastMissNs, "legacy MTL idle wake is not a producer miss");
	}
}

static void mtlPolicy() {
	for (int mode = 0; mode < 2; ++mode) {
		XeSlpcBoost active = {};
		auto &lease = active.disp;
		auto cfg = acfg(1);
		cfg.mtl = true;
		const uint64_t at = 300 * ms;
		xeDispAdaptMiss(lease, at, cfg, kXeDispGateOk);
		xeDispMiss(lease, at, 400 * ms, 1, 0, kXeDispGateOk);
		lease.swap.activity(true, kXeDispGateOk, at, 120, 45, 900, 1600);
		CHECK(lease.a.mhz && lease.mhz && lease.swap.untilNs, "three active display leases");
		CHECK(xeDispPolicyBoundary(false, mode == 0, 0, 1) && xeDispSwitchOff(lease, at + ms), "manual or power saving");
		CHECK(!lease.mhz && !lease.a.mhz && !lease.swap.untilNs, "stop all display leases immediately");
		CHECK(lease.knobEnds == 1 && lease.a.knobEnds == 1 && lease.swap.knobEnds == 1, "account each policy stop once");
	}
	auto c = acfg(1);
	c.mtl = true; c.misses = 2; c.holdNs = 500 * ms; c.holdMaxNs = 2000 * ms;
	XeSlpcBoost s = {};
	auto &d = s.disp;
	auto &a = d.a;
	auto miss = [&](uint64_t t) { return xeDispAdaptMiss(d, t * ms, c, kXeDispGateOk); };
	CHECK(miss(1) == kXeDispStreak && !a.mhz, "MTL single");
	XeDispEvents events = {};
	uint64_t out[32];
	for (unsigned i = 1; i <= 33; ++i) events.push([&] { return i * 300 * ms; });
	CHECK(events.drain(out) == 32 && events.dropped == 1, "bounded queue");
	for (unsigned i = 0; i < 32; ++i) {
		CHECK(out[i] == (i + 1) * 300 * ms, "arrival time");
		CHECK(miss(out[i] / ms) == kXeDispStreak, "delayed dispatch must not compress");
	}
	a.holdUntilNs = 10100 * ms;
	CHECK(miss(9650) == kXeDispHeldOff && miss(9650) == kXeDispHeldOff && miss(9680) == kXeDispHeldOff, "distinct misses");
	CHECK(miss(9700) == kXeDispGranted && a.burstEscapes == 1, "burst escape");
	for (unsigned i = 0; i < 6; ++i) {
		a.mhz = 2000; a.base = i ? 20 : 1; a.epochMisses = 30; a.epochAcc = c.evalNs;
		a.measured = true;
		const auto t = (11000 + i * 3000) * ms;
		CHECK(xeDispAdaptJudge(a, t) == kXeDispJudgeEnded, "full failed epoch");
		CHECK(a.holdUntilNs - t <= c.holdMaxNs, "bounded hold");
		CHECK(a.holdFails == i + 1, "every ineffective epoch escalates backoff (%u)", a.holdFails);
	}
	CHECK(a.holdUntilNs == 28000 * ms, "steady video still backs off");
	for (int mode = 0; mode < 4; ++mode) {
		a.holdFails = 5; a.holdUntilNs = 40000 * ms;
		if (!mode) xeDispForgetMtl(a);
		else if (mode == 1) xeBoostSleep(s, 30000 * ms);
		else if (mode == 2) xeDispAdaptOff(d, 30000 * ms);
		else xeDispSwitchOff(d, 30000 * ms);
		CHECK(!a.holdFails && !a.holdUntilNs && !a.failedEpochs, "idle/sleep/reset/off");
	}

	// MTL root-cause regressions:
	// (a) 1-shot burstEscape must NOT rearm after 150 ms or 1.5 s gaps; only 5 s quiet or strong effective rearms it.
	{
		XeSlpcBoost b = {};
		const XeSlpcBounds mtlB = {800, 2200, 800, 0};
		b.sentMhz = 800; b.sentMaxMhz = 2200;
		XeDispAdaptCfg mc = acfg();
		mc.mtl = true; mc.misses = 2;
		mc.steps[0] = 1500; mc.steps[1] = 1850; mc.steps[2] = 2200;
		uint64_t now = 10 * ::s;
		b.disp.a.holdUntilNs = now + 10 * ::s;
		b.disp.a.holdFails = 1;
		b.disp.a.lastMissNs = now - 50 * ms;
		CHECK(amiss(b, now, mc) == kXeDispHeldOff && amiss(b, now + 30 * ms, mc) == kXeDispHeldOff, "first two held");
		CHECK(amiss(b, now + 60 * ms, mc) == kXeDispGranted && b.disp.a.burstEscapes == 1 && b.disp.a.escaped,
			"one-shot burst escape fires once");
		// Force ineffective at top step after the independent 120 ms swap expired.
		b.disp.swap.activity(true, kXeDispGateOk, now + 70 * ms, 120, 45, 1000, 1850);
		CHECK(xeBoostEffectiveMin(b, mtlB, now + 70 * ms) == 1850, "swap active before hold-off");
		b.disp.a.step = mc.nSteps - 1; b.disp.a.mhz = mc.steps[b.disp.a.step];
		b.disp.a.base = 20; b.disp.a.measured = true; b.disp.a.epochMisses = 15;
		CHECK(amiss(b, now + 200 * ms, mc) == kXeDispIneffective, "MTL early ineffective stops before 1000 ms epoch");
		CHECK(!b.disp.swap.untilNs && xeBoostEffectiveMin(b, mtlB, now + 200 * ms) == 800,
			"expired swap stays off during reactive hold-off");
		// Even after a 250 ms gap (>150 ms) and a 1500 ms gap (>1 s old MTL quiet reset), no second escape!
		now += 450 * ms;
		CHECK(amiss(b, now, mc) == kXeDispHeldOff && amiss(b, now + 30 * ms, mc) == kXeDispHeldOff &&
			amiss(b, now + 60 * ms, mc) == kXeDispHeldOff, "250 ms gap must not rearm burst escape");
		now += 1500 * ms;
		CHECK(amiss(b, now, mc) == kXeDispHeldOff && amiss(b, now + 30 * ms, mc) == kXeDispHeldOff &&
			amiss(b, now + 60 * ms, mc) == kXeDispHeldOff, "1.5 s gap must not reset hold-off or rearm escape");
		CHECK(b.disp.a.burstEscapes == 1 && !b.disp.a.quietResets && b.disp.a.holdFails == 2,
			"still held off with 1 escape, 0 quiet resets (%llu/%llu/%u)",
			(unsigned long long)b.disp.a.burstEscapes, (unsigned long long)b.disp.a.quietResets, b.disp.a.holdFails);
		// Full 5 s quiet resets history and rearms escape
		now += kXeDispQuietNs + 100 * ms;
		CHECK(amiss(b, now, mc) == kXeDispStreak && b.disp.a.quietResets == 1 && !b.disp.a.holdFails && !b.disp.a.escaped,
			"5 s quiet resets holdFails and rearms escape");
	}
	// (b) MTL 120 Hz workloads: real GPU heavy/light/noisy blur stays smooth; non-GPU sync stalls & HEVC10 back off!
	{
		const XeSlpcBounds mtlB = {800, 2200, 800, 0};
		XeDispAdaptCfg mc = acfg();
		mc.mtl = true; mc.misses = 2;
		mc.steps[0] = 1500; mc.steps[1] = 1850; mc.steps[2] = 2200;
		auto mtlBlur = [](uint32_t m) -> double { return m >= 1850 ? 0 : m >= 1500 ? 30 : 80; };
		auto mtlHeavy = [](uint32_t m) -> double { return m >= 2200 ? 0.5 : m >= 1850 ? 25 : m >= 1500 ? 60 : 85; };
		auto mtlLight = [](uint32_t m) -> double { return m >= 1500 ? 0 : 60; };
		auto mtlNoisy = [](uint32_t m) -> double { return m >= 1850 ? 1.5 : m >= 1500 ? 30 : 80; };
		auto runMtl = [&](RateFn rate, uint64_t secs, uint64_t seed, bool intermittent = false) {
			XeSlpcBoost b = fresh(mtlB);
			gRng = seed;
			uint64_t timerAt = 0, misses = 0, missesAfter1s = 0, boostedMs = 0, stepMs[4] = {};
			double phase = 0.5;
			uint32_t hist[16];
			for (uint32_t &h : hist) h = b.sentMhz;
			for (uint64_t i = 0; i < secs * 1000; i++) {
				const uint64_t now = 10 * ::s + i * ms;
				if (timerAt && now >= timerAt) {
					xeBoostExpire(b, now);
					sync(b, mtlB, now);
					timerAt = xeBoostNextNs(b, mtlB, now);
				}
				const uint32_t clk = hist[(i + 16 - 10) % 16];
				bool active = !intermittent || ((i % 2000) < 600);   // 600 ms stall burst + 1400 ms lull (triggers old 150 ms & 1 s bugs)
				bool hit = false;
				if (active) {
					if (seed) hit = rnd() < rate(clk) / 1000.0;
					else { phase += rate(clk) / 1000.0; hit = phase >= 1.0; if (hit) phase -= 1.0; }
				}
				if (hit) {
					misses++;
					if (i >= 1000) missesAfter1s++;
					xeBoostExpire(b, now);
					xeDispAdaptMiss(b.disp, now, mc, kXeDispGateOk);
					sync(b, mtlB, now);
					timerAt = xeBoostNextNs(b, mtlB, now);
				}
				const uint32_t m = b.sentMhz;
				hist[i % 16] = m;
				const int k = m >= 2200 ? 3 : m >= 1850 ? 2 : m >= 1500 ? 1 : 0;
				stepMs[k]++;
				if (k) boostedMs++;
			}
			struct R { XeDispAdapt a; uint64_t misses, missesAfter1s, boostedMs, stepMs[4]; };
			return R{b.disp.a, misses, missesAfter1s, boostedMs, {stepMs[0], stepMs[1], stepMs[2], stepMs[3]}};
		};
		const auto bl = runMtl(mtlBlur, 20, 0);
		CHECK(bl.missesAfter1s <= 20 && bl.stepMs[2] > 15000 && !bl.stepMs[3] && !bl.a.ineffective,
			"MTL blur 20 s: smooth at 1850, never 2200 (missesAfter1s %llu)", (unsigned long long)bl.missesAfter1s);
		const auto hv = runMtl(mtlHeavy, 20, 0);
		CHECK(hv.missesAfter1s <= 40 && hv.stepMs[3] > 17000 && !hv.a.ineffective,
			"MTL heavy blur 20 s: held at 2200 (missesAfter1s %llu, step2 %llu)", (unsigned long long)hv.missesAfter1s,
			(unsigned long long)hv.stepMs[3]);
		const auto lt = runMtl(mtlLight, 20, 0);
		CHECK(lt.missesAfter1s <= 20 && !lt.stepMs[2] && !lt.stepMs[3] && !lt.a.ineffective,
			"MTL light blur 20 s: 1500 only (missesAfter1s %llu)", (unsigned long long)lt.missesAfter1s);
		for (uint64_t seed = 1; seed <= 3; seed++) {
			const auto nb = runMtl(mtlNoisy, 30, seed);
			CHECK(nb.missesAfter1s <= 90 && !nb.a.ineffective && nb.stepMs[3] * 10 < nb.stepMs[2],
				"MTL noisy blur seed %llu: smooth at 1850 (missesAfter1s %llu, ineff %llu)",
				(unsigned long long)seed, (unsigned long long)nb.missesAfter1s, (unsigned long long)nb.a.ineffective);
		}
		// Steady 58/s non-GPU sync stall: must stay under 10% boosted!
		const auto st = runMtl(rateVideo, 60, 0);
		printf("  MTL steady 58/s stall 60 s: boosted %llu ms (%.1f%%), ineff %llu holdfails %u escapes %llu\n",
			(unsigned long long)st.boostedMs, st.boostedMs / 600.0, (unsigned long long)st.a.ineffective,
			st.a.holdFails, (unsigned long long)st.a.burstEscapes);
		CHECK(st.boostedMs < 6000 && st.a.ineffective >= 4 && st.a.holdFails >= 4 && st.a.burstEscapes <= 1,
			"MTL steady 58/s non-GPU stall: <10%% boosted (%llu ms), <=1 escape", (unsigned long long)st.boostedMs);
		// Intermittent sync stalls (600 ms burst / 1400 ms lull): previously 189 escapes + 54 quiet resets!
		const auto im = runMtl(rateVideo, 180, 0, true);
		printf("  MTL intermittent 58/s stall 180 s: boosted %llu ms (%.1f%%), ineff %llu holdfails %u escapes %llu quiet %llu\n",
			(unsigned long long)im.boostedMs, im.boostedMs / 1800.0, (unsigned long long)im.a.ineffective,
			im.a.holdFails, (unsigned long long)im.a.burstEscapes, (unsigned long long)im.a.quietResets);
		CHECK(im.boostedMs < 18000 && im.a.ineffective >= 8 && im.a.holdFails >= 7 && im.a.burstEscapes <= 1 && !im.a.quietResets,
			"MTL intermittent stall 180 s: <10%% boosted (%llu ms), <=1 escape, 0 quiet resets", (unsigned long long)im.boostedMs);
		// Low-base HEVC10-like (4.1/s -> 2.8/s): must escalate holdFails even when base < 12!
		for (uint64_t seed = 1; seed <= 3; seed++) {
			const auto he = runMtl(rateHevc, 180, seed);
			printf("  MTL HEVC10-like seed %llu 180 s: boosted %llu ms (%.1f%%), ineff %llu holdfails %u\n",
				(unsigned long long)seed, (unsigned long long)he.boostedMs, he.boostedMs / 1800.0,
				(unsigned long long)he.a.ineffective, he.a.holdFails);
			CHECK(he.boostedMs < 27000 && he.a.ineffective >= 4 && he.a.holdFails >= 4,
				"MTL HEVC10-like seed %llu: <15%% boosted (%llu ms), holdfails %u",
				(unsigned long long)seed, (unsigned long long)he.boostedMs, he.a.holdFails);
		}
		// Workload transition: 4/s video enters hold-off (no burst yet), then sudden 80/s heavy blur -> 1-shot escape boosts immediately!
		{
			XeSlpcBoost b = fresh(mtlB);
			uint64_t now = 10 * ::s;
			b.disp.a.holdUntilNs = now + 16 * ::s;
			b.disp.a.holdFails = 3;
			b.disp.a.measured = true;
			b.disp.a.lastMissNs = now - 250 * ms;
			CHECK(amiss(b, now, mc) == kXeDispHeldOff && amiss(b, now + 15 * ms, mc) == kXeDispHeldOff, "first two of blur burst");
			CHECK(amiss(b, now + 30 * ms, mc) == kXeDispGranted && b.disp.a.burstEscapes == 1,
				"sudden blur escapes video hold-off immediately");
			// Step to step 1 (sustained) with strong base: 3 consecutive effective epochs unwind holdFails 3->2->1->0 and rearm escape
			b.disp.a.step = 1; b.disp.a.mhz = 1850; b.disp.a.downAtNs = now + 10 * ::s;
			b.disp.a.base = 20;
			xeBoostExpire(b, now + 1050 * ms);
			CHECK(b.disp.a.effective == 1 && b.disp.a.holdFails == 2 && b.disp.a.escaped,
				"single effective epoch decrements holdFails without instantly rearming escape");
			xeBoostExpire(b, now + 2050 * ms);
			xeBoostExpire(b, now + 3050 * ms);
			CHECK(b.disp.a.effective == 3 && !b.disp.a.holdFails && !b.disp.a.escaped,
				"sustained effective blur clears holdFails and rearms escape");
		}
	}
}
#include <assert.h>
int main() {
	{
		XeMtlSwapLease lease{};
		lease.activity(false, kXeDispGateOk, 1, 120, 45, 1000, 1600);
		CHECK(!lease.starts, "discrete excluded");
		lease.activity(true, kXeDispGateOk, 1, 120, 45, 1000, 1600);
		lease.activity(true, kXeDispGateOk, 121000001, 120, 45, 1000, 1600);
		CHECK(lease.starts == 2 && !lease.renewals && lease.expiries == 1, "restart before idle boost threshold");
		CHECK(lease.floorMhz == 1000 && lease.untilNs == 241000001 && lease.wakeUntilNs == 166000001, "hold and wake measured from request");
	}
	{
		XeSlpcBoost s = {};
		XeSlpcBounds b = {100,2200,100,0};
		auto &w = s.disp.swap;
		for (uint64_t i=0; i<1200; ++i) {
			const uint64_t t = 1 + i*1000000000ull/120;
			xeBoostExpire(s,t);
			w.activity(true,kXeDispGateOk,t,120,45,800,1400);
			assert(xeBoostEffectiveMin(s,b,t) == (i < 6 ? 1400u : 800u));
		}
		assert(w.starts == 1 && w.renewals == 1199 && !s.disp.misses);
		w.activity(true,kXeDispGateManual,10000000001ull,120,45,800,1400);
		assert(!w.untilNs);
		w.activity(true,kXeDispGateOk,10000000002ull,0,45,800,1400);
		assert(!w.untilNs);
	}
	mtlSwapBursts();
	mtlPolicy();
	const XeSlpcBounds def = {400, 2850, 0, 0};   // the B580: RPn 400, RP0 2850; slpc_min/max at their defaults
	const uint64_t t = 7 * s;

	// 1.
	{
		XeSlpcBoost b = fresh(def);
		CHECK(miss(b, t) == kXeDispStreak && !xeDispActive(b.disp, t) && sync(b, def, t) == 0, "one late frame: nothing");
		CHECK(miss(b, t + 11 * ms) == kXeDispGranted && xeDispActive(b.disp, t + 11 * ms), "the second, 11 ms later: lease");
		CHECK(b.disp.grants == 1 && b.disp.streakMisses == 1 && b.disp.misses == 2, "counted");
		XeSlpcBoost f = fresh(def);
		for (int i = 0; i < 10; i++) CHECK(miss(f, t + (uint64_t)i * 200 * ms) == kXeDispStreak, "misses 200 ms apart (%d)", i);
		CHECK(!f.disp.grants && f.disp.streakMisses == 10, "never a lease");
		CHECK(miss(f, t + 1800 * ms + L - 1) == kXeDispGranted, "but one within a lease length of the last: lease");
		XeSlpcBoost one = fresh(def);
		CHECK(miss(one, t, 1) == kXeDispGranted, "disp_boost_misses 1: the first miss boosts");
		XeSlpcBoost three = fresh(def);
		CHECK(miss(three, t, 3) == kXeDispStreak && miss(three, t + 5 * ms, 3) == kXeDispStreak &&
			miss(three, t + 10 * ms, 3) == kXeDispGranted, "disp_boost_misses 3: the third");
	}
	// 2.
	{
		XeSlpcBoost b = fresh(def);
		miss(b, t);
		miss(b, t + 5 * ms);
		CHECK(xeDispFloor(b.disp, def, t + 5 * ms) == 2850 && xeBoostEffectiveMin(b, def, t + 5 * ms) == 2850, "floor RP0");
		CHECK(sync(b, def, t + 5 * ms) == 2850 && sync(b, def, t + 6 * ms) == 0, "the GuC told once");
		const uint64_t end = t + 5 * ms + L;
		CHECK(xeBoostNextNs(b, def, t + 6 * ms) == end, "the timer at the lease's end");
		CHECK(xeBoostExpire(b, end) && b.disp.expiries == 1 && !b.disp.mhz, "expired");
		CHECK(sync(b, def, end) == 1200 && xeBoostNextNs(b, def, end) == 0, "back to the default floor, nothing more");

		const XeSlpcBounds capped = {400, 2850, 0, 2400};   // slpc_max 2400
		XeSlpcBoost c = fresh(capped);
		miss(c, t, 1);
		CHECK(xeBoostEffectiveMin(c, capped, t) == 2400, "never above slpc_max");
		XeSlpcBoost m = fresh(def);
		miss(m, t, 1, 2000);
		CHECK(xeBoostEffectiveMin(m, def, t) == 2000, "disp_boost_mhz 2000");
		XeSlpcBoost m2 = fresh(capped);
		miss(m2, t, 1, 2600);
		CHECK(xeBoostEffectiveMin(m2, capped, t) == 2400, "disp_boost_mhz above slpc_max: slpc_max");
		const XeSlpcBounds high = {400, 2850, 2600, 0};   // slpc_min 2600
		XeSlpcBoost h = fresh(high);
		miss(h, t, 1, 2000);
		CHECK(xeBoostEffectiveMin(h, high, t) == 2600 && sync(h, high, t) == 0, "never below slpc_min, nothing to send");
		XeSlpcBoost u = fresh(def);   // slpc_boost's lease of 2000 for 10 s and a display lease
		CHECK(xeBoostWrite(u, t, 2000, def, true) == kXeBoostGranted && sync(u, def, t) == 2000, "slpc_boost 2000");
		miss(u, t + 1 * ms, 1);
		CHECK(xeBoostEffectiveMin(u, def, t + 1 * ms) == 2850 && sync(u, def, t + 1 * ms) == 2850, "the higher: display");
		CHECK(xeBoostNextNs(u, def, t + 2 * ms) == t + 1 * ms + L, "the timer at the display lease's end (the earlier)");
		xeBoostExpire(u, t + 1 * ms + L);
		CHECK(sync(u, def, t + 1 * ms + L) == 2000 && xeBoostNextNs(u, def, t + 1 * ms + L) == t + 10 * s,
			"back to slpc_boost's floor, then its end");
		CHECK(u.expiries == 0 && u.disp.expiries == 1, "only the display lease expired");
	}
	// 3.
	{
		XeSlpcBoost b = fresh(def);
		miss(b, t, 1);
		uint64_t last = t;
		for (int i = 1; i <= 20; i++) {   // late frames every 11 ms (90 Hz) for 220 ms
			last = t + (uint64_t)i * 11 * ms;
			CHECK(miss(b, last, 1) == kXeDispRenewed, "renewed (%d)", i);
		}
		CHECK(b.disp.grants == 1 && b.disp.renewals == 20 && sync(b, def, last) == 2850 && b.sends == 1, "one lease, one send");
		CHECK(xeDispActive(b.disp, last + L - 1) && !xeDispActive(b.disp, last + L), "ends a lease length after the last");
		CHECK(xeDispBoostedNs(b.disp, last) == 220 * ms, "boosted 220 ms so far");
		xeBoostExpire(b, last + L + 3 * ms);   // the timer a little late
		CHECK(b.disp.boostedNs == 220 * ms + L, "boosted until its end, not until the timer ran (%llu)",
			(unsigned long long)b.disp.boostedNs);
	}
	// 4.
	{
		XeSlpcBoost b = fresh(def);
		uint64_t now = t;
		for (int i = 0; i < 5; i++) {   // five leases, each ended by its timer before the next miss
			CHECK(miss(b, now, 1) == kXeDispGranted, "lease %d", i);
			CHECK(miss(b, now + 10 * ms, 1) == kXeDispRenewed, "renewal %d (not counted)", i);
			now += 10 * ms + L + 1 * ms;
			xeBoostExpire(b, now);
		}
		CHECK(now < t + s && miss(b, now, 1) == kXeDispRateLimited && b.disp.rateLimited == 1 && !xeDispActive(b.disp, now),
			"the sixth in that second refused");
		CHECK(miss(b, t + s, 1) == kXeDispGranted, "a new second");
	}
	// 5.
	{
		XeSlpcBoost b = fresh(def);
		CHECK(miss(b, t, 1, 0, kXeDispGateOff) == kXeDispIgnored && b.disp.off == 1, "off");
		CHECK(miss(b, t, 1, 0, kXeDispGateManual) == kXeDispIgnored && b.disp.manual == 1, "freq_manual");
		CHECK(miss(b, t, 1, 0, kXeDispGatePowerSaving) == kXeDispIgnored && b.disp.powerSaving == 1, "power saving");
		CHECK(miss(b, t, 1, 0, kXeDispGateNotReady) == kXeDispIgnored && b.disp.notReady == 1, "not ready");
		CHECK(b.disp.misses == 4 && !b.disp.grants && !b.disp.mhz && sync(b, def, t) == 0, "nothing changed");
		CHECK(miss(b, t + 1 * ms, 2) == kXeDispStreak, "a gated miss is no part of a streak");
	}
	// 6.
	{
		XeSlpcBoost b = fresh(def);
		miss(b, t, 1);
		sync(b, def, t);
		xeBoostSleep(b, t + 20 * ms);
		CHECK(b.disp.sleepEnds == 1 && !b.disp.mhz && b.disp.boostedNs == 20 * ms, "sleep ends it, 20 ms boosted");
		CHECK(xeBoostToSend(b, def, t + 21 * ms) == 0 && xeBoostNextNs(b, def, t + 21 * ms) == 0, "nothing to send after sleep");
		XeSlpcBoost o = fresh(def);
		miss(o, t, 1);
		sync(o, def, t);
		CHECK(xeDispSwitchOff(o.disp, t + 30 * ms) && o.disp.knobEnds == 1 && o.disp.boostedNs == 30 * ms, "switched off");
		CHECK(sync(o, def, t + 30 * ms) == 1200, "the floor back at once");
		CHECK(!xeDispSwitchOff(o.disp, t + 31 * ms) && o.disp.knobEnds == 1, "again: nothing");
		XeSlpcBoost z = fresh(def);
		xeBoostSleep(z);
		CHECK(!z.disp.sleepEnds, "sleep without a lease");
	}
	// 7.
	{
		XeSlpcBoost b = fresh(def);
		miss(b, t, 1);
		CHECK(sync(b, def, t) == 2850, "RP0");
		const XeSlpcBounds lowered = {400, 2850, 0, 2000};
		CHECK(xeBoostEffectiveMin(b, lowered, t + 1 * ms) == 2000 && sync(b, lowered, t + 1 * ms) == 2000,
			"slpc_max 2000 during it: 2000 at once");
	}
	// 8.
	{
		XeSlpcBoost b = fresh(def);
		miss(b, t, 1);
		const uint64_t late = t + L + 5 * ms;   // past the end, the timer has not run
		CHECK(xeDispMiss(b.disp, late, L, 2, 0, kXeDispGateOk) == kXeDispStreak && !b.disp.mhz && b.disp.boostedNs == L,
			"a new streak; the old lease counted to its end");
		CHECK(b.disp.expiries == 1, "counted as expired (grants = expiries + sleep ends + switch-offs + the running one)");
		CHECK(xeDispMiss(b.disp, late + 4 * ms, L, 2, 0, kXeDispGateOk) == kXeDispGranted, "and the next starts a lease");
	}

	adaptTests();
	printf("dispboost_test: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}

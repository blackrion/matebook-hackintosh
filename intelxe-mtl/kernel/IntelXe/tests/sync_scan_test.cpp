// SPDX-License-Identifier: MIT
#include "xe_bcs_gen125.h"
#include "xe_sync_scan.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); std::abort(); } } while (0)

static void timelineRegression() {
	XeFence f[5] = {}, found{};
	XeSyncHistory history{};
	uint32_t n = 0, drop = 0;
	auto append = [&](XeFence x) {
		CHECK(n < 5);
		xeSyncInsert(f, n++, x);
	};
	auto query = [&](uint32_t done) {
		XeSyncSample scan;
		const auto v = xeSyncPrefix(f, n, [&](const XeFence &x) {
			return x.slot == ~0u || scan.read(x, [&](uint32_t) { return done; }) >= x.seqno;
		}, &drop);
		CHECK(scan.reads <= 1);
		const auto reached = history.compact(f, n, drop, v);
		n -= drop;
		return reached;
	};
	// Same production lookup and span used by EXEC, surface attach and TRANSFER.
	auto pending = [&](uint64_t point, uint32_t done = 0) {
		CHECK(history.find(f, n, point, &found));
		const auto span = history.span(f, n, point, found);
		uint32_t count = 0;
		for (uint32_t i = 0; i < span; ++i) count += f[i].slot != ~0u && f[i].seqno > done;
		return count;
	};
	XeBcs::Imports imports{};
	uint32_t anchors = 0;
	int client, peer, exec;
	auto *low = imports.add(&client, &history, 1, true, anchors);
	auto *high = imports.add(&peer, &history, 2, true, anchors);
	CHECK(low && high);
	low->point = 1;
	high->point = 2;
	append({1, ~0u, 0, 0});
	append({2, ~0u, 0, 0});
	CHECK(query(0) == 2 && n == 1 && anchors == 2);
	CHECK(low->claim(&client, &history, 2, &exec)); // indirect claim, still anchored
	append({2, 7, 1, 1}); // peer TRANSFER depends on this client's EXEC
	CHECK(query(0) == 1 && !pending(1) && found.slot == ~0u && pending(2) == 1);
	CHECK(low->unclaim() && anchors == 2); // failed submission, retry at the low point
	CHECK(query(0) == 1 && !pending(1) && low->claim(&client, &history, 1, &exec));
	CHECK(!low->unclaim() && anchors == 1); // exact rollback must not resurrect
	imports.drop(*low);
	imports.drop(*high);
	CHECK(!anchors && query(1) == 2);
	append({1, 7, 1, 2}); // even a late lower fence cannot undo the retired proof
	CHECK(query(1) == 1 && !pending(1, 1) && pending(2, 1) == 1);

	history = {};
	n = 0;
	CHECK(!history.find(f, n, 1, &found));
	append({3, 7, 1, 3});
	append({1, ~0u, 0, 0});
	CHECK(!pending(1) && found.point == 1); // attachment before any QUERY
	CHECK(query(0) == 1 && !pending(1) && found.point == 1);
	CHECK(pending(2) == 1 && found.point == 3 && pending(3) == 1);
	append({3, 7, 1, 4});
	CHECK(pending(3) == 2 && query(3) == 1 && query(4) == 3);

	history = {};
	n = 0;
	append({2, 7, 1, 2});
	append({1, 7, 1, 1});
	for (uint32_t i = 3; i < 100003; ++i) {
		append({i, 7, 1, i});
		CHECK(n == 3 && query(i - 1) == i - 1 && n == 2);
		CHECK(f[0].point == i - 1 && f[1].point == i && history.completed == i - 2);
	}
	XeFence raw[] = {{2, 7, 1, 2}, {1, 7, 1, 1}, {3, 7, 1, 3}};
	CHECK(xeSyncPrefix(raw, 3, [](const XeFence &x) { return x.seqno < 3; }, &drop) == 2 && drop == 1);
	std::puts("timeline PASS rollback, unordered, rounds=100000 peak=3 retained=2 reads<=1/round");
}

int main() {
	timelineRegression();
	XeBcs::Imports imports{};
	uint32_t anchors = 0, n = 0, peak = 0, loads = 0;
	int client, so, exec, peer;
	auto *held = imports.add(&peer, &so, 2, true, anchors);
	CHECK(held);
	held->point = 1;
	XeFence f[16];
	// One perpetually unclaimed peer. Every EXEC waits for the newest of
	// two tickets, even when the older ticket's sentinel was compacted.
	for (uint32_t i = 1; i <= 100000; ++i) {
		const uint64_t p = 4ull * i;
		auto *a = imports.add(&client, &so, 1, true, anchors);
		auto *b = imports.add(&client, &so, 1, false, anchors);
		CHECK(a && b && anchors == 3 && n + 4 <= 16);
		a->point = p - 2;
		b->point = p;
		f[n++] = {p - 3, 7, 1, i};
		f[n++] = {p - 2, ~0u, 0, 0};
		f[n++] = {p - 1, 7, 1, i};
		f[n++] = {p, ~0u, 0, 0};
		if (n > peak) peak = n;
		XeSyncSample scan;
		auto sig = [&](const XeFence &x) {
			return x.slot == ~0u || scan.read(x, [&](uint32_t) { ++loads; return i - 1; }) >= x.seqno;
		};
		uint32_t drop;
		const auto value = xeSyncPrefix(f, n, sig, &drop);
		CHECK(value == p - 4 && drop <= n);
		n -= drop;
		std::memmove(f, f + drop, n * sizeof(*f));
		for (unsigned k = 0; k < n; ++k) CHECK(sig(f[k]) == (f[k].slot == ~0u));
		CHECK(n <= 5 && scan.reads == 1);
		CHECK(a->claim(&client, &so, p, &exec) && b->claim(&client, &so, p, &exec));
		CHECK(anchors == 2 && !b->unclaim());
		if (i % 7 == 0) {
			CHECK(a->unclaim() && anchors == 2);
			CHECK(a->claim(&client, &so, p - 2, &exec));
		}
		imports.drop(*a);
		imports.drop(*b);
		CHECK(anchors == 1 && held->point == 1);
	}
	CHECK(held->claim(&peer, &so, 1, &exec));
	imports.drop(*held);
	CHECK(!anchors && !imports.inFlightImports && peak == 9 && loads == 100000);
	auto *t = imports.add(&client, &so, 1, true, anchors);
	CHECK(t);
	t->point = 3;
	CHECK(t->claim(&client, &so, 4, &exec));
	imports.release(nullptr, &so, 0); // RESET during EXEC, rollback must not resurrect
	CHECK(!t->unclaim() && !anchors);
	imports.drop(*t);
	CHECK(!XeBcs::Imports::activeAnchors());

	XeFence points[] = {{1, 1, 1, 1}, {2, 1, 1, 2}, {2, 2, 1, 3}, {4, 1, 1, 4}};
	XeBcs::FailureHistory failures{};
	CHECK(failures.publishStopped(true, 1, 2, [](uint32_t) { return true; }));
	auto good = [&](const XeFence &x) { return x.slot != 2 || !failures.failed(x.gen, x.seqno); };
	uint32_t drop;
	CHECK(xeSyncPrefix(points, 4, good, &drop) == 1 && !drop);
	points[2].point = 1; // lower failed point after a higher ready point
	CHECK(!xeSyncPrefix(points, 4, good, &drop) && !drop);
	points[2].gen = 2;
	CHECK(xeSyncPrefix(points, 4, good, &drop) == 4 && drop == 3);
	XeSyncSample scan;
	CHECK(scan.read(points[0], [](uint32_t) { return 55u; }) == 55);
	points[0].gen++;
	CHECK(scan.read(points[0], [](uint32_t) { return 0u; }) == 0 && scan.reads == 2);
	CHECK(!XeBcs::completed(true, 2, 2, 55, 1));
	CHECK(!XeBcs::completed(false, 3, 2, 55, 1));
	CHECK(XeBcs::completed(false, 2, 2, 0, ~0u));
	std::printf("sync_scan PASS rounds=100000 peak=%u loads=%u anchors=%u\n", peak, loads, anchors);
}

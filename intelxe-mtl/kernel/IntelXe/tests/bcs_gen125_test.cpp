// SPDX-License-Identifier: MIT
#include "xe_bcs_gen125.h"
#include "uapi/intelxe_surfvram_kabi.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); std::abort(); } } while (0)

using namespace XeBcs;
static void golden(bool out, uint32_t cpp, const uint32_t (&expected)[22]) {
	Layout l = {tile4, 2880 * cpp, cpp, 2880, 1860, 2880 * cpp};
	uint32_t dw[22];
	CHECK(encode(dw, 2001, 3, l, out, true, 0x50000001000ull, 0x40000002000ull) == 22);
	for (unsigned i = 0; i < 22; ++i) CHECK(dw[i] == expected[i]);
	const uint64_t tiled = 1888ull * l.pitch, linear = 1860ull * l.linPitch;
	CHECK(valid(l, tiled, pages(linear), linear));
	CHECK(!valid(l, tiled - 1, pages(linear), linear));
	CHECK(!valid(l, tiled, pages(linear), linear - 1));
	CHECK(!valid(l, tiled, pages(linear), UINT64_MAX));
	CHECK(!valid(l, tiled, linear - 1, linear));
	CHECK(encode(dw, 1270, 9, l, out, false, 0x50000001000ull, 0x40000002000ull) == 22);
	// gen125.xml, MOCS 9 at bits 22..27, both endpoints system, HALIGN_128.
	const uint32_t tile = cpp == 4 ? 0x82400b3f : 0x8240167f;
	const uint32_t lin = cpp == 4 ? 0x02402cff : 0x024059ff;
	const uint32_t mtl[22] = {
		cpp == 4 ? 0x50500014u : 0x50580014u, out ? lin : tile, 0, 0x07440b40,
		out ? 8192u : 4096u, out ? 1024u : 1280u, 0x80000000, 0, out ? tile : lin,
		out ? 4096u : 8192u, out ? 1280u : 1024u, 0x80000000, 0,0,0,0,0x22cfc743,0,11,0x22cfc743,0,11
	};
	for (unsigned i = 0; i < 22; ++i) CHECK(dw[i] == mtl[i]);
	CHECK(!valid(l, tiled, pages(linear) - 1, linear));
	l.modifier = 0;
	CHECK(valid(l, pages(linear), pages(linear), linear));
	CHECK(encode(dw, 1270, 9, l, out, false, 0, 4096) == 22);
	CHECK(dw[1] == 0x02400000 + l.pitch - 1 && dw[8] == dw[1]);
	CHECK(dw[6] == 0x80000000 && dw[11] == dw[6]);
}
static void faults() {
	struct Pending {
		uint32_t epoch = 3, gen = 1, done = 6;
		bool ban = false, ack = false, isolated = false, wired = true;
		void poll() {
			if (retire(3, epoch, completed(ban, gen, 1, done, 7), ack, isolated)) wired = false;
		}
	};
	CHECK(!acknowledged(41, 42, false, 0));
	CHECK(!acknowledged(41, 41, true, 40));
	CHECK(acknowledged(41, 41, true, 41));
	CHECK(!acknowledged(0, 0, false, 0));
	Pending drained;
	drained.done = 7; drained.ack = true; drained.poll();
	CHECK(!drained.wired && drained.epoch == 3); // suspend drain completes without reset
	Pending late;
	late.poll(); CHECK(late.wired);
	late.done = 7; late.poll(); CHECK(late.wired); // forced software TLB advance, no hardware ack
	late.ack = true; late.poll(); CHECK(!late.wired);
	Pending cancelled;
	cancelled.done = 7; cancelled.ban = cancelled.ack = true;
	cancelled.poll(); CHECK(cancelled.wired);
	cancelled.ban = false; ++cancelled.gen; cancelled.poll(); CHECK(cancelled.wired);
	Pending sleep;
	sleep.poll(); CHECK(sleep.wired);
	sleep.isolated = true; sleep.done = 7; sleep.ack = true;
	sleep.poll(); CHECK(sleep.wired); // teardown unconfirmed and GDRST timeout
	++sleep.epoch; sleep.poll(); CHECK(!sleep.wired);
	CHECK(!available(1270, false, false) && available(1270, false, true));
}
static void crossGeneration() {
	int client, so, a, b;
	Imports imports{};
	uint32_t anchors = 0;
	auto *first = imports.add(&client, &so, 1, true, anchors);
	CHECK(first);
	first->point = 1;
	// While B drops the client lock in waitMaterialized, the producer adds point 2.
	auto *late = imports.add(&client, &so, 1, false, anchors);
	CHECK(late);
	late->point = 2;
	for (auto &t : imports.tickets) t.claim(&client, &so, 2, &b);
	CHECK(first->owner == &b && late->owner == &b);
	for (auto &t : imports.tickets) if (t.owner == &b && !t.unclaim()) imports.drop(t);
	CHECK(anchors == 1 && imports.inFlightImports == 1 && !late->client);
	CHECK(first->claim(&client, &so, 1, &a));
	imports.release(nullptr, &so, 0);
	CHECK(first->owner == &a && !anchors);
	imports.drop(*first);

	FailureHistory slot{};
	auto pinned = [](uint32_t gen) { return gen == 1; };
	// Closing drops the FIFO. Its absence alone cannot publish a failure.
	CHECK(!slot.publishStopped(false, 1, 8, pinned) && !slot.failed(1, 9));
	CHECK(slot.publishStopped(true, 1, 8, pinned) && slot.failed(1, 9));
	CHECK(slot.publishStopped(true, 2, 12, pinned));
	CHECK(slot.failed(1, 9) && !slot.failed(2, 9) && slot.failed(2, 13));
	for (unsigned gen = 3; gen <= 65; ++gen) CHECK(slot.publishStopped(true, gen, 0, pinned));
	CHECK(slot.failed(1, 9) && slot.failed(65, 1));
	CHECK(!slot.publishStopped(true, 66, 0, [](uint32_t) { return true; }));
	const BcsGeneration last{3, 1, 8};
	Proof registry[] = {{3,1,8}, {3,1,9}, {3,2,8}};
	unsigned n = 0;
	for (auto f : registry) if (!retireSurface(f, last)) registry[n++] = f;
	CHECK(n == 2 && registry[0].seqno == 9 && registry[1].gen == 2);

	OrphanInvalid ids{};
	for (unsigned i = 1; i <= 64; ++i) ids.cancel(i);
	CHECK(!ids.available());
	ids.forget(1);
	ids.reset([](unsigned id) { return id == 2; });
	CHECK(ids.available() == 63 && ids.contains(2));
	ids.cancel(65);
	CHECK(ids.contains(65));
	bool sent = false;
	auto send = [&] { sent = true; return 19u; };
	uint32_t seq = issueBefore(100, 100, send);
	CHECK(!sent && pendingIssue(seq));
	seq = issueBefore(101, 102, send);
	CHECK(sent && !pendingIssue(seq));
}
static void closeAndExport() {
	FailureHistory h{};
	int files = 1;
	auto live = [&](uint32_t) { return exportedFailureLive(0, files); };
	// Consumer closes before workRun inspects job 9. A synthetic 11 cannot move the prefix.
	const auto done = stoppedWatermark(11, true, 9);
	CHECK(done == 8 && stoppedWatermark(6, true, 9) == 6);
	CHECK(!h.publishStopped(false, 1, done, live) && !h.failed(1, 9));
	CHECK(h.publishStopped(true, 1, done, live) && !h.failed(1, 8));
	CHECK(h.failed(1, 9) && h.failed(1, 11));
	for (unsigned g = 2; g <= 64; ++g) CHECK(h.publishStopped(true, g, 0, live));
	CHECK(!h.publishStopped(true, 65, 0, live) && h.failed(1, 9));
	const BcsGeneration last{2, 1, done};
	CHECK(attachStatus({2,1,8}, {}, 1, false) == Status::Pending);
	CHECK(attachStatus({2,1,8}, last, 1, false) == Status::Completed);
	CHECK(attachStatus({2,1,8}, last, 2, false) == Status::Completed);
	CHECK(attachStatus({2,1,9}, last, 2, false) == Status::Failed);
	const bool failed = h.failed(1, 9);
	CHECK(attachStatus({2,1,9}, {2,2,10}, 3, failed) == Status::Failed);
	CHECK(outcome(false, failed) == Status::Failed && resourceRetired(false, failed, false));
	CHECK(!resourceRetired(false, false, false) && resourceRetired(false, false, failed));
	files = 0;
	CHECK(h.publishStopped(true, 65, 0, live));
}
static void resampleInputs() {
	int client, oldA, newA, owner;
	Imports imports{};
	uint32_t anchors = 0;
	int *a = &oldA, *snapshot = nullptr;
	auto wait = [&](unsigned i) {
		if (i == 1) {
			a = &newA;
			auto *t = imports.add(&client, a, 1, true, anchors);
			CHECK(t);
			t->point = 7;
		}
		return 0;
	};
	CHECK(snapshotInputs(2, true, wait, [&](unsigned i) { if (!i) snapshot = a; return 0; }) == 0);
	CHECK(snapshot == &newA && imports.tickets[0].claim(&client, snapshot, 7, &owner));
	imports.drop(imports.tickets[0]);
	CHECK(snapshotInputs(2, true, [](unsigned) { return 0; }, [](unsigned i) { return i ? 0 : 11; }) == 11);
}
static void canceledPageoffAndRetry() {
	OrphanInvalid ids{};
	CHECK(!pageoffReady(1, true, false) && pageoffReady(1, false, false));
	ids.cancel(1); // between copy and publishing the page
	ids.reset([](unsigned id) { return id == 1; });
	CHECK(!pageoffReady(1, false, ids.contains(1)));
	ids.forget(1);
	CHECK(pageoffReady(1, false, ids.contains(1)) && !pageoffReady(0, false, false));
	struct Queue { Queue *reapNext; bool ggttPending; uint32_t gen; } q{}, *head = nullptr;
	auto hasUnconfirmed = [&] {
		for (auto *p = head; p; p = p->reapNext) if (!p->ggttPending) return true;
		return false;
	};
	auto teardown = [&](bool sched, uint32_t seq, uint64_t deadline, bool ack, bool ggttLockOk) {
		if (!q.ggttPending) {
			if (!sched) return retainQueue(head, &q);
			q.gen++; // advances once on confirmed deregistration
		}
		if (!ggttDone(seq, deadline, ack, ggttLockOk)) {
			q.ggttPending = true;
			return retainQueue(head, &q);
		}
		q.ggttPending = false;
		return true;
	};
	// 1. Retained before confirmed deregistration (sched lock missed) -> needsReset == true.
	CHECK(!teardown(false, 0, 100, false, true) && head == &q && !q.ggttPending && q.gen == 0);
	CHECK(needsReset(false, false, false, hasUnconfirmed()));
	head = head->reapNext;
	// 2. Normal suspend: deregistered cleanly (gen advances to 1), gSuspended -> MMIO seq=0 with non-zero deadline.
	//    Queue stays quarantined with ggttPending=true, but needsReset == false (no unnecessary GDRST).
	CHECK(!teardown(true, 0, 100, false, true) && head == &q && q.ggttPending && q.gen == 1);
	CHECK(!needsReset(false, false, false, hasUnconfirmed()));
	CHECK(needsReset(false, false, true, hasUnconfirmed())); // unconfirmed DMA still requires reset
	// 3. Real deadline timeout on gGgttLock after ack -> still quarantined, gen does not advance again, no reset.
	head = head->reapNext;
	CHECK(!teardown(false, 2, 100, true, false) && head == &q && q.ggttPending && q.gen == 1);
	CHECK(!needsReset(false, false, false, hasUnconfirmed()));
	// 4. Resume retry succeeds with live GuC seq>0, acked, and lock acquired -> freed, gen stays 1.
	head = head->reapNext;
	CHECK(teardown(false, 3, 100, true, true) && !head && !q.ggttPending && q.gen == 1);
	CHECK(!needsReset(false, false, false, hasUnconfirmed()));
	// 5. Unbounded BMG call (deadline=0) keeps legacy MMIO seq=0 acceptance when lock acquired.
	CHECK(ggttDone(0, 0, false, true) && !ggttDone(0, 100, false, true) && !ggttDone(5, 100, true, false));
	// 6. Lock becoming available only AFTER deadline expires must NOT be acquired.
	uint64_t clk = 95;
	bool freeAfterSleep = false;
	int tries = 0;
	const bool gotLate = tryLockBefore(100, [&] { return clk; },
		[&] { tries++; return freeAfterSleep; },
		[&] { clk = 105; freeAfterSleep = true; });
	CHECK(!gotLate && tries == 1 && !ggttDone(5, 100, true, gotLate));
	// Lock becoming available BEFORE deadline succeeds cleanly.
	clk = 95; freeAfterSleep = false; tries = 0;
	const bool gotInTime = tryLockBefore(100, [&] { return clk; },
		[&] { tries++; return freeAfterSleep; },
		[&] { clk = 99; freeAfterSleep = true; });
	CHECK(gotInTime && tries == 2 && ggttDone(5, 100, true, gotInTime));
}
static void transitions() {
	closeAndExport();
	resampleInputs();
	canceledPageoffAndRetry();
	crossGeneration();
	// A private initializer loses publication rights even if resume has already reopened the gate.
	CHECK(publish(Life::Testing, 9, 9, true));
	CHECK(!publish(Life::Stopping, 9, 10, true));
	CHECK(!publish(Life::Testing, 9, 10, true));
	CHECK(!publish(Life::Testing, 9, 9, false));

	int client, other, so, unrelated, exec, rollback;
	const Proof a{0,7,41}, b{0,7,42};
	Imports imports{};
	uint32_t anchors = 0;
	auto *ticket = imports.add(&client, &so, 9, true, anchors);
	CHECK(ticket && ticket->write);
	ticket->point = 1; // first import, no preceding fences
	CHECK(!ticket->claim(&client, &unrelated, 1, &exec));
	CHECK(!ticket->claim(&client, &so, 0, &rollback));
	CHECK(!ticket->claim(&other, &so, 1, &exec));
	CHECK(!ticket->owner && imports.inFlightImports == 1);
	auto *second = imports.add(&client, &so, 9, false, anchors);
	CHECK(second && !second->write && anchors == 2);
	second->point = 2;
	CHECK(ticket->claim(&client, &so, 1, &exec));
	CHECK(!ticket->claim(&client, &so, 2, &rollback));
	CHECK(second->claim(&client, &so, 2, &rollback));
	imports.drop(*second);
	imports.release(&client, &so, 9); // claimed work survives handle close
	CHECK(imports.inFlightImports == 1 && ticket->owner == &exec && !anchors);
	CHECK(canAttach(phase(true, false, false), true));
	CHECK(!canAttach(Phase::Reserving, false));
	CHECK(canAttach(phase(true, true, false), true));
	CHECK(!canAttach(phase(true, true, true), true));
	imports.drop(*ticket);
	CHECK(!imports.inFlightImports);
	CHECK(imports.add(&client, &so, 9, false, anchors));
	imports.release(&other, &so, 9);
	CHECK(imports.inFlightImports == 1);
	imports.release(nullptr, &so, 0);
	CHECK(!imports.inFlightImports && !anchors);
	const BcsGeneration reset{0,7,41};
	CHECK(outcome(false, reset.failed(b)) == Status::Failed);
	CHECK(!reset.failed(a) && !reset.failed({0,8,42}));
	Readback read{};
	CHECK(read.begin() && !read.begin() && !read.finish(4,5));
	CHECK(read.begin() && read.finish(5,5));
	ScanReadbackGuard guard{};
	CHECK(guard.admitWrite(7));
	CHECK(guard.acquire(7) && guard.busy(7));
	CHECK(guard.admitWrite(8));  // unrelated SID still proceeds without tainting SID 7
	CHECK(guard.release(7) && !guard.busy(7));
	CHECK(guard.acquire(7) && !guard.admitWrite(7)); // overlapping write blocked and taints readback
	CHECK(!guard.release(7) && !guard.busy(7));
	CHECK(guard.acquire(7));
	guard.taint(0); // reset/cancel taints active readbacks
	CHECK(!guard.release(7) && guard.admitWrite(7));
	CHECK(!mayPublish(true, false, false) && !mayPublish(true, false, true));
	CHECK(mayPublish(true, true, false) && mayPublish(false, false, true));
	OrphanInvalid invalid{};
	for (unsigned i = 1; i <= 64; ++i) { invalid.cancel(i); invalid.cancel(i); }
	CHECK(!invalid.available() && invalid.contains(1) && invalid.contains(64));
	CHECK(invalid.contains(1, true) && !invalid.contains(1) && invalid.available() == 1);
	RecoveryBudget budget{3, ~0u, false};
	unsigned accepted = 0;
	for (unsigned i = 0; i < 4; ++i) {
		CHECK(!budget.admit(i, [] { return false; })); // reset already pending
		for (unsigned source = 0; source < 3; ++source)
			CHECK(budget.admit(i, [&] { ++accepted; return true; }) == (i < 3 && !source));
	}
	CHECK(!budget.left && accepted == 3);
	CHECK(!expired(99,100) && expired(100,100) && expired(101,100));
	CHECK(allowImport(false, true, true, false));
	CHECK(!allowImport(false, true, true, true));
	CHECK(!allowImport(true, false, false, false));
	CHECK(!allowImport(false, false, true, false));
	CHECK(!completed(true, 7, 7, 41, 41) && !completed(false, 7, 7, 40, 41));
	CHECK(completed(false, 7, 7, 41, 41));

	CHECK(!recover(true, false, 0, 249999999));
	CHECK(recover(true, false, 0, 250000000));
	CHECK(recover(true, false, 1, 0));
	CHECK(!recover(false, false, 1, 500000000));
	CHECK(!retire(9, 9, true, false, true) && retire(9, 10, true, false, true));

	unsigned last = 0;
	const Submit chunks[] = {submitted(true, 0), submitted(true, 1), submitted(false, 1)};
	for (unsigned i = 0; i < 3; ++i) if (chunks[i] != Submit::Empty) last = i + 1;
	CHECK(chunks[0] == Submit::Notified && chunks[1] == Submit::Ring && last == 2);
	CHECK(holdWire(true, false) && !holdWire(true, true));
	struct Mock { int wires; void complete(int) { --wires; } } md = {1};
	{
		CallerWire<Mock, int> wire(&md, 0);
		CHECK(!holdWire(false, false)); // writer wait timed out before mapping
	}
	CHECK(md.wires == 0);
	CHECK(home(0) && !home(-1) && !home(60));
}

static void pinCopyV2() {
	static_assert(INTELXE_SV_KABI_VERSION == 1 && sizeof(IntelXePinCopy) == 48, "pin v1 ABI");
	static_assert(offsetof(IntelXePinCopyV2, base) == 0 && sizeof(IntelXePinCopyV2) == 80, "pin v2 ABI");
	IntelXePinCopyV2 v = {};
	v.base.version = INTELXE_PIN_COPY_V2;
	v.modifier = tile4; v.cpp = 4; v.width = 65; v.height = 33;
	v.pitch = 384; v.linearPitch = 320; v.base.len = 320 * 33;
	Layout l = {v.modifier, v.pitch, v.cpp, v.width, v.height, v.linearPitch};
	const auto bytes = pages(v.base.len);
	CHECK(valid(l, 384 * 64, bytes, v.base.len));
	CHECK(!valid(l, 384 * 64 - 1, bytes, v.base.len));
	CHECK(!valid(l, 384 * 64, bytes - 1, v.base.len));
	CHECK(!valid(l, 384 * 64, bytes, v.base.len - 1));
	uint32_t dw[22];
	CHECK(encode(dw, 1270, 9, l, true, false, 4096, 8192) == 22);
	CHECK((dw[1] & 0x3ffff) == 319 && (dw[8] & 0x3ffff) == 95);
	CHECK((dw[6] & dw[11] & 0x80000000u) != 0);
	l.modifier = ~0ull;
	CHECK(!valid(l, 384 * 64, bytes, v.base.len));
}
#include "../xe_segments.hpp"
int main() {
	CHECK(XeSegments::group(false, false) == 0 && XeSegments::group(false, true) == 1);
	CHECK(XeSegments::group(true, false) == 2 && XeSegments::group(true, true) == 3);
	XeSegments::Histogram hist{};
	const unsigned edges[] = {32,64,128,256,512,1000,2000,4000,8333,16667};
	for (auto edge : edges) { hist.add(edge); hist.add(edge + 1); }
	CHECK(hist.bins[0] == 1 && hist.bins[10] == 1 && hist.maxUs == 16668);
	for (unsigned i = 1; i < 10; ++i) CHECK(hist.bins[i] == 2);
	pinCopyV2();
	transitions();
	faults();
	Layout limit = {tile4, 1u << 20, 8, 16384, 16384, 1u << 18};
	CHECK(valid(limit, 1ull << 34, 1ull << 32, 1ull << 32));
	++limit.width; CHECK(!valid(limit, UINT64_MAX, UINT64_MAX, UINT64_MAX));
	--limit.width; ++limit.height; CHECK(!valid(limit, UINT64_MAX, UINT64_MAX, UINT64_MAX));
	Layout diff = {0, 512, 4, 100, 32, 640};
	uint32_t d[22];
	CHECK(valid(diff, 16384, 20480, 20480));
	CHECK(encode(d,1270,9,diff,true,false,0,4096)==22 && d[1]==0x0240027f && d[8]==0x024001ff);
	CHECK(chunkRows((64ull<<20)-4096)==16383 && chunkRows(64ull<<20)==16384);
	CHECK(chunkRows((64ull<<20)+4096)==16384 && chunkRows(4096)==1);
	golden(true, 4, {0x50500014,0x03002cff,0,0x07440b40,8192,1024,0x80000000,0,0x83000b3f,4096,1280,0,
		0,0,0,0,0x22cfc743,0,9,0x22cfc743,0,9});
	golden(false, 4, {0x50500014,0x83000b3f,0,0x07440b40,4096,1280,0,0,0x03002cff,8192,1024,0x80000000,
		0,0,0,0,0x22cfc743,0,9,0x22cfc743,0,9});
	golden(true, 8, {0x50580014,0x030059ff,0,0x07440b40,8192,1024,0x80000000,0,0x8300167f,4096,1280,0,
		0,0,0,0,0x22cfc743,0,8,0x22cfc743,0,8});
	golden(false, 8, {0x50580014,0x8300167f,0,0x07440b40,4096,1280,0,0,0x030059ff,8192,1024,0x80000000,
		0,0,0,0,0x22cfc743,0,8,0x22cfc743,0,8});
	const Layout bad[] = {{1,128,4,1,1,128},{tile4,128,4,0,1,128},{tile4,128,4,1,0,128},{tile4,128,2,1,1,128},
		{tile4,128,4,33,1,256},{tile4,128,8,16,1,120},{tile4,132,4,32,1,128},{tile4,128,4,1,UINT32_MAX,128},
		{tile4,128,4,UINT32_MAX,1,128},{tile4,1048704,4,1,1,128},{tile4,128,4,1,1,262148}};
	for (auto l : bad) CHECK(!valid(l, UINT64_MAX, UINT64_MAX, UINT64_MAX));
	CHECK(mode(false,0) == 0 && mode(false,1) == 1 && mode(false,2) == 2);
	CHECK(mode(false,3) == 0 && mode(true,3) == 3);
	CHECK(importOnly(false,false,0,1) && !importOnly(false,false,4096,4096));
	CHECK(mtl(1270,false) && !mtl(1270,true));
	CHECK(available(1270,false,true) && !available(1270,false,false));
	CHECK(!available(1271,false,true) && !available(2001,false,true) && available(2001,true,false));
	CHECK(importOnly(false,true,0,1) && !importOnly(true,true,0,1));
	CHECK(importOnly(false,true,4096,4096) && !importOnly(false,true,4096,4095));
	std::puts("bcs_gen125 OK BMG 88/88 MTL 88/88");
}

#!/bin/sh
# SPDX-License-Identifier: MIT
# Run the actual watchdog and fast-submit fallback with a one-queue GuC stub.
# Keep scheduler code out of unrelated public headers and out of the test oracle.
set -eu
cd "$(dirname "$0")/.."
out=${FASTBUILD_OUT:-${TMPDIR:-/tmp}}
mkdir -p "$out"
tmp=$(mktemp -d "$out/tdr-dispatch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
sed -n '/^static inline void dispatchFallback(.*) {$/,/^}$/p
        /^static void watchRun(.*) {$/,/^}$/p' xe_core.cpp > "$tmp/watch.inc"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -I. -I"$tmp" "$@" -x c++ -o "$tmp/test" - <<'CPP'
#include "xe_mtl_dispatch.h"
#include "xe_bcs_gen125.h"
#include "xe_lr.h"
#include "xe_recovery.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using thread_call_param_t = void *;
constexpr unsigned kMaxGucIds = 1, kSchedOff = 1;
constexpr uint64_t sec = 1000000000ull;
struct Vm { bool lr; unsigned asid; } vm;
struct Engine { unsigned gt; } engine;
struct XeQueue {
    Vm *vm = &::vm;
    Engine *eng = &engine;
    bool closed, banned, dependencyFailed, schedOffSent, kernel;
    unsigned slot, tdr, gucId, cls, wdSeq, tdrSample, lrPastSeq, submitted = 1;
    uint64_t tdrSince, wdSince = sec;
    const char *name = "client";
} queue, *gQueueByGuc[2][kMaxGucIds];
struct Device {
    bool isDgfx;
    int sendError;
    int guc(const unsigned *msg, unsigned, unsigned) { CHECK(msg[0] == 0x1001 && msg[2] == 1); return sendError; }
} dev, *gDev = &dev, *gXePlat = &dev;
struct { unsigned tdrChecks, watchdogBans, tdrRearms, tdrNotStarted; } gStats;
struct { unsigned stuckResets, notStartedResets, stuckOff; } gRecSt;
struct { unsigned pastTimeout; } gLrSt;
unsigned gGucState[2][1], gTdrWait[2][1], gMtlDispatchFaults, gResetOkGen, done, started, resets;
uint64_t gDomResetNs[16], now, ran;
int gTlbInring, gBindAsync, gIrqWake, gJobTimeoutMs = 10000, gSchedLock;
bool gMtlDispatch, gResetting, gWatchArmed;
const char *gResetWhy;
uint64_t nowNs() { return now; }
unsigned seqnoOf(unsigned) { return done; }
unsigned slotWord(unsigned, unsigned) { return started; }
unsigned ctxTimestamp(XeQueue *) { return 42; }
uint64_t tdrRunMs(XeQueue *) { return ran; }
int jobKarma(XeQueue *, unsigned) { return 1; }
void queueSchedOff(XeQueue *q) { q->schedOffSent = true; }
void queueKickOff(XeQueue *q) { q->tdr = 2; }
void queueBan(XeQueue *q) { q->banned = true; }
void xeGtReset(const char *) { ++resets; }
void umaRequestResetLocked(unsigned) { ++resets; }
void g2hLog(const char *, ...) {}
const char *queueWhere(XeQueue *, char *, size_t) { return ""; }
void tlbStallCheck(uint64_t) {} void xeTlbWordPublish() {}
void IOLockLock(int) {} void IOLockUnlock(int) {}
void diagTimeline(XeQueue *, const char *, bool) {} void engineDump(const char *, XeQueue *) {}
void schedKick() {} void wakeAll() {} void watchArm() {}
#include "watch.inc"

void init(unsigned gt = 0, bool mtl = true) {
    queue = {}; vm = {}; gStats = {};
    engine.gt = gt;
    gQueueByGuc[gt][0] = &queue;
    gQueueByGuc[!gt][0] = nullptr;
    gGucState[gt][0] = gTdrWait[gt][0] = 0;
    gMtlDispatch = mtl; dev.isDgfx = !mtl; dev.sendError = 0;
    gMtlDispatchFaults = resets = done = 0;
    started = gTlbInring = gIrqWake = 1;
    gBindAsync = 2;
    now = 11 * sec; ran = 50;
}
void run() { watchRun(nullptr, nullptr); }
void state(bool failed) {
    CHECK(gMtlDispatchFaults == (failed ? unsigned(kXeDispatchJobTimeout) : 0));
    CHECK(gTlbInring == !failed && gBindAsync == (failed ? 0 : 2) && gIrqWake == !failed);
}
int main() {
    for (unsigned completed : {0u, 1u}) {
        init(); run(); CHECK(queue.tdr == 1 && queue.schedOffSent); state(false);
        done = completed; ran = 9523; gGucState[0][0] = kSchedOff; run();
        CHECK(gStats.tdrRearms == 1 && !queue.tdr && !queue.banned && !resets); state(false);
        init(); run(); done = completed; dev.sendError = ETIMEDOUT; gGucState[0][0] = kSchedOff; run();
        state(!completed);
    }
    for (bool stuck : {false, true}) {
        init(); run(); gGucState[0][0] = kSchedOff;
        if (stuck) queue.tdrSample = 42; else ran = 9524; // 5% margin
        run(); CHECK(queue.banned && !resets); state(true);
    }
    for (unsigned gt : {0u, 1u}) {
        init(gt); run(); now += 5 * sec; run(); state(false);
        ++now; run(); CHECK(gt ? queue.banned : resets == 1); state(true);
    }
    init(); started = 0; run(); CHECK(resets == 1); state(true);
    init(1); started = 0; run(); CHECK(queue.tdr == 2); state(true);
    init(); queue.kernel = true; run(); CHECK(resets == 1); state(true);
    init(); vm.lr = true; run(); CHECK(!queue.tdr && !resets); state(false);
    init(0, false); run(); ran = 11000; gGucState[0][0] = kSchedOff; run();
    CHECK(queue.banned); state(false);
    std::puts("tdr_dispatch_test: transient, completion, ban, reset, disable timeout, LR and BMG passed");
}
CPP
"$tmp/test"

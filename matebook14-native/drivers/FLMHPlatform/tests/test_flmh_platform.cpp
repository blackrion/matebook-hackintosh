#include "cpu_guard.h"
#include "kbd_hid.h"
#include <atomic>
#include <mutex>
#include <thread>
#include <stdio.h>
#include <initializer_list>
#include <string.h>
#include "hwp_math.h"
#include "hwp_local.h"
#include <stdlib.h>
#include "smc_telemetry.h"
#include "idle_attribution.h"
static int fails;
static void eq(const char *what, uint64_t got, uint64_t want) {
    if (got != want) { printf("FAIL %s: got 0x%llx want 0x%llx\n", what, (unsigned long long)got, (unsigned long long)want); fails++; }
}
static uint64_t req(uint32_t min, uint32_t max, uint32_t des, uint32_t epp) {
    return (uint64_t)min | ((uint64_t)max << 8) | ((uint64_t)des << 16) | ((uint64_t)epp << 24);
}
static void testKeyboard() {
    using namespace kbd;
    const uint16_t vectors[] = {0x0000, 0x0010, 0x1230, 0x8000, 0xfff0};
    uint16_t v = 0;
    uint8_t buf[32] = {};
    for (auto wire : vectors) {
        eq("encode LKSB", encode(wire >> 4, buf), true);
        eq("wire LKSB", buf[0] * 256 + buf[1], wire);
        eq("decode LKSB", decode(buf, 2, v), true);
        eq("decoded LKSB", v, wire >> 4);
    }
    eq("over range", encode(4096, buf), false);
    eq("short", decode(buf, 1, v), false);
    eq("long", decode(buf, 3, v), false);
    eq("null", decode(nullptr, 2, v), false);
    buf[1] |= 1;
    eq("padding", decode(buf, 2, v), false);
    for (unsigned value = 0; value <= 4095; ++value) {
        eq("rising", target(value, 2), !value ? 0 : value < 3072 ? 2 : 4);
        eq("falling", target(value, 4), !value ? 0 : value < 2944 ? 2 : 4);
    }
    for (int n = -1; n <= 5; ++n) {
        const bool valid = n == 0 || n == 2 || n == 4;
        eq("SLIV whitelist", command(true, n, buf), valid);
        if (!valid) continue;
        eq("SLIV bytes", buf[0] == 2 && buf[1] == 7 && buf[2] == n, true);
        for (int i = 3; i < 32; ++i) eq("zero tail", buf[i], 0);
        uint8_t reply[] = {0, 0, uint8_t(n * 25)};
        eq("GLIV percent", parse(false, 2, reply, 3).level, n);
    }
    eq("GLIV", command(false, 0, buf) && buf[0] == 2 && buf[1] == 6 && !buf[2], true);
    eq("GLIV argument", command(false, 2, buf), false);
    uint8_t bad[] = {0, 0, 4};
    eq("unknown percent", parse(false, 2, bad, 3).error, UnknownLevel);
    eq("wrong package", parse(false, 1, bad, 3).error, Package);
    eq("missing buffer", parse(false, 2, nullptr, 3).error, Package);
    eq("short GLIV", parse(false, 2, bad, 2).error, Package);
    eq("short SLIV", parse(true, 2, bad, 0).error, Package);
    bad[1] = 1;
    eq("GLIV high status", parse(false, 2, bad, 3).error, Status);
    eq("SLIV single status", parse(true, 2, bad, 1).error, OK);
    bad[0] = 1;
    eq("SLIV failure", parse(true, 2, bad, 3).error, Status);
    eq("GLIV failure", parse(false, 2, bad, 3).error, Status);

    Controller c {};
    bool merged = false, missing = true, ignore = false, interrupt = false;
    int level = 0;
    auto request = [&](uint16_t value) { return c.inbox.request(value, merged, c.inbox.load()); };
    auto exchange = [&](bool write, int n) -> Reply {
        if (missing) return {NoDevice};
        if (write && !ignore) level = n;
        if (write && interrupt) { interrupt = false; request(1); }
        return {OK, 0, level};
    };
    auto poll = [&](bool refresh) { c.poll(refresh, exchange, [] { return 123ULL; }); };
    poll(true);
    poll(false);
    eq("no immediate retry", c.reads, 1);
    eq("no phantom key", request(1), false);
    missing = false;
    poll(true);
    eq("GLIV recovery on next refresh", c.available, true);
    eq("recovered write accepted", request(1), true);
    c = {};
    missing = true;
    for (int i = 0; i < 10; ++i) poll(true);
    eq("bounded probe retries", c.reads, 3);
    eq("unavailable blocks writes", request(1), false);
    c.suspend();
    missing = false;
    poll(false);
    for (int n = 1; n <= 4095; ++n) {
        eq("accepted", request(n), true);
        eq("merged", merged, n != 1);
    }
    poll(false);
    eq("one write", c.writes, 1);
    eq("latest only", c.applied, 4095);
    eq("high", level, 4);
    level = 0; // Fn changed the EC before the next refresh.
    request(4095);
    poll(false);
    eq("same cached target restores Fn change", level, 4);
    eq("corrective SLIV", c.writes, 2);
    const auto priorReads = c.reads;
    request(3000);
    poll(false);
    eq("same level", c.writes, 2);
    eq("GLIV before dedup", c.reads, priorReads + 1);
    eq("preserve exact value", Mailbox::value(c.inbox.load()), 3000);
    request(0);
    const auto stale = c.inbox.load();
    c.suspend();
    eq("sleep blocks write", request(2), false);
    level = 2;
    poll(false);
    eq("wake reads only", c.writes, 2);
    eq("firmware wins", Mailbox::value(c.inbox.load()), 2048);
    eq("stale writer", c.inbox.request(0, merged, stale), false);
    level = 0;
    poll(true);
    eq("Fn change", Mailbox::value(c.inbox.load()), 0);
    poll(false);
    eq("no replay", c.writes, 2);
    interrupt = true;
    request(4095);
    poll(false);
    eq("write during EC survives", Mailbox::value(c.inbox.load()), 1);
    poll(false);
    eq("newest applied", level, 2);
    ignore = true;
    request(0);
    poll(false);
    eq("readback mismatch", c.mismatches, 1);
    eq("mismatch not applied", c.applied + 1, Mailbox::seq(c.inbox.load()));
    eq("actual restored", Mailbox::value(c.inbox.load()), 2048);
    poll(false);
    eq("no write loop", c.writes, 5);
}

// Parse HID short items independently of the driver's report codec.
static void testHidDescriptor() {
    const auto &bytes = kbd::hid::descriptor;
    unsigned page = 0, usage = 0, bits = 0, count = 0, offset = 0;
    unsigned low = ~0U, high = 0, depth = 0, features = 0, apps = 0;
    for (size_t pos = 0; pos < sizeof(bytes); ) {
        const unsigned prefix = bytes[pos++];
        unsigned n = prefix & 3;
        if (n == 3) n = 4;
        if (n > sizeof(bytes) - pos) { eq("truncated HID item", 1, 0); return; }
        unsigned v = 0;
        for (unsigned i = 0; i < n; ++i) v |= unsigned(bytes[pos++]) << (8 * i);
        switch (prefix & 0xfc) {
            case 0x04: page = v; break;
            case 0x08: usage = v; break;
            case 0x14: low = v; break;
            case 0x24: high = v; break;
            case 0x74: bits = v; break;
            case 0x94: count = v; break;
            case 0xa0:
                eq("top level", depth++, 0);
                eq("application", v, 1);
                eq("application page", page, 0xff00);
                eq("keyboard backlight", usage, 15);
                ++apps;
                usage = 0;
                break;
            case 0x90:
            case 0xb0:
                eq("CoreBrightness Feature type", (prefix & 0xfc) == 0xb0 ?
                   kIOHIDElementTypeFeature : kIOHIDElementTypeOutput, 0x101);
                eq("Feature item", prefix, 0xb1);
                eq("inside application", depth, 1);
                eq("feature page", page, 0xff70);
                eq("Level then LevelFadeSpeed", usage, features + 1);
                eq("data variable absolute", v, 2);
                eq("one field", count, 1);
                eq("16-bit field", bits, 16);
                eq("aligned bit offset", offset, 16 * features);
                eq("unsigned", low, 0);
                eq("range", high, features ? 65535 : 4095);
                offset += bits * count;
                ++features;
                usage = 0;
                break;
            case 0xc0:
                eq("collection closed", depth--, 1);
                eq("descriptor end", pos, sizeof(bytes));
                break;
            default: eq("unexpected item (including report ID or input)", prefix, 0xff); break;
        }
    }
    eq("one collection", apps, 1);
    eq("balanced descriptor", depth, 0);
    eq("two features", features, 2);
    eq("exact report length", offset, kbd::hid::size * 8);
}

static void testHidReports() {
    using namespace kbd;
    Controller c {};
    uint8_t bytes[4] = {0xff, 0x0f, 0x34, 0x12};
    uint16_t level = 0, fade = 0;
    eq("reject input", hid::validSet(kIOHIDReportTypeInput, 0, 4), false);
    eq("reject output", hid::validSet(kIOHIDReportTypeOutput, 0, 4), false);
    eq("accept feature", hid::validSet(kIOHIDReportTypeFeature, 0, 4), true);
    for (unsigned id = 1; id <= 255; ++id) eq("numbered report", hid::validSet(kIOHIDReportTypeFeature, id, 4), false);
    eq("upper option flags", hid::validSet(kIOHIDReportTypeFeature, 0xff00, 4), true);
    eq("get rejects output", hid::validGet(kIOHIDReportTypeOutput, 0, 8), false);
    eq("get rejects numbered report", hid::validGet(kIOHIDReportTypeFeature, 1, 8), false);
    uint8_t large[8] = {};
    memset(large, 0xa5, sizeof(large));
    eq("large get", hid::encode(Mailbox::Ready | 0xabc, 0x1234, large, sizeof(large)), true);
    const uint8_t expected[] = {0xbc, 0x0a, 0x34, 0x12, 0xa5, 0xa5, 0xa5, 0xa5};
    eq("only four bytes written", memcmp(large, expected, sizeof(large)), 0);
    eq("null set", hid::decode(nullptr, 4, level, fade), false);
    eq("null get", hid::encode(Mailbox::Ready, 0, nullptr, 4), false);
    eq("unprobed get", hid::encode(c.inbox.load(), 0, bytes, 4), false);
    for (size_t n = 0; n <= 8; ++n) {
        eq("get buffer length", hid::validGet(kIOHIDReportTypeFeature, 0, n), n >= 4);
        eq("set payload length", hid::validSet(kIOHIDReportTypeFeature, 0, n), n == 4);
        if (n == 4) continue;
        eq("set length", hid::decode(bytes, n, level, fade), false);
        eq("get capacity", hid::encode(Mailbox::Ready, 0, large, n), n >= 4);
    }
    eq("max report", hid::decode(bytes, 4, level, fade), true);
    eq("LE level", level, 4095);
    eq("LE fade", fade, 0x1234);
    bytes[1] = 16;
    eq("overrange", hid::decode(bytes, 4, level, fade), false);
    for (unsigned i = 0; i <= 4095; ++i) {
        eq("get", hid::encode(Mailbox::Ready | i, 65535, bytes, 4), true);
        eq("set", hid::decode(bytes, 4, level, fade), true);
        eq("round trip", level, i);
        eq("max fade", fade, 65535);
    }
    int hw = 0;
    auto poll = [&] {
        c.poll(false, [&](bool write, int value) -> Reply {
            if (write) hw = value;
            return {OK, 0, hw};
        }, [] { return 1ULL; });
    };
    poll();
    const uint8_t lksb[] = {0x80, 0};
    std::atomic<unsigned> accepted{0}, merges{0};
    auto writer = [&](bool hidInput) {
        for (int i = 0; i < 2000; ++i) {
            uint16_t v, speed;
            bool merged = false;
            const bool ok = hidInput ? hid::decode(bytes, 4, v, speed) : decode(lksb, 2, v);
            if (ok && c.inbox.request(v, merged, c.inbox.load())) {
                ++accepted;
                if (merged) ++merges;
            }
        }
    };
    std::thread a(writer, true), b(writer, false);
    a.join();
    b.join();
    eq("all requests accepted", accepted.load(), 4000);
    eq("single pending request", merges.load(), 3999);
    eq("no inline EC write", c.writes, 0);
    bool merged = false;
    eq("final HID target", c.inbox.request(level, merged, c.inbox.load()), true);
    poll();
    eq("one SLIV", c.writes, 1);
    eq("latest HID wins", hw, 4);
    eq("queue off", c.inbox.request(0, merged, c.inbox.load()), true);
    const auto stale = c.inbox.load();
    c.suspend();
    eq("sleep get", hid::encode(c.inbox.load(), 0, bytes, 4), false);
    eq("sleep set", c.inbox.request(level, merged, c.inbox.load()), false);
    hw = 2;
    poll();
    eq("old epoch", c.inbox.request(level, merged, stale), false);
    eq("wake without replay", c.writes, 1);
    eq("wake get", hid::encode(c.inbox.load(), 0, bytes, 4), true);
    eq("wake GLIV level", bytes[0] | (bytes[1] << 8), 2048);
}

static void testPl1Transactions() {
    // Stop a wake at lock acquisition, complete a sysctl first, then allow
    // wake to run. Reading the target outside the lock would replay 55 W.
    struct Gate {
        std::mutex mutex;
        std::atomic<bool> waiting {false};
        void lock() { waiting = true; mutex.lock(); }
        void unlock() { mutex.unlock(); }
    } gate;
    FlmhPl1State state;
    const uint64_t bios = FLMH_RAPL_PL1_ENABLE | (45ULL << 3);
    uint64_t reg = bios;
    int writes = 0;
    auto apply = [&](int watts) {
        reg = watts ? flmh_rapl_set_pl1(3, reg, watts, 15, 65) : flmh_rapl_restore_pl1(reg, bios);
        ++writes;
        return 0;
    };
    eq("boot profile", state.update(gate, 55, nullptr, apply), 0);
    for (int request : {30, 0}) {
        std::thread wake;
        eq("sysctl succeeds", state.update(gate, 55, &request, [&](int watts) {
            gate.waiting = false;
            wake = std::thread([&] { state.update(gate, 55, nullptr, apply); });
            while (!gate.waiting) std::this_thread::yield();
            return apply(watts);
        }), 0);
        wake.join();
        eq("wake follows current target", flmh_rapl_pl1_watts(3, reg), request ? 30 : 45);
        eq("committed target", state.committed, request);
    }
    eq("no stale replay after BIOS restore", writes, 4);
    int value = 40;
    eq("write rejected", state.update(gate, 55, &value, [](int) { return 1; }), 1);
    eq("failed write cannot replace BIOS policy", state.committed, 0);
    state.update(gate, 55, &value, apply);
    value = 0;
    eq("restore rejected", state.update(gate, 55, &value, [](int) { return 1; }), 1);
    reg = bios;
    state.update(gate, 55, nullptr, apply);
    eq("profile retries last successful target", flmh_rapl_pl1_watts(3, reg), 40);
}

static void testIdle() {
    using namespace FlmhIdle;
    Slot slots[3]{};
    Sample s{};
    Checkpoint boot[6]{};
    FlmhIdle::Point point{};
    char buf[1536];
    unsigned calls = 0;
    auto read = [&](uint64_t &a, uint64_t &b) {
        a = 7; b = ++calls;
        slots[0].poll(2 * Interval, [](uint64_t &, uint64_t &) { return false; });
        return true;
    };
    eq("unseen", slots[0].snapshot(s), 0);
    slots[0].poll(0, read);
    slots[0].poll(Interval - 1, read);
    eq("throttled", calls, 1);
    eq("seen", slots[0].snapshot(s), 1);
    eq("initial baseline", s.prev_cc7, 1);
    slots[0].poll(Interval, read);
    eq("250 ms", calls, 2);
    eq("second sample", slots[0].snapshot(s), 1);
    eq("previous", s.prev_cc7, 1);
    eq("advanced", s.cc7, 2);
    slots[1].poll(0, [](uint64_t &a, uint64_t &) { a = 3; return true; });
    slots[2].poll(Stale, [](uint64_t &, uint64_t &) { return false; });
    slots[2].poll(Stale + 1, read);
    eq("failure throttled", calls, 2);
    eq("failure unseen", slots[2].snapshot(s), 0);
    point.pc2 = 4403968764ULL;
    boot[0].publish(point);
    point.uptime_ms = 15000;
    point.pc2 += 9;
    boot[1].publish(point);
    point.uptime_ms = 20000;
    boot[2].publish(point);
    const size_t n = format(buf, sizeof(buf), point, -1, 1, boot, slots, 3, Stale);
    eq("terminated", n, strlen(buf));
    eq("age classification", strstr(buf, "seen_cpus=2 advancing_cc67_cpus=1 stale_cpus=1") != nullptr, 1);
    eq("boot delta", strstr(buf, "boot[1]=ms:15000:pc2=4403968773:on=0:resc=0:d=9") != nullptr, 1);
    eq("frozen and pending", strstr(buf, ":d=0 boot[3]=na") != nullptr, 1);
    eq("cpu text", strstr(buf, "\nc0:7/2@750ms c1:3/0@1000ms") != nullptr, 1);
    for (size_t cap = 0; cap <= n + 1; ++cap) {
        buf[cap] = '!';
        eq("bounded", format(buf, cap, point, -1, 1, boot, slots, 3, Stale), cap ? cap - 1 : 0);
        eq("guard", buf[cap], '!');
        if (cap) eq("null", buf[cap - 1], 0);
    }
    Slot concurrent{};
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (uint64_t i = 1; i <= 50000; ++i)
            concurrent.poll(i * Interval, [i](uint64_t &a, uint64_t &b) { a = i; b = ~i; return true; });
        done.store(true);
    });
    do {
        if (concurrent.snapshot(s)) {
            eq("paired", s.cc6, ~s.cc7);
            eq("previous pair", s.prev_cc6, ~s.prev_cc7);
            eq("timestamp", s.stamp_ns, s.cc6 * Interval);
        }
    } while (!done.load());
    writer.join();
    eq("last snapshot", concurrent.snapshot(s), 1);
    eq("final counter", s.cc6, 50000);
}

#if defined(__APPLE__) && defined(__x86_64__)
static uint64_t captured[3];
void flmhHwpLocalCommit(uint64_t raw, uint64_t nextPkg, unsigned flags) {
    captured[0] = raw; captured[1] = nextPkg; captured[2] = flags;
    __asm__ volatile("xorq %%r9, %%r9\n xorq %%r10, %%r10\n xorq %%r11, %%r11\n"
                     "xorq %%rdi, %%rdi\n xorq %%rdx, %%rdx\n xorq %%rsi, %%rsi\n"
                     : : : "r9", "r10", "r11", "rdi", "rdx", "rsi", "cc");
}

// Reproduce the live register contract at +1b3, including XCPM's frame
// alignment. The shared bridge only calls the capture function above.
__attribute__((naked, noinline)) static void exerciseBridge(uint64_t *, uint64_t, uint64_t, uint64_t,
                                                            uint64_t, uint64_t) {
    __asm__ volatile(
        "pushq %rbp\n movq %rsp, %rbp\n pushq %rbx\n pushq %rax\n"
        "movq %rsi, %rbx\n movq %r8, %r10\n movq $0x1234, %r11\n"
        "movl %r9d, %eax\n movq %r9, %rsi\n shrq $32, %rsi\n"
        "leaq 1f(%rip), %r8\n movq %r8, _flmhHwpContinue(%rip)\n"
        "jmp _flmhHwpLocalBridge\n"
        "1: movq %rax, (%rdi)\n movq %rcx, 8(%rdi)\n movq %rdx, 16(%rdi)\n"
        "movq %rsi, 24(%rdi)\n movq %r8, 32(%rdi)\n movq %r9, 40(%rdi)\n"
        "movq %r10, 48(%rdi)\n movq %r11, 56(%rdi)\n movq %rbx, 64(%rdi)\n"
        "addq $8, %rsp\n popq %rbx\n popq %rbp\n retq\n");
}
#endif

static void testLocalSite() {
    uint8_t bytes[FlmhLocal::Size] = {};
    eq("unsupported build", FlmhLocal::matches(bytes, sizeof bytes, FlmhLocal::Entry), false);
    if (const char *path = getenv("FLMH_XCPM_WINDOW")) {
        FILE *fp = fopen(path, "rb");
        eq("KDK fixture opened", fp != nullptr, true);
        if (!fp) return;
        eq("KDK fixture length", fread(bytes, 1, sizeof bytes, fp), sizeof bytes);
        fclose(fp);
        eq("25G342 matched", FlmhLocal::matches(bytes, sizeof bytes, FlmhLocal::Entry), true);
        eq("short window", FlmhLocal::matches(bytes, sizeof bytes - 1, FlmhLocal::Entry), false);
        eq("relocated routine", FlmhLocal::matches(bytes, sizeof bytes, FlmhLocal::Entry + 1), false);
        eq("local MOV ECX", bytes[FlmhLocal::Write], 0xb9);
        eq("resume MOV ECX", bytes[FlmhLocal::Resume], 0x8b);
        for (uint8_t &v : bytes) {
            v ^= 1;
            eq("mutated build", FlmhLocal::matches(bytes, sizeof bytes, FlmhLocal::Entry), false);
            v ^= 1;
        }
    }
#if defined(__APPLE__) && defined(__x86_64__)
    const uint64_t raw = FLMH_HWP_PKG_CONTROL | FLMH_HWP_VALID_DES | req(4, 45, 6, 128);
    const uint64_t low = req(4, 45, 31, 0), high = 128ULL << 24;
    uint64_t regs[9] = {};
    exerciseBridge(regs, low, 45, 0x107, high, raw);
    eq("local input", captured[0], raw);
    eq("proposed package", captured[1], low | high);
    eq("dirty flags", captured[2], 7);
    const uint64_t want[] = {uint32_t(raw), 0x774, 45, raw >> 32, 45, raw, high, 0x1234, low};
    for (unsigned i = 0; i < 9; ++i) eq("XCPM live register preserved", regs[i], want[i]);
#endif
}

static void testMergedHwp() {
    const uint64_t turbo = req(4, 45, 45, 128), raw = FLMH_HWP_PKG_CONTROL | turbo;
    const uint64_t thermal = req(4, 20, 20, 128), lpm = req(4, 25, 20, 192);
    FlmhHwpState state{};
    FlmhHwpPolicy policy{57, 45, 1, 1, 48, 128};
    uint64_t hw = raw, pkg = turbo;
    unsigned writes = 0, pkgReads = 0, localReads = 0;
    auto commit = [&](uint64_t local, uint64_t proposed, unsigned flags) {
        return flmh_hwp_local_commit(state, policy, local, proposed, flags,
            [&] { ++pkgReads; return pkg; }, [&] { ++localReads; return hw; },
            [&](uint64_t value) { hw = value; ++writes; });
    };
    auto post = [&] {
        const auto base = state.resolve(hw);
        const auto value = policy.target(base, pkg);
        if (hw != value) { hw = value; ++writes; }
        state.committed(base, value);
    };
    // The previous wrapper receives Apple's unscaled value every time. Its
    // own applied value alone cannot distinguish a fresh local write.
    unsigned oldWrites = 0;
    FlmhHwpState old{};
    for (unsigned i = 0; i < 10000; ++i) {
        ++oldWrites;
        const auto base = old.resolve(raw);
        const auto target = policy.target(base, pkg);
        if (target != raw) ++oldWrites;
        old.committed(base, target);
        const auto r = commit(raw, thermal, 1); // no package write this time
        eq("merged or confirmed", r == (i ? FlmhLocalResult::Unchanged : FlmhLocalResult::Merged), true);
        post();
        eq("P turbo 57", (hw >> 8) & 255, 57);
        eq("AC EPP 48", (hw >> 24) & 255, 48);
    }
    eq("unmerged writes", oldWrites, 20000);
    eq("merged writes", writes, 1);
    eq("elision verified in HW", localReads, 9999);
    // A matching software shadow after a real HW reset still needs a write.
    hw = raw;
    commit(raw, thermal, 1);
    eq("lost override restored", writes, 2);
    const unsigned reads = pkgReads;
    commit(raw, thermal, 3);
    eq("incoming package used directly", pkgReads, reads);
    pkg = thermal;
    post();
    eq("thermal no double write", writes, 3);
    eq("thermal ceiling", (hw >> 8) & 255, 25);
    eq("no aggressive thermal EPP", (hw >> 24) & 255, 128);
    // A 772h-only update bypasses the bridge and must still be observed.
    pkg = lpm;
    post();
    eq("package-only update", writes, 4);
    eq("LPM ceiling", (hw >> 8) & 255, 32);
    eq("LPM EPP follows package", (hw & FLMH_HWP_VALID_EPP) == 0, true);
    pkg = turbo;
    policy.ac = 0; policy.eppBat = 160;
    post();
    eq("battery EPP", (hw >> 24) & 255, 160);
    const auto fresh = hw;
    commit(fresh, thermal, 1);
    eq("authoritative local intent", state.lastXcpm, fresh);
    policy.on = 0;
    policy.eppBat = -1;
    post();
    eq("disable restores exact last Apple request", hw, fresh);
    policy.on = 1;
    for (unsigned high : {36u, 45u, 57u, 255u}) {
        policy.highest = high;
        for (int ac : {-1, 0, 1}) {
            policy.ac = ac;
            for (auto next : {turbo, thermal, lpm, req(4, 45, 0, 128), req(4, 45, 6, 128)}) {
                for (auto valid : {0ULL, FLMH_HWP_VALID_MAX, FLMH_HWP_VALID_DES, FLMH_HWP_VALID_EPP,
                                   FLMH_HWP_VALID_MIN | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES}) {
                    const auto local = raw | valid;
                    const unsigned before = writes;
                    const auto r = commit(local, next, 0xf);
                    pkg = next;
                    post();
                    eq("same final bits as native + post hook", hw,
                       flmh_hwp_rescale_scaled(local, pkg, high, 45, ac, 48, -1));
                    if (high == 57) eq("one write bound", writes <= before + 1, true);
                    else eq("non-P pass through", r == FlmhLocalResult::Native, true);
                }
            }
        }
    }
}

static void testIdleWake() {
    using namespace FlmhIdle;
    static_assert(sizeof(Slot) == 64, "one per-CPU cache line");
    Slot slot{};
    Sample s{};
    auto sample = [](uint64_t &a, uint64_t &b) { a = 400; b = 100; return true; };
    slot.poll(Interval, sample);
    eq("sleep hides previous slots", slot.snapshot(s, 1), false);
    eq("no old sample at wake", slot.snapshot(s, 2), false);
    slot.poll(Interval + 1, [](uint64_t &a, uint64_t &b) { a = 7; b = 3; return true; }, 2);
    eq("wake bypasses old deadline", slot.snapshot(s, 2), true);
    eq("wake CC7 baseline", s.prev_cc7, 3);
    eq("wake CC6 baseline", s.prev_cc6, 7);
    slot.poll(4 * Interval, sample, 0);
    eq("pre-sleep delayed writer rejected", slot.snapshot(s, 2) && s.cc7 == 3, true);
    Timeline w{};
    w.begin(100, false);
    eq("initial checkpoint", w.take(100), 0);
    eq("no early callback", w.take(101) == -1, true);
    FlmhHwpPolicy early{57, 45, 1, -1, 48, 128};
    const auto turbo = req(4, 45, 45, 128);
    eq("boot P-core scaling before power match", (early.target(turbo, 0) >> 8) & 255, 57);
    eq("unknown boot supply keeps EPP", (early.target(turbo, 0) >> 24) & 255, 128);
    early.ac = 1;
    eq("AC boot demand", (early.target(turbo, 0) >> 24) & 255, 48);
    eq("boot 15s", w.take(w.next()), 1);
    eq("package checkpoint anchored to first sample", Timeline::packageDeadline(100), 100 + 20000 * Millisecond);
    eq("no second 20s sample", w.take(Timeline::packageDeadline(100)) == -1, true);
    eq("profile owns boot 20s", w.take(w.next()), 3);
    w.pause();
    eq("stale call cancelled", w.take(UINT64_MAX) == -1, true);
    w.begin(200, true);
    for (unsigned i = 0; i < 6; ++i) {
        eq("wake checkpoint", w.take(w.next()), i);
        eq("old callback cannot duplicate", w.take(200) == -1, true);
    }
    eq("no overrun after 90s", w.next(), 0);
    eq("exhausted checkpoint", w.take(UINT64_MAX) == -1, true);
}

int main(void) {
    testLocalSite();
    testMergedHwp();
    testIdleWake();
    testIdle();
    testPl1Transactions();
    testHidDescriptor();
    testHidReports();
    testKeyboard();
    eq("idle stock", flmh_idle_valid(0x60,0x40,0x10,0,0,1),1);
    eq("idle legacy c8/c10", flmh_idle_valid(0x60,0x40,0x10,1,1,0),1);
    eq("idle tahoe all-1", flmh_idle_valid(0x60,0x40,0x10,1,1,1),1);
    eq("idle layout stock", flmh_idle_layout(0x60,0x40,0x10,0,0,1), FLMH_IDLE_EXCLUSIVE);
    eq("idle layout c8/c10", flmh_idle_layout(0x60,0x40,0x10,1,1,0), FLMH_IDLE_EXCLUSIVE);
    eq("idle layout tahoe all-1", flmh_idle_layout(0x60,0x40,0x10,1,1,1), FLMH_IDLE_ALL_ENABLED);
    eq("idle unknown", flmh_idle_valid(0x60,0x40,0x11,0,0,1),0);
    eq("idle mixed 1,0,1", flmh_idle_valid(0x60,0x40,0x10,1,0,1),0);
    eq("idle mixed 0,1,1", flmh_idle_valid(0x60,0x40,0x10,0,1,1),0);
    eq("idle all-0 invalid", flmh_idle_valid(0x60,0x40,0x10,0,0,0),0);
    eq("idle mixed 1,0,0", flmh_idle_valid(0x60,0x40,0x10,1,0,0),0);
    eq("idle mixed 0,1,0", flmh_idle_valid(0x60,0x40,0x10,0,1,0),0);
    eq("idle bad enable value", flmh_idle_valid(0x60,0x40,0x10,2,2,1),0);
    eq("Meteor Lake", flmh_model(0xA06A4),1);
    eq("other model", flmh_model(0x90672),0);

    // package thermal readout: TjMax=110C (0x6E << 16), delta=38C -> 72C
    const uint64_t tj110 = 110ULL << 16;
    eq("tjmax 110", (uint64_t)flmh_pkg_tjmax_c(tj110), 110);
    eq("pkg temp 72C", (uint64_t)flmh_pkg_temp_c(tj110, 38ULL << 16), 72);
    eq("tjmax invalid", (uint64_t)(flmh_pkg_tjmax_c(0) < 0), 1);
    eq("pkg temp invalid", (uint64_t)(flmh_pkg_temp_c(0, 10ULL << 16) < 0), 1);

    // RAPL MSR 0x610 decode/encode: unit=1/8W (shift=3), PL1=45W (360=0x168), PL2=64W (512=0x200), tau+clamp preserved
    const uint64_t unit8 = 0x000A0E03ULL;
    const uint64_t rapl45 = (512ULL << 32) | (1ULL << 47) | (0x54ULL << 17) | (1ULL << 16) | FLMH_RAPL_PL1_ENABLE | (45ULL << 3);
    eq("rapl pl1 45W", flmh_rapl_pl1_watts(unit8, rapl45), 45);
    eq("rapl pl2 64W", flmh_rapl_pl2_watts(unit8, rapl45), 64);
    const uint64_t rapl55 = flmh_rapl_set_pl1(unit8, rapl45, 55, 15, 65);
    eq("rapl set 55W pl1", flmh_rapl_pl1_watts(unit8, rapl55), 55);
    eq("rapl set 55W pl2 kept", flmh_rapl_pl2_watts(unit8, rapl55), 64);
    eq("rapl set 55W upper+window kept", rapl55 & ~FLMH_RAPL_PL1_MASK, rapl45 & ~FLMH_RAPL_PL1_MASK);
    eq("rapl clamp high 90->65W", flmh_rapl_pl1_watts(unit8, flmh_rapl_set_pl1(unit8, rapl45, 90, 15, 65)), 65);
    eq("rapl clamp low 5->15W", flmh_rapl_pl1_watts(unit8, flmh_rapl_set_pl1(unit8, rapl45, 5, 15, 65)), 15);
    const uint64_t rapl_locked = rapl45 | FLMH_RAPL_LOCK_BIT;
    eq("rapl lock refused", flmh_rapl_set_pl1(unit8, rapl_locked, 55, 15, 65), rapl_locked);
    // restore PL1 RMW: keeps runtime PL2 (80W), PL1 clamp, and time windows while restoring BIOS PL1 (45W) + enable bit
    const uint64_t rapl_rt = (640ULL << 32) | (1ULL << 47) | (0x62ULL << 17) | (0ULL << 16) | FLMH_RAPL_PL1_ENABLE | (55ULL << 3);
    const uint64_t rapl_restored = flmh_rapl_restore_pl1(rapl_rt, rapl45);
    eq("rapl restore pl1 45W", flmh_rapl_pl1_watts(unit8, rapl_restored), 45);
    eq("rapl restore keeps rt pl2 80W", flmh_rapl_pl2_watts(unit8, rapl_restored), 80);
    eq("rapl restore keeps upper+clamp+tau", rapl_restored & ~FLMH_RAPL_PL1_FIELD_MASK, rapl_rt & ~FLMH_RAPL_PL1_FIELD_MASK);
    eq("rapl restore bios disabled", flmh_rapl_restore_pl1(rapl_rt, rapl45 & ~FLMH_RAPL_PL1_ENABLE) & FLMH_RAPL_PL1_ENABLE, 0);
    eq("rapl restore lock refused", flmh_rapl_restore_pl1(rapl_rt | FLMH_RAPL_LOCK_BIT, rapl45), rapl_rt | FLMH_RAPL_LOCK_BIT);
    eq("rapl restore zero bios noop", flmh_rapl_restore_pl1(rapl_rt, 0), rapl_rt);

    // Proportional P-core HWP scaling (turbo_max=45, P-core highest=57, E-core highest=36) + adaptive AC/battery/LPM EPP
    const uint64_t pkg_turbo = req(4, 45, 45, 0x80);
    const uint64_t pkg_lpm   = req(4, 25, 20, 0xC0); // Low Power Mode: max=25 (2.5GHz), EPP=192
    const uint64_t pkg_therm = req(4, 20, 20, 0x80); // Thermal cap: max=20 (2.0GHz), EPP=128
    const uint64_t req_pkg   = FLMH_HWP_PKG_CONTROL | req(4, 45, 45, 0x80);
    {
        FlmhHwpState cpu {};
        cpu.enabled = 1;
        const auto base = cpu.resolve(req_pkg);
        const auto local = flmh_hwp_rescale_scaled(base, pkg_turbo, 57, 45, 1, -1, -1);
        cpu.lastWritten = local;
        eq("pre-sleep max", (local >> 8) & 255, 57);
        cpu.wake();
        eq("wake rechecks PM_ENABLE", cpu.enabled, 0);
        // XCPM changed only 0x772 from max 45 to 20. 0x774 still contains our 57.
        const auto capped = flmh_hwp_rescale_scaled(cpu.resolve(local), pkg_therm, 57, 45, 1, -1, -1);
        eq("wake retains package cap", (capped >> 8) & 255, 25);
        cpu.lastWritten = capped;
        cpu.wake();
        const auto fresh = req(4, 30, 10, 128);
        eq("wake accepts replaced 0x774", cpu.resolve(fresh), fresh);
        eq("wake drops obsolete override", cpu.lastWritten, 0);
    }
    // 1. AC normal turbo: P-core scales 45->57 and applies AC EPP 48
    eq("scaled ac turbo pcore",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 57, 45, 1, 48, -1),
       (req_pkg & ~0xFFFFFF00ULL) | (57ULL << 8) | (57ULL << 16) | (48ULL << 24) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES | FLMH_HWP_VALID_EPP);
    // 2. Battery normal turbo (epp_bat=-1): P-core still scales 45->57, keeps XCPM battery EPP (no VALID_EPP override)
    eq("scaled bat turbo pcore keeps xcpm epp",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 57, 45, 0, 48, -1),
       (req_pkg & ~0xFFFF00ULL) | (57ULL << 8) | (57ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    // 3. Battery with explicit epp_bat=160: applies 160 on normal EPP=128
    eq("scaled bat explicit epp 160",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 57, 45, 0, 48, 160),
       (req_pkg & ~0xFFFFFF00ULL) | (57ULL << 8) | (57ULL << 16) | (160ULL << 24) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES | FLMH_HWP_VALID_EPP);
    // 4. Low Power Mode on AC: max=25 scales proportionally to 32 (NOT slammed to 57!), des=20->25, and EPP=192 is NOT lowered to 48!
    eq("scaled lpm preserves cap and high epp",
       flmh_hwp_rescale_scaled(req_pkg, pkg_lpm, 57, 45, 1, 48, -1),
       (req_pkg & ~0xFFFF00ULL) | (32ULL << 8) | (25ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    // 5. Thermal cap on AC (max=20 < turbo_max=45, EPP=128): max scales to 25, EPP=128 is NOT lowered to 48!
    eq("scaled thermal cap preserves cap and epp",
       flmh_hwp_rescale_scaled(req_pkg, pkg_therm, 57, 45, 1, 48, -1),
       (req_pkg & ~0xFFFF00ULL) | (25ULL << 8) | (25ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    // 6. E-core (highest=36 <= turbo_max=45): never forced to aggressive AC EPP=48 (preserves Package Control & 0 WRMSR);
    //    battery epp_bat==xcpm_epp (128==128) is also a no-op; battery saver epp_bat=160 > xcpm_epp=128 applies.
    eq("scaled ecore ac normal untouched",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 36, 45, 1, 48, -1),
       req_pkg);
    const uint64_t req_ecore_idle = FLMH_HWP_PKG_CONTROL | FLMH_HWP_VALID_DES | FLMH_HWP_VALID_EPP | req(4, 45, 6, 0x80);
    eq("scaled ecore ac idle des=6 untouched",
       flmh_hwp_rescale_scaled(req_ecore_idle, pkg_turbo, 36, 45, 1, 48, 128),
       req_ecore_idle);
    eq("scaled ecore bat keeps xcpm",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 36, 45, 0, 48, -1),
       req_pkg);
    eq("scaled ecore bat matching epp 128 no redundant VALID_EPP",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 36, 45, 0, 48, 128),
       req_pkg);
    eq("scaled ecore bat higher epp 160 applies",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 36, 45, 0, 48, 160),
       (req_pkg & ~0xFF000000ULL) | (160ULL << 24) | FLMH_HWP_VALID_EPP);
    // 6b. P-core idle/light/autonomous des (< turbo_max): frequency scales proportionally, EPP stays at XCPM's 128!
    const uint64_t pkg_light = req(4, 45, 25, 0x80);
    const uint64_t pkg_auto  = req(4, 45, 0, 0x80);
    eq("scaled pcore ac light des=25 keeps xcpm epp",
       flmh_hwp_rescale_scaled(req_pkg, pkg_light, 57, 45, 1, 48, 128),
       (req_pkg & ~0xFFFF00ULL) | (57ULL << 8) | (32ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    eq("scaled pcore ac idle des=6 keeps xcpm epp",
       flmh_hwp_rescale_scaled(req_ecore_idle, pkg_light, 57, 45, 1, 48, 128),
       (req_ecore_idle & ~0xFFFF00ULL) | (57ULL << 8) | (8ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    eq("scaled pcore ac autonomous des=0 keeps xcpm epp and no VALID_DES",
       flmh_hwp_rescale_scaled(req_pkg, pkg_auto, 57, 45, 1, 48, 128),
       (req_pkg & ~0xFF00ULL) | (57ULL << 8) | FLMH_HWP_VALID_MAX);
    eq("scaled pcore bat matching epp 128 no redundant VALID_EPP",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 57, 45, 0, 48, 128),
       (req_pkg & ~0xFFFF00ULL) | (57ULL << 8) | (57ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    eq("unknown source preserves package EPP and valid bits",
       flmh_hwp_rescale_scaled(req_pkg, pkg_turbo, 36, 45, -1, 48, 160), req_pkg);
    eq("unknown source preserves direct EPP",
       flmh_hwp_rescale_scaled(pkg_turbo, 0, 36, 45, -1, 48, 160), pkg_turbo);
    eq("no turbo ratio preserves capped request",
       flmh_hwp_rescale_scaled(pkg_lpm, 0, 57, 0, 1, 48, -1), pkg_lpm);
    eq("no turbo ratio preserves thermal cap and inherited EPP",
       flmh_hwp_rescale_scaled(req_pkg, pkg_therm, 57, 0, 1, 48, -1), req_pkg);
    eq("no turbo ratio disables EPP alone", flmh_hwp_effective_epp(128, 1, 48, -1, 20, 20, 0, 1) == -1, 1);
    eq("effective epp rejects ecore aggressive", flmh_hwp_effective_epp(128, 1, 48, 128, 45, 45, 45, 0) == -1, 1);
    eq("effective epp rejects pcore sub-turbo des", flmh_hwp_effective_epp(128, 1, 48, 128, 45, 31, 45, 1) == -1, 1);
    eq("effective epp allows pcore full turbo", flmh_hwp_effective_epp(128, 1, 48, 128, 45, 45, 45, 1), 48);
    eq("effective epp skips equal target", flmh_hwp_effective_epp(128, 0, 48, 128, 45, 45, 45, 1) == -1, 1);
    eq("effective epp allows battery saver on ecore", flmh_hwp_effective_epp(128, 0, 48, 160, 45, 6, 45, 0), 160);
    // 7. Shadow base resolution: XCPM skipping wrmsr 0x774 must track subsequent MSR_HWP_REQUEST_PKG drops
    //    instead of pinning P-cores at stale des=57 / epp=48, and must not emit redundant WRMSRs when unchanged.
    {
        uint64_t last_xcpm = 0, last_written = 0;
        // Step 1: XCPM writes req_pkg (pkg_ctl=1, valid=0) while pkg=pkg_turbo (des=45)
        uint64_t v0 = req_pkg;
        uint64_t base = flmh_hwp_resolve_base(v0, &last_xcpm, &last_written);
        uint64_t nv = flmh_hwp_rescale_scaled(base, pkg_turbo, 57, 45, 1, 48, 128);
        eq("shadow step1 writes turbo+epp", nv != v0, 1);
        eq("shadow step1 epp=48", (nv >> 24) & 0xffu, 48);
        last_written = (nv != base) ? nv : 0;
        // Step 2: XCPM skips wrmsr (v0 == last_written), pkg unchanged -> nv == v0 -> 0 extra WRMSR!
        v0 = nv;
        base = flmh_hwp_resolve_base(v0, &last_xcpm, &last_written);
        uint64_t nv2 = flmh_hwp_rescale_scaled(base, pkg_turbo, 57, 45, 1, 48, 128);
        eq("shadow step2 unchanged skips wrmsr", nv2, v0);
        // Step 3: XCPM lowers pkg.des to 25 and skips wrmsr -> P-core immediately drops to des=32 and VALID_EPP=0!
        base = flmh_hwp_resolve_base(v0, &last_xcpm, &last_written);
        uint64_t nv3 = flmh_hwp_rescale_scaled(base, pkg_light, 57, 45, 1, 48, 128);
        eq("shadow step3 tracks pkg.des drop", (nv3 >> 16) & 0xffu, 32);
        eq("shadow step3 drops VALID_EPP", (nv3 & FLMH_HWP_VALID_EPP) != 0, 0);
        last_written = (nv3 != base) ? nv3 : 0;
        // Step 4: XCPM enters thermal cap (pkg_therm: max=20, des=20) and skips wrmsr -> obeys cap!
        v0 = nv3;
        base = flmh_hwp_resolve_base(v0, &last_xcpm, &last_written);
        uint64_t nv4 = flmh_hwp_rescale_scaled(base, pkg_therm, 57, 45, 1, 48, 128);
        eq("shadow step4 tracks pkg thermal cap max", (nv4 >> 8) & 0xffu, 25);
        eq("shadow step4 tracks pkg thermal cap des", (nv4 >> 16) & 0xffu, 25);
        last_written = (nv4 != base) ? nv4 : 0;
        // Step 5: Disabling rescale (on=0, epp=-1) restores exact original req_pkg and clears last_written
        v0 = nv4;
        base = flmh_hwp_resolve_base(v0, &last_xcpm, &last_written);
        eq("shadow step5 restore base", base, req_pkg);
        last_written = 0;
        // Step 6: Fresh XCPM write (idle des=6) updates last_xcpm
        base = flmh_hwp_resolve_base(req_ecore_idle, &last_xcpm, &last_written);
        eq("shadow step6 fresh xcpm write", base, req_ecore_idle);
        eq("shadow step6 updated last_xcpm", last_xcpm, req_ecore_idle);
    }
    // 8. Package control with VALID_MIN=0: stale req.min (45 or 255) must NOT override pkg.min=4 or breach cap!
    const uint64_t req_pkg_stale_min45  = FLMH_HWP_PKG_CONTROL | req(45, 45, 45, 0x80);
    const uint64_t req_pkg_stale_min255 = FLMH_HWP_PKG_CONTROL | req(255, 45, 45, 0x80);
    eq("scaled pkg ignores invalid req.min=45",
       flmh_hwp_rescale_scaled(req_pkg_stale_min45, pkg_therm, 57, 45, 1, 48, -1),
       (req_pkg_stale_min45 & ~0xFFFF00ULL) | (25ULL << 8) | (25ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    eq("scaled pkg ignores invalid req.min=255",
       flmh_hwp_rescale_scaled(req_pkg_stale_min255, pkg_therm, 57, 45, 1, 48, -1),
       (req_pkg_stale_min255 & ~0xFFFF00ULL) | (25ULL << 8) | (25ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    // 9. Valid min > highest: leave frequency fields untouched (no contradictory min > max or exceeding highest)
    const uint64_t req_pkg_high_min = FLMH_HWP_PKG_CONTROL | FLMH_HWP_VALID_MIN | req(60, 45, 45, 0x80);
    eq("scaled valid min > highest skips freq",
       flmh_hwp_rescale_scaled(req_pkg_high_min, pkg_therm, 57, 45, 1, 48, -1),
       req_pkg_high_min);
    // 10. Valid min <= highest clamps scaled max/des up to valid min without exceeding highest
    const uint64_t req_pkg_valid_min30 = FLMH_HWP_PKG_CONTROL | FLMH_HWP_VALID_MIN | req(30, 45, 45, 0x80);
    eq("scaled valid min=30 clamps smax and sdes",
       flmh_hwp_rescale_scaled(req_pkg_valid_min30, pkg_therm, 57, 45, 1, 48, -1),
       (req_pkg_valid_min30 & ~0xFFFF00ULL) | (30ULL << 8) | (30ULL << 16) | FLMH_HWP_VALID_MAX | FLMH_HWP_VALID_DES);
    // 11. Avoid redundant VALID_MAX / VALID_DES WRMSR when scaled value equals unscaled value (e.g. max=1, des=1)
    const uint64_t pkg_min1 = req(1, 1, 1, 0x80);
    eq("scaled unchanged max=1 des=1 keeps pkg control untouched",
       flmh_hwp_rescale_scaled(req_pkg, pkg_min1, 57, 45, 1, 48, 128),
       req_pkg);
    // 12. MSR_PKG_CST_CONFIG_CONTROL (0xE2) read-only decoders
    const uint64_t e2_pc10_locked = (1ULL << 28) | (1ULL << 26) | (1ULL << 15) | 8ULL;
    eq("e2 limit PC10", flmh_cst_cfg_limit(e2_pc10_locked), 8);
    eq("e2 locked", flmh_cst_cfg_locked(e2_pc10_locked), 1);
    eq("e2 c3 demote off", flmh_cst_cfg_c3_demote(e2_pc10_locked), 0);
    eq("e2 c1 demote on", flmh_cst_cfg_c1_demote(e2_pc10_locked), 1);
    eq("e2 c3 undemote off", flmh_cst_cfg_c3_undemote(e2_pc10_locked), 0);
    eq("e2 c1 undemote on", flmh_cst_cfg_c1_undemote(e2_pc10_locked), 1);
    const uint64_t e2_c3_demote = (1ULL << 27) | (1ULL << 25) | 6ULL;
    eq("e2 limit PC8 unlocked", flmh_cst_cfg_limit(e2_c3_demote), 6);
    eq("e2 unlocked", flmh_cst_cfg_locked(e2_c3_demote), 0);
    eq("e2 c3 demote on", flmh_cst_cfg_c3_demote(e2_c3_demote), 1);
    eq("e2 c3 undemote on", flmh_cst_cfg_c3_undemote(e2_c3_demote), 1);

    // SMC sensor arithmetic boundaries, kept in the same host-only executable.
    int valid = 0;
    flmh_smc_cpu_temp(0x80000000u, 0, &valid, NULL);
    eq("cpu missing target", valid, 0);
    flmh_smc_gt_temp(0x80000000u, 0, &valid);
    eq("gt missing target", valid, 0);
    eq("cpu package valid", flmh_smc_cpu_temp(0x80200000u, 100u << 16, &valid, NULL), 68);
    eq("cpu package flag", valid, 1);
    {
        using namespace telemetry;
        Cache cache {};
        constexpr uint64_t ms = 1000000, t = 500 * ms;
        for (unsigned i = 0; i < Count; ++i) {
            Domain d = Domain(i);
            eq("never polled", cache.read(d, t).state, Unpolled);
            cache.publish(d, t, 250000, Valid);
            eq("packed payload", cache.read(d, t).value, 250000);
            eq("expiry", cache.read(d, t + 10000 * ms).state, Valid);
            eq("expired", cache.read(d, t + 10001 * ms).state, Stale);
            cache.publish(d, t + ms, 0, Failed);
            eq("failed immediately", cache.read(d, t + ms).state, Failed);
            eq("last good age", cache.read(d, t + ms).ageMs, 1);
        }
        cache.reset();
        eq("SMBus only", batterySmBusOnly(0x810000), true);
        eq("upstream owns key", batterySmBusOnly(0x10000), false);
        eq("CBIS failed", batterySmBusOnly(0), false);
        eq("unknown contract", batterySmBusOnly(0x100810000ULL), false);
        publishBattery(cache, t, 2330);
        eq("below battery range", cache.read(BatteryTemp, t).state, Failed);
        publishBattery(cache, t, 2331);
        eq("battery min", cache.read(BatteryTemp, t).value, 2331);
        publishBattery(cache, t + ms, 0);
        eq("CBSS unavailable", cache.read(BatteryTemp, t + ms).state, Failed);
        eq("battery last good age", cache.read(BatteryTemp, t + ms).ageMs, 1);
        publishBattery(cache, t + 2 * ms, 3089);
        eq("battery recovery", cache.read(BatteryTemp, t + 2 * ms).valid(), true);
        eq("battery 35.75 C", flmh_smc_battery_sp78(cache.read(BatteryTemp, t + 2 * ms).value), 0x23c0);
        eq("battery stale", cache.read(BatteryTemp, t + 10003 * ms).state, Stale);
        publishBattery(cache, t + 10004 * ms, 3731);
        eq("battery max", cache.read(BatteryTemp, t + 10004 * ms).value, 3731);
        publishBattery(cache, t + 10005 * ms, 3732);
        eq("above battery range", cache.read(BatteryTemp, t + 10005 * ms).state, Failed);
        publishBattery(cache, t + 10006 * ms, 0x100000c11ULL);
        eq("reject wide AML", cache.read(BatteryTemp, t + 10006 * ms).state, Failed);
        eq("battery below freezing", flmh_smc_battery_sp78(2731), 0x800d);
        eq("battery above freezing", flmh_smc_battery_sp78(2732), 13);
        cache.publish(Fan0, t, 0, Failed);
        cache.publish(Fan1, t, 1800, Valid);
        eq("delayed init", cache.read(Fan0, t).ageMs, UINT64_MAX);
        eq("independent fan", cache.read(Fan1, t).value, 1800);
        cache.publish(Fan0, t + ms, 0, Valid);
        cache.publish(Fan1, t + ms, 0, Failed);
        eq("stopped is valid", cache.read(Fan0, t + ms).valid(), true);
        eq("WMI failed", cache.read(Fan1, t + ms).valid(), false);
        cache.publish(Fan1, t + 2 * ms, 1234, Valid);
        eq("WMI recovery", cache.read(Fan1, t + 2 * ms).value, 1234);
        EnergyBaseline b {};
        b.update(cache, PkgPower, t, true, 100, 10);
        eq("first", cache.read(PkgPower, t).state, Pending);
        b.update(cache, PkgPower, t + 49 * ms, true, 101, 10);
        eq("still pending", cache.read(PkgPower, t + 49 * ms).state, Pending);
        b.update(cache, PkgPower, t + 50 * ms, true, 1124, 10);
        eq("second", cache.read(PkgPower, t + 50 * ms).value, 20000);
        b.update(cache, PkgPower, t + 99 * ms, true, 1130, 10);
        eq("reuse age", cache.read(PkgPower, t + 99 * ms).ageMs, 49);
        eq("reuse baseline", b.counter, 1124);
        b.update(cache, PkgPower, t + 100 * ms, true, 1124, 10);
        eq("true zero", cache.read(PkgPower, t + 100 * ms).value, 0);
        eq("zero valid", cache.read(PkgPower, t + 100 * ms).valid(), true);
        b.update(cache, PkgPower, t + 101 * ms, false, 0, 10);
        eq("MSR failure", cache.read(PkgPower, t + 101 * ms).state, Failed);
        b.update(cache, PkgPower, t + 200 * ms, true, 10, 10);
        eq("rebaseline", cache.read(PkgPower, t + 200 * ms).state, Pending);
        Refresh r {};
        Followup f {};
        eq("sleeping/armed", r.request(t, false, true), false);
        eq("fresh", r.request(t, true, false), false);
        eq("kick", r.request(t, true, true), true);
        eq("rate limit", r.request(t + 999 * ms, true, true), false);
        eq("retry", r.request(t + 1000 * ms, true, true), true);
        const auto baseline = t + 200 * ms;
        f.finish(baseline, true, false);
        for (unsigned delay : {10U, 49U, 99U}) {
            eq("early keyboard kick skips sensors", f.due(baseline + delay * ms), false);
            eq("unchanged RAPL deadline", f.deadlineNs, baseline + 100 * ms);
            eq("retry retained", f.queued, true);
        }
        const auto deadline = f.deadlineNs;
        eq("RAPL deadline reached", f.due(deadline), true);
        b.update(cache, PkgPower, deadline, true, 1034, 10);
        eq("RAPL followup completes", cache.read(PkgPower, deadline).value, 10000);
        f.finish(deadline, cache.read(PkgPower, deadline).state == Pending, false);
        eq("idle after followup", f.deadlineNs, 0);
        f.finish(deadline, false, true);
        eq("steady active cadence stays 1000ms", f.deadlineNs, deadline + 1000 * ms);
        eq("one baseline retry", f.schedule(true), true);
        eq("bounded", f.schedule(true), false);
        // Fan refresh cadence tolerates 1s timer jitter without exceeding 2000ms MAX_AGE_MS
        eq("fan refresh first poll", fanRefreshDue(0, t), true);
        eq("fan refresh skips 1.0s", fanRefreshDue(t, t + 1000 * ms), false);
        eq("fan refresh skips 1.499s", fanRefreshDue(t, t + 1499 * ms), false);
        eq("fan refresh due at 1.5s", fanRefreshDue(t, t + 1500 * ms), true);
        eq("fan refresh due on jittered 1.95s tick", fanRefreshDue(t, t + 1950 * ms), true);
        // sysctlNeedsRefresh / sysctlHasPending matrix: refreshes Stale/Unpolled/Pending/old, never hides Failed
        cache.reset();
        eq("sysctl needs refresh when unpolled", sysctlNeedsRefresh(cache, t), true);
        eq("sysctl no pending when unpolled", sysctlHasPending(cache, t), false);
        for (unsigned i = 0; i < Count; ++i) cache.publish(Domain(i), t, 100, Valid);
        eq("sysctl fresh at 0ms", sysctlNeedsRefresh(cache, t), false);
        eq("sysctl fresh at 2000ms", sysctlNeedsRefresh(cache, t + 2000 * ms), false);
        eq("sysctl needs refresh at 2001ms", sysctlNeedsRefresh(cache, t + 2001 * ms), true);
        eq("sysctl needs refresh when stale", sysctlNeedsRefresh(cache, t + 15000 * ms), true);
        cache.publish(PkgPower, t + 10 * ms, 0, Pending);
        eq("sysctl needs refresh on pending", sysctlNeedsRefresh(cache, t + 10 * ms), true);
        eq("sysctl detects pending", sysctlHasPending(cache, t + 10 * ms), true);
        cache.publish(PkgPower, t + 20 * ms, 0, Failed);
        eq("sysctl does not mask fresh Failed", sysctlNeedsRefresh(cache, t + 20 * ms), false);
        eq("sysctl no pending on Failed", sysctlHasPending(cache, t + 20 * ms), false);
        cache.reset(); b = {}; r.reset(); f = {};
        for (unsigned i = 0; i < Count; ++i)
            eq("sleep invalidates all", cache.read(Domain(i), t).state, Unpolled);
        eq("wake kick", r.request(t, true, true), true);
        b.update(cache, PkgPower, t + 300 * ms, true, 100, 10);
        eq("wake pending", cache.read(PkgPower, t + 300 * ms).state, Pending);
        b.update(cache, PkgPower, t + 400 * ms, true, 101, 10);
        eq("wake recovered", cache.read(PkgPower, t + 400 * ms).valid(), true);

        // WakeGrace: bounded bridge for Stale slow/delta domains after >10s idle without hiding errors or sleep.
        WakeGrace wg {};
        cache.reset();
        cache.publish(Fan0, t, 2400, Valid);
        const uint64_t tStale = t + 15000 * ms;
        const Sample sStale = cache.read(Fan0, tStale);
        eq("fan0 stale after 15s", sStale.state, Stale);
        eq("fan0 stale keeps last good rpm", sStale.value, 2400);
        eq("grace denied before wake", wg.allowStale(sStale, tStale, true), false);
        wg.noteWakeIfUnset(tStale);
        eq("grace allows stale on wake", wg.allowStale(sStale, tStale, true), true);
        eq("grace allows stale at 2000ms", wg.allowStale(sStale, tStale + 2000 * ms, true), true);
        // Subsequent noteWakeIfUnset must NOT extend deadline if worker is wedged!
        wg.noteWakeIfUnset(tStale + 1500 * ms);
        eq("grace expires at 2001ms", wg.allowStale(sStale, tStale + 2001 * ms, true), false);
        eq("grace denied while sleeping", wg.allowStale(sStale, tStale, false), false);
        // Never hides Failed, Unpolled, or Pending
        cache.publish(Fan1, tStale, 0, Failed);
        eq("grace never hides Failed", wg.allowStale(cache.read(Fan1, tStale), tStale, true), false);
        eq("grace never hides Unpolled", wg.allowStale(cache.read(BatteryTemp, tStale), tStale, true), false);
        cache.publish(PkgPower, tStale, 0, Pending);
        eq("grace never hides Pending", wg.allowStale(cache.read(PkgPower, tStale), tStale, true), false);
        wg.reset();
        eq("grace denied after reset", wg.allowStale(sStale, tStale, true), false);
        // Concurrent readers racing on Idle -> Armed wake all observe grace window
        std::atomic<unsigned> graced{0};
        auto reader = [&] {
            wg.noteWakeIfUnset(tStale);
            if (wg.allowStale(sStale, tStale + 10 * ms, true)) ++graced;
        };
        std::thread g1(reader), g2(reader), g3(reader), g4(reader);
        g1.join(); g2.join(); g3.join(); g4.join();
        eq("all concurrent wake readers bridged", graced.load(), 4);
    }
    eq("rapl invalid interval", flmh_smc_rapl_interval_valid(10, 15000000001ULL), 0);
    eq("rapl valid zero delta interval", flmh_smc_rapl_interval_valid(10, 50000000ULL), 1);
    eq("gt invalid", flmh_smc_gt_temp(0, 100, &valid), 0); eq("gt invalid flag", valid, 0);
    flmh_smc_gt_temp(0xffffffffu, 100, &valid); eq("GT inaccessible MMIO", valid, 0);
    eq("gt decode", flmh_smc_gt_temp(0x80A00000u, 100, &valid), 68); eq("gt valid flag", valid, 1);
    eq("gt clamp", flmh_smc_gt_temp(0x80FF0000u, 100, &valid), 0);
    eq("rapl wrap", flmh_smc_rapl_delta(0, 0xffffffffu), 1);
    eq("rapl power", flmh_smc_rapl_mw(1000, 10, 1000000000ULL), 977);
    eq("rapl bad shift", flmh_smc_rapl_mw(1, 0, 1000000000ULL), 0);
    eq("rapl short", flmh_smc_rapl_mw(1, 10, 49999999ULL), 0);
    eq("rapl long", flmh_smc_rapl_mw(1, 10, 15000000001ULL), 0);
    eq("rapl cap", flmh_smc_rapl_mw(0xffffffffu, 1, 50000000ULL), 250000);
    eq("sp78 clamp", flmh_smc_sp78(200), 32512); eq("sp96", flmh_smc_sp96(1000), 64);
    eq("sp87 zero", flmh_smc_sp87(0), 0);
    eq("sp87 no negative zero", flmh_smc_sp87(-3), 0);
    eq("sp87 first step", flmh_smc_sp87(4), 1);
    eq("sp87 negative", flmh_smc_sp87(-1250), 0x80a0);
    eq("sp87 wire", flmh_smc_be16(flmh_smc_sp87(1250)), 0xa000);
    eq("sp87 RAPL max", flmh_smc_sp87(250000), 32000);
    eq("sp87 last step", flmh_smc_sp87(255992), 0x7fff);
    eq("sp87 overflow", flmh_smc_sp87(256000), 0x7fff);
    eq("sp87 INT32_MAX", flmh_smc_sp87(INT32_MAX), 0x7fff);
    eq("sp87 INT32_MIN", flmh_smc_sp87(INT32_MIN), 0xffff);
    eq("flt zero", flmh_smc_flt_mw(0), 0);
    eq("flt 1mW", flmh_smc_flt_mw(1), 0x3a83126f);
    eq("flt max", flmh_smc_flt_mw(250000), 0x437a0000);
    eq("flt saturated", flmh_smc_flt_mw(UINT32_MAX), 0x437a0000);
    const uint8_t fan[] = {0x00, 0xc0, 0x99, 0x45}, watts[] = {0xd1, 0x22, 0x90, 0x41};
    uint32_t rpm = flmh_smc_flt_u32(4920), ia = flmh_smc_flt_mw(18017);
    eq("F0Ac wire", memcmp(&rpm, fan, 4), 0);
    eq("PCAM wire", memcmp(&ia, watts, 4), 0);
    for (uint32_t mw = 0; mw <= 250000; ++mw) {
        const float reference = float(mw) / 1000.0f;
        uint32_t bits;
        memcpy(&bits, &reference, sizeof(bits));
        if (bits != flmh_smc_flt_mw(mw)) {
            eq("binary32 RAPL sweep", flmh_smc_flt_mw(mw), bits);
            break;
        }
    }
    eq("flt 1W", flmh_smc_flt_mw(1000), 0x3f800000u);
    if (fails) return 1;
    printf("PASS: hwp_math and smc_math boundaries, SMC telemetry, LKSB/WMAA, HID descriptor/reports/concurrency/PM\n");
    return 0;
}

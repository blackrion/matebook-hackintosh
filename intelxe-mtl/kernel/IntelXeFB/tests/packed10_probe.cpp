// SPDX-License-Identifier: MIT
// clang++ -std=c++17 packed10_probe.cpp -framework CoreGraphics -o /tmp/packed10_probe
// Default: validate active 10-bit output, or stage and cancel from 8-bit.
// --trial changes the live desktop for this process
// only. Use with an operator present. Never persist a mode or change timings.
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <string>

// Tahoe x86_64. CGDisplayModeCopyPixelEncoding returns IO32BitDirectPixels
// even for the 10-bit member of a pair. Check CGS's version, size and encoding.
struct Mode {
    uint32_t index, flags, w, h, depth, pitch, bpp, bpc, samples, hz, xdpi, ydpi;
    char encoding[132];
    uint32_t version, size, rate16, ioFlags, ioID, pixelsW, pixelsH;
    float scale;
};
static_assert(sizeof(Mode) == 212);

static bool valid(const Mode &m, unsigned index) {
    return m.version == 1 && m.size == sizeof m && m.index == index &&
        m.w && m.h && m.pixelsW && m.pixelsH && m.scale > 0 && m.rate16 &&
        m.bpp == 32 && m.samples == 3 && m.pitch >= 4ull * m.pixelsW &&
        (m.ioFlags & (kDisplayModeValidFlag | kDisplayModeSafeFlag)) ==
            (kDisplayModeValidFlag | kDisplayModeSafeFlag);
}

static bool pairOf(const Mode &a, const Mode &b) {
    return a.bpc == 8 && a.depth == 4 && !memcmp(a.encoding, IO32BitDirectPixels, sizeof(IO32BitDirectPixels)) &&
        b.bpc == 10 && b.depth == 8 && !memcmp(b.encoding, kIO30BitDirectPixels, sizeof(kIO30BitDirectPixels)) &&
        a.ioID == b.ioID && a.ioFlags == b.ioFlags && a.w == b.w && a.h == b.h &&
        a.pixelsW == b.pixelsW && a.pixelsH == b.pixelsH && a.scale == b.scale &&
        a.hz == b.hz && a.rate16 == b.rate16 && a.pitch == b.pitch;
}

static std::string stats(const char *name) {
    char buf[4096] = {};
    size_t len = sizeof buf;
    if (sysctlbyname(name, buf, &len, nullptr, 0) || !len || len >= sizeof buf) return {};
    return std::string(" ") + buf + " ";
}

static bool ready(CGDirectDisplayID d, bool ten) {
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(0, nullptr, &count) || count != 1 || d != CGMainDisplayID() ||
        !CGDisplayIsBuiltin(d) || CGDisplayIsInMirrorSet(d)) return false;
    // ten is published only after the UMA/Pipe A boot opt-in and resource checks.
    const auto panel = stats("debug.intelxefb_panel_snapshot");
    const auto tile = stats("debug.intelxefb_tile4_stats");
    for (auto key : {" internal=1 ", " pipe=0 ", " live=1 ", " ten=1 ", " suspended=0 ", " pending=0 ",
                     ten ? " plane10=1 " : " plane10=0 "})
        if (panel.find(key) == std::string::npos) return false;
    for (auto key : {" dpt_enabled=1 ", " underruns=0 ", " plane_faults=0 ", " ats_faults=0 ", " fault_fallback=0 "})
        if (tile.find(key) == std::string::npos) return false;
    return true;
}

static bool deepFramebuffer() {
    auto report = popen("LC_ALL=C /usr/sbin/system_profiler SPDisplaysDataType", "r");
    if (!report) return false;
    char line[1024];
    bool deep = false;
    while (fgets(line, sizeof line, report)) {
        if (strstr(line, "Framebuffer Depth: 30-Bit")) deep = true;
    }
    return pclose(report) == 0 && deep;
}

static int selfTest() {
    Mode a{2, 0x400007, 1536, 1024, 4, 12288, 32, 8, 3, 120, 260, 260,
           IO32BitDirectPixels, 1, sizeof(Mode), 120 << 16, 0x400007, 2, 3072, 2048, 2};
    Mode b = a;
    b.index = 3; b.flags = 0x60400004; b.bpc = 10; b.depth = 8;
    memcpy(b.encoding, kIO30BitDirectPixels, sizeof(kIO30BitDirectPixels));
    if (!valid(a, 2) || !valid(b, 3) || !pairOf(a, b) || pairOf(a, a) || pairOf(b, a)) return 1;
    // Driver and programmable modes may have identical canvases. Neither the
    // index order nor the rounded Hz is a sufficient match.
    for (auto field : {&Mode::ioID, &Mode::ioFlags, &Mode::w, &Mode::h, &Mode::pixelsW,
                       &Mode::pixelsH, &Mode::pitch, &Mode::rate16, &Mode::bpc, &Mode::depth}) {
        Mode wrong = b;
        ++(wrong.*field);
        if (pairOf(a, wrong)) return 1;
    }
    Mode wrong = b; wrong.scale = 1;
    if (pairOf(a, wrong)) return 1;
    wrong = b; wrong.encoding[0] = 'R';
    if (pairOf(a, wrong)) return 1;
    wrong = b; wrong.ioFlags &= ~kDisplayModeSafeFlag;
    if (valid(wrong, 3) || valid(b, 2)) return 1;
    wrong = b; wrong.size--;
    if (valid(wrong, 3)) return 1;
    puts("packed10 pair checks passed");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test")) return selfTest();
    const bool trial = argc == 2 && !strcmp(argv[1], "--trial");
    if (!trial && argc != 1) return 2;
    auto sl = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LOCAL | RTLD_LAZY);
    if (!sl) return 2;
    using Query = CGError (*)(CGDirectDisplayID, uint32_t *);
    using Describe = CGError (*)(CGDirectDisplayID, uint32_t, Mode *, size_t);
    using Stage = CGError (*)(CGDisplayConfigRef, CGDirectDisplayID, uint32_t);
    auto current = reinterpret_cast<Query>(dlsym(sl, "CGSGetCurrentDisplayMode"));
    auto number = reinterpret_cast<Query>(dlsym(sl, "CGSGetNumberOfDisplayModes"));
    auto describe = reinterpret_cast<Describe>(dlsym(sl, "CGSGetDisplayModeDescriptionOfLength"));
    auto stage = reinterpret_cast<Stage>(dlsym(sl, "CGSConfigureDisplayMode"));
    if (!current || !number || !describe || !stage) return 2;
    const auto d = CGMainDisplayID();
    uint32_t n = 0, index = 0;
    Mode from{}, to{};
    if (number(d, &n) || n > 4096 || current(d, &index) || index >= n ||
        describe(d, index, &from, sizeof from) || !valid(from, index)) {
        fprintf(stderr, "unverified CGS mode %u/%u, version %u size %u flags 0x%x\n",
                index, n, from.version, from.size, from.ioFlags);
        return 2;
    }
    if (!trial && ready(d, true)) {
        const auto panel = stats("debug.intelxefb_panel_snapshot");
        const auto color = stats("debug.nmxaccel_color_stats");
        uint32_t now = 0;
        const bool ok = from.bpc == 10 && from.depth == 8 &&
            !memcmp(from.encoding, kIO30BitDirectPixels, sizeof(kIO30BitDirectPixels)) &&
            panel.find(" bpc10_active=1 ") != std::string::npos && panel.find(" bpc=10 ") != std::string::npos &&
            panel.find(" dither=0 ") != std::string::npos &&
            color.find(" received=0x6c313072 ") != std::string::npos &&
            color.find(" rejected=0x00000000 ") != std::string::npos &&
            deepFramebuffer() && !current(d, &now) && now == index && ready(d, true);
        printf("%s active packed scanout: CGS %u %ux%u %.3f Hz bpc=%u depth=%u (no mode change)\n",
               ok ? "verified" : "inconsistent", index, from.pixelsW, from.pixelsH, from.rate16 / 65536., from.bpc, from.depth);
        return !ok;
    }
    if (!ready(d, false)) { fprintf(stderr, "8-bit trial prerequisites not met\n"); return 2; }
    unsigned matches = 0;
    for (unsigned i = 0; i < n; ++i) {
        Mode m{};
        if (describe(d, i, &m, sizeof m)) return 2;
        if (valid(m, i) && pairOf(from, m)) { to = m; ++matches; }
    }
    if (matches != 1) { fprintf(stderr, "expected one packed twin, found %u\n", matches); return 2; }
    printf("CGS %u -> %u, IO 0x%x, %ux%u @%.3f scale %.1f, flags 0x%x -> 0x%x\n",
        index, to.index, to.ioID, to.pixelsW, to.pixelsH, to.rate16 / 65536., to.scale, from.flags, to.flags);
    CGDisplayConfigRef config = nullptr;
    if (CGBeginDisplayConfiguration(&config)) return 2;
    uint32_t now = 0;
    Mode check{}, live{};
    auto err = stage(config, d, to.index);
    if (err || !trial || current(d, &now) || now != index || !ready(d, false) ||
        describe(d, index, &live, sizeof live) || !valid(live, index) || !pairOf(live, to) ||
        describe(d, to.index, &check, sizeof check) || !valid(check, to.index) || !pairOf(from, check)) {
        const auto cancel = CGCancelDisplayConfiguration(config);
        printf("stage=%d cancel=%d (no commit)\n", err, cancel);
        return trial || err || cancel || current(d, &now) || now != index || !ready(d, false);
    }
    // App-only rollback on exit, including timeout. A successful commit alone
    // says nothing about which surface reached the plane.
    fflush(stdout);
    alarm(10);
    err = CGCompleteDisplayConfiguration(config, kCGConfigureForAppOnly);
    if (err) { fprintf(stderr, "commit=%d\n", err); return 1; }
    for (int i = 0; i < 20; ++i) {
        usleep(100000);
        const auto color = stats("debug.nmxaccel_color_stats");
        if (!current(d, &now) && now == to.index && ready(d, true) &&
            color.find(" received=0x6c313072 ") != std::string::npos &&
            color.find(" rejected=0x00000000 ") != std::string::npos) {
            printf("CGS %u, l10r, plane10=1. Checking system_profiler before exit.\n", now);
            fflush(stdout);
            return !deepFramebuffer() || current(d, &now) || now != to.index || !ready(d, true);
        }
    }
    fprintf(stderr, "no confirmed packed scanout, CGS %u,%s\n", now, stats("debug.nmxaccel_color_stats").c_str());
    return 1;
}

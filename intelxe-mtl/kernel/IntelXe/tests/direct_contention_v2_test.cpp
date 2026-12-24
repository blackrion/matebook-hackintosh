// SPDX-License-Identifier: MIT
// Host only. Run without arguments for vectors, or pass one or more lat_save
// directories (pid, series, concatenated intelxe.completion_trace_v2 snapshots).
// MTL has one RCS. A batch interval includes time preempted by other contexts.
// Its overlap with a submit delay does not identify continuous engine ownership.
#include "../xe_completion_v2.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace xev2;
using Key = std::pair<uint64_t, uint32_t>;
struct Job {
    Completion gpu{}, pub{}, exit{}, previous{};
    bool arm = false;
};
void check(bool ok, const char *msg) {
    if (!ok) throw std::runtime_error(msg);
}
bool render(const Completion &r) { return r.queue && r.cls == 0 && r.mask == 1; }
// GpuCompletion repurposes result for submit tick and vector for reference Hz.
bool valid(const Completion &g) {
    if (!render(g) || g.event != GpuCompletion || g.flags || !g.vector) return false;
    uint64_t elapsed = 0;
    uint32_t last = g.result;
    for (uint32_t tick : g.gpu) {
        elapsed += uint32_t(tick - last);
        last = tick;
    }
    return elapsed < (1ull << 31);
}
double us(const Completion &g, unsigned index) {
    return uint32_t(g.gpu[index] - g.result) * 1e6 / g.vector;
}
bool overlaps(const Completion &g, const Completion &peer) {
    if (!valid(g) || !valid(peer) || g.queue == peer.queue || g.vector != peer.vector) return false;
    // Signed differences on the same wrapping GPU clock. The capture must
    // be shorter than half a counter period (checked on the CPU timeline).
    return int32_t(peer.gpu[3] - g.result) > 0 && int32_t(g.gpu[0] - peer.gpu[0]) > 0;
}
struct Capture {
    std::map<Key, Job> jobs;
    std::vector<Key> exec;
    Completion last{};
    uint64_t firstNs = 0, lastNs = 0;
    void add(const Completion &r, uint32_t pid) {
        if (!render(r)) return;
        if (!firstNs || r.ns < firstNs) firstNs = r.ns;
        lastNs = std::max(lastNs, r.ns);
        Key key{r.queue, r.seq};
        auto &j = jobs[key];
        switch (r.event) {
        case Exec: if (r.pid == pid) exec.push_back(key); break;
        case Arm: j.arm = true; break;
        case RingWrite: case Mailbox: j.previous = last; last = j.pub = r; break;
        case GpuCompletion: j.gpu = r; break;
        case ExitNoop: j.exit = r; break;
        }
    }
    int priorExit(Key key) const {
        auto it = jobs.find({key.first, key.second - 1});
        return it == jobs.end() || !it->second.exit.queue ? -1 : int(it->second.exit.result);
    }
};
void replay(const std::string &dir) {
    std::ifstream trace(dir + "/intelxe.completion_trace_v2", std::ios::binary);
    std::ifstream series(dir + "/series", std::ios::binary);
    uint32_t pid = 0;
    double total[5000];
    check((std::ifstream(dir + "/pid") >> pid) && pid && series.read((char *)total, sizeof total), "bad lat_save input");
    Capture c;
    TraceHeaderV2 h{}, base{};
    uint64_t seen = 0;
    std::vector<Completion> ring(1024);
    while (trace.peek() != EOF) {
        check(bool(trace.read((char *)&h, sizeof h)) && h.magic == 0x32564558 && h.version == 2 &&
              h.headerBytes == sizeof h && h.recordBytes == sizeof(Completion) && h.capacity == ring.size() &&
              trace.read((char *)ring.data(), ring.size() * sizeof(Completion)), "bad V2 snapshot");
        if (!base.magic) { base = h; seen = h.lastSeq; continue; }
        check(h.deviceEpoch == base.deviceEpoch && h.dropped == base.dropped && h.lastSeq >= seen &&
              h.lastSeq - seen <= h.capacity, "reset or missing records");
        while (seen < h.lastSeq) {
            const auto &r = ring[seen % h.capacity];
            ++seen;
            check(r.serial == seen, "torn record");
            c.add(r, pid);
        }
    }
    check(c.exec.size() == 52 + 5000, "expected 52 warmups and 5000 measured execs");
    std::vector<double> delays;
    std::map<uint32_t, unsigned> previous, concurrent;
    unsigned slow = 0, idle = 0, contend = 0, mail = 0, arm = 0;
    for (unsigned i = 0; i < 5000; ++i) {
        const auto key = c.exec[52 + i];
        const Job &j = c.jobs.at(key);
        const Completion &g = j.gpu;
        if (!j.pub.queue || !valid(g) || !std::isfinite(total[i]) || us(g, 3) > total[i]) continue;
        check((c.lastNs - c.firstNs) * 1e-9 * g.vector < (1ull << 31), "capture exceeds tick horizon");
        delays.push_back(us(g, 0));
        if (delays.back() <= 1000) continue;
        ++slow;
        ++previous[j.previous.guc];
        idle += c.priorExit(key) == 0;
        contend += c.priorExit(key) == 1;
        arm += j.arm;
        mail += j.pub.event == Mailbox;
        std::map<uint32_t, bool> peers;
        for (const auto &other : c.jobs)
            if (overlaps(g, other.second.gpu)) peers[other.second.gpu.guc] = true;
        for (const auto &peer : peers) ++concurrent[peer.first];
    }
    check(!delays.empty(), "no valid GPU samples");
    std::sort(delays.begin(), delays.end());
    printf("%s valid=%zu p50=%.2f p99=%.2f max=%.2f us slow=%u ring=%u arm=%u mailbox=%u afterIdle=%u afterContend=%u\n",
           dir.c_str(), delays.size(), delays[delays.size()/2], delays[delays.size()*99/100], delays.back(),
           slow, slow-arm-mail, arm, mail, idle, contend);
    for (auto x : previous) printf("  previous publication guc=%u count=%u\n", x.first, x.second);
    for (auto x : concurrent) printf("  overlapping GPU interval guc=%u count=%u\n", x.first, x.second);
}
void vectors() {
    Completion g{};
    g.queue = 1; g.mask = 1; g.vector = 1000000; g.event = GpuCompletion;
    g.result = 0xfffffc00; g.gpu[0] = 500; g.gpu[1] = 501; g.gpu[2] = 520; g.gpu[3] = 521;
    Completion b = g;
    b.queue = 2; b.gpu[0] = 100;
    check(us(g, 0) == 1524 && overlaps(g, b), "wrapped or nested interval");
    check(!overlaps(g, g), "self");
    b.mask = 3; check(!overlaps(g, b), "ambiguous placement");
    b.mask = 1; b.cls = 4; check(!overlaps(g, b), "other class");
    b.cls = 0; b.flags = Ambiguous; check(!overlaps(g, b), "ambiguous sample");
    b.flags = 0; b.gpu[0] = 500; check(!overlaps(g, b), "touching intervals");
    b.gpu[1] = 10; check(!valid(b), "backwards tick");
    Capture c;
    g.event = ExitNoop; g.seq = 7; g.result = 1; c.add(g, 0);
    g.event = Arm; g.seq = 8; c.add(g, 0);
    check(c.priorExit({1,8}) == 1 && c.jobs.at({1,8}).arm, "contended re-entry");
    check(c.priorExit({1ull << 32 | 1,8}) == -1, "slot reused across generations");
    g.event = ExitNoop; g.seq = UINT32_MAX; g.result = 3; c.add(g, 0);
    check(c.priorExit({1,0}) == 3, "ban must not count as contention");
}
} // namespace
int main(int argc, char **argv) {
    try {
        vectors();
        for (int i = 1; i < argc; ++i) replay(argv[i]);
        puts("direct_contention_v2_test OK");
    } catch (const std::exception &e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}

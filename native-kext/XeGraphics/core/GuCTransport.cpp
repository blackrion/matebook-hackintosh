// SPDX-License-Identifier: MIT
#include "../hw/GuCPhysCT.hpp"

namespace xe {
CTB::Result CTB::put(const uint32_t *hxg, unsigned n, uint16_t fence, bool h2g) {
    if (status || head >= size || tail >= size) return broken;
    if (!hxg || !n || n > 255) return invalid;
    unsigned pad = h2g && tail + n + 1 > size ? size - tail : 0;
    if (pad + n + 1 > (head + size - tail - 1) % size) return full;
    unsigned pos = tail;
    while (pad--) words[pos++] = 0;
    words[pos++ % size] = (uint32_t(fence) << 16) | n;
    for (unsigned i = 0; i < n; i++) words[pos++ % size] = hxg[i];
    tail = pos % size;
    return ok;
}

CTB::Result CTB::get(uint32_t *hxg, unsigned capacity, unsigned &n, uint16_t &fence, bool h2g) {
    if (status || head >= size || tail >= size) return broken;
    if (head == tail) return empty;
    unsigned pos = head;
    if (h2g && head > tail && !words[head]) {
        for (; pos < size; pos++) if (words[pos]) return broken;
        pos = 0;
    }
    uint32_t header = words[pos];
    unsigned len = header & 255;
    if ((header & 0xff00) || !len || len + 1 > (tail + size - pos) % size ||
        (h2g && pos + len + 1 > size)) return broken;
    if (!hxg || len > capacity) return invalid;
    for (unsigned i = 0; i < len; i++) hxg[i] = words[(pos + 1 + i) % size];
    n = len;
    fence = header >> 16;
    head = (pos + len + 1) % size;
    return ok;
}

bool GuCTransport::send(const uint32_t *msg, unsigned n) {
    auto fence = uint16_t(notifications + 1);
    auto result = physical ? physical->put(msg, n, fence) : h2g.put(msg, n, fence, true);
    if (result == CTB::broken) reset();
    if (result != CTB::ok) return false;
    ++notifications; // model GUC_HOST_INTERRUPT after tail publication
    return true;
}

bool GuCTransport::registerLRC(uint16_t id, uint32_t ggtt, unsigned engine) {
    if (phase != idle || !ggtt || (ggtt & 4095) || (engine != 0 && engine != 4 && engine != 3)) return false;
    uint32_t reg[12] = {0x20004502, 1, id, engine, 1, 0, 0, 0, 0, 0, ggtt | 0x119, 0};
    if (!send(reg, 12)) return false;
    context = id;
    phase = registered;
    return true;
}

bool GuCTransport::enable(uint64_t deadline) {
    uint32_t request[] = {0x20001001, context, 1};
    if (phase != registered || !deadline || !send(request, 3)) return false;
    due = deadline;
    phase = enabling;
    return true;
}

bool GuCTransport::receive() {
    uint32_t msg[3];
    unsigned n;
    uint16_t fence;
    auto r = physical ? physical->get(msg, 3, n, fence) : g2h.get(msg, 3, n, fence, false);
    if (r == CTB::empty) return false;
    // Single-context model only accepts GuC SCHED_CONTEXT_MODE_DONE.
    if (r != CTB::ok || n != 3 || msg[0] != 0x90001002 || msg[1] != context ||
        msg[2] != 1 || phase != enabling) {
        reset();
        return false;
    }
    phase = ready;
    due = 0;
    return true;
}

bool GuCTransport::schedule(uint64_t token, uint64_t deadline) {
    uint32_t action[] = {0x20001000, context};
    if (phase != ready || token <= lastToken || !deadline || !send(action, 2)) return false;
    lastToken = token;
    due = deadline;
    phase = running;
    return true;
}

bool GuCTransport::retire(uint64_t token) {
    if (phase != running || token != lastToken) return false;
    phase = ready;
    due = 0;
    return true;
}

bool GuCTransport::expire(uint64_t now) {
    if (!due || now < due) return false;
    // A running job has already received its enable ACK. Its timeout
    // revokes only this context. The sibling still owns the shared CT.
    if (phase==running) resetContext();
    else reset();
    return true;
}

void GuCTransport::reset() {
    if (physical) physical->invalidate();
    resetContext();
}

void GuCTransport::resetContext() {
    h2g.reset();
    g2h.reset();
    context = due = 0;
    phase = idle;
    ++recoveries; // keep token watermark to reject stale completions
}
}

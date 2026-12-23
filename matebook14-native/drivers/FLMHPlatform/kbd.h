#pragma once
#include <stdint.h>
#include <stddef.h>

namespace kbd {
inline bool decode(const uint8_t *p, size_t n, uint16_t &value) {
    if (!p || n != 2 || (p[1] & 15)) return false;
    value = uint16_t((uint16_t(p[0]) << 4) | (p[1] >> 4));
    return true;
}
inline bool encode(uint16_t value, uint8_t *p) {
    if (!p || value > 4095) return false;
    p[0] = uint8_t(value >> 4);
    p[1] = uint8_t(value << 4);
    return true;
}
inline int target(uint16_t value, int current) {
    // 1/32 of full scale hysteresis on the falling edge only.
    if (!value) return 0;
    return value >= 3072 || (current == 4 && value >= 2944) ? 4 : 2;
}
inline int percent(int level) { return level < 0 ? -1 : level * 25; }
inline uint16_t logical(int level) { return level == 4 ? 4095 : level == 2 ? 2048 : 0; }

enum Error { OK, Unprobed, NoDevice, Transport, Package, Status, UnknownLevel, Mismatch, Invalid };
struct Reply {
    Error error;
    int status = -1;
    int level = -1;
};
inline bool command(bool write, int level, uint8_t (&bytes)[32]) {
    if (level != 0 && (!write || (level != 2 && level != 4))) return false;
    for (auto &b : bytes) b = 0;
    bytes[0] = 2;
    bytes[1] = write ? 7 : 6;
    bytes[2] = uint8_t(level);
    return true;
}
inline Reply parse(bool write, unsigned count, const uint8_t *p, size_t n) {
    if (count != 2 || !p || n < (write ? 1U : 3U)) return {Package};
    if (p[0] || (!write && p[1])) return {Status, p[0] | (write ? 0 : p[1] << 8)};
    if (write) return {OK, 0};
    if (p[2] != 0 && p[2] != 50 && p[2] != 100) return {UnknownLevel, 0};
    return {OK, 0, p[2] / 25};
}

// One atomic publication pairs each request with its sequence and PM epoch.
// Only the serial poller consumes it. PM resets it after joining that poller.
struct Mailbox {
    static constexpr uint64_t Ready = 1ULL << 12, Dirty = 1ULL << 13, Epoch = 1ULL << 48;
    uint64_t word = 0;
    uint64_t load() const { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
    static uint32_t seq(uint64_t w) { return uint32_t(w >> 16); }
    static uint16_t value(uint64_t w) { return w & 4095; }
    bool replace(uint64_t &old, uint64_t next) {
        return __atomic_compare_exchange_n(&word, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    bool request(uint16_t v, bool &merged, uint64_t old) {
        const auto epoch = old / Epoch;
        while ((old & Ready) && old / Epoch == epoch && v <= 4095) {
            const auto next = epoch * Epoch | (uint64_t(uint32_t(seq(old) + 1)) << 16) | Ready | Dirty | v;
            if (replace(old, next)) { merged = old & Dirty; return true; }
        }
        return false;
    }
    void suspend() {
        auto old = load();
        while (!replace(old, (old + Epoch) & ~uint64_t(65535))) {}
    }
    void invalidate(uint64_t ticket) { replace(ticket, ticket & ~uint64_t(65535)); }
    // Never overwrite a request arriving during a slow EC transaction.
    bool observe(uint64_t ticket, int actual, bool preserve = false) {
        return replace(ticket, (ticket & ~uint64_t(65535)) | Ready | (preserve ? value(ticket) : logical(actual)));
    }
};

// Worker-owned state. The lock-free mailbox is the only shared input.
struct Controller {
    Mailbox inbox;
    unsigned attempts = 0;
    bool available = false;
    int hw = -1, status = -1;
    Error error = Unprobed;
    uint32_t applied = 0, reads = 0, writes = 0, mismatches = 0;
    uint64_t stamp = 0;

    void suspend() {
        inbox.suspend();
        attempts = 0;
        available = false;
        hw = -1;
        stamp = 0;
        error = Unprobed;
        status = -1;
    }

    template<class Exchange, class Clock>
    void poll(bool refresh, Exchange exchange, Clock now) {
        const auto ticket = inbox.load();
        const bool pending = ticket & Mailbox::Dirty;
        if (!available) {
            // First probe and at most two retries on the normal fan cadence.
            if (attempts >= 3 || (attempts && !refresh)) return;
            ++attempts;
        } else if (!pending && !refresh) return;
        const int desired = pending ? target(Mailbox::value(ticket), hw) : -1;
        // Fn can change the EC behind our back. Only a fresh GLIV can
        // suppress SLIV for an explicit same-level request.
        if (!pending || refresh || hw < 0 || hw == desired) {
            ++reads;
            const auto r = exchange(false, 0);
            status = r.status;
            error = r.error;
            if (error != OK) {
                hw = -1;
                inbox.invalidate(ticket);
                return;
            }
            const bool unchanged = hw == r.level;
            hw = r.level;
            stamp = now();
            available = true;
            if (!pending) {
                inbox.observe(ticket, hw, unchanged);
                return;
            }
        }
        if (inbox.load() != ticket) return;
        if (hw != desired) {
            ++writes;
            const auto result = exchange(true, desired);
            ++reads;
            const auto check = exchange(false, 0);
            status = result.error == OK ? check.status : result.status;
            error = result.error == OK ? check.error : result.error;
            hw = check.level;
            if (check.error == OK) stamp = now();
            if (error == OK && hw != desired) { ++mismatches; error = Mismatch; }
            if (error != OK) {
                if (hw < 0) inbox.invalidate(ticket);
                else inbox.observe(ticket, hw);
                return;
            }
        }
        applied = Mailbox::seq(ticket);
        inbox.observe(ticket, hw, true);
    }
};
}

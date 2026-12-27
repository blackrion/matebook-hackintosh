// SPDX-License-Identifier: MIT
#pragma once
namespace flmh {
enum class Profile { AC, Battery, Interactive };
struct Topology {
    unsigned p, e, threads;
    bool valid() const { return p == 4 && e == 8 && threads == 16; }
};

// Proposed EPP only. Never take ownership of XCPM or program a register.
class Policy {
    Profile current = Profile::AC, previous = Profile::AC;
    bool awake = false, undo = false;
public:
    static constexpr unsigned invalid = 256;
    static unsigned target(Profile p) {
        switch (p) {
            case Profile::AC: return 48;
            case Profile::Battery: return 128;
            case Profile::Interactive: return 32;
        }
        return invalid;
    }
    unsigned epp() const { return awake ? target(current) : invalid; }
    bool wake(Topology topology, bool hwp) {
        awake = topology.valid() && hwp;
        undo = false;
        return awake;
    }
    void sleep() { awake = undo = false; }
    bool select(Profile next, unsigned lower, unsigned upper) {
        unsigned value = target(next);
        if (!awake || upper >= invalid || value < lower || value > upper) return false;
        if (current != next) {
            previous = current;
            current = next;
            undo = true;
        }
        return true;
    }
    bool rollback() {
        if (!awake || !undo) return false;
        current = previous;
        undo = false;
        return true;
    }
};
}

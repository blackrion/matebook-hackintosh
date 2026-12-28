// SPDX-License-Identifier: MIT
#pragma once
namespace flmh {
struct Topology {
    unsigned p, e, threads;
    bool valid() const { return p == 4 && e == 8 && threads == 16; }
};

constexpr unsigned invalidEpp = 256;
}

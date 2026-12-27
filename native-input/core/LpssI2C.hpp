// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flmh {
enum class Result { ok, invalid, nack, arbitration, abort, timeout, offline };
struct Registers {
    void *context;
    uint32_t (*read)(void *, unsigned);
    void (*write)(void *, unsigned, uint32_t);
    void (*waitMicrosecond)(void *);
};

class LpssI2C {
    Registers io;
    bool ready = false;
    uint32_t get(unsigned r) { return io.read(io.context, r); }
    void put(unsigned r, uint32_t v) { io.write(io.context, r, v); }
    bool enable(bool on);
    Result recover(Result cause);
public:
    explicit LpssI2C(Registers regs) : io(regs) {}
    bool configure();
    bool quiet() { ready=false; return enable(false); }
    Result transfer(const uint8_t *tx, size_t n, uint8_t *rx, size_t m);
};
}

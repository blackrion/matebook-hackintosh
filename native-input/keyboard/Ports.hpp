// SPDX-License-Identifier: MIT
#pragma once
struct KeyboardPorts {
    static uint64_t now() { return mach_absolute_time()/1000; }
    static void delay() { IODelay(10); }
    static uint8_t read(uint16_t port) {
        uint8_t value;
        asm volatile("inb %w1,%0" : "=a"(value) : "Nd"(port) : "memory");
        return value;
    }
    static void write(uint16_t port,uint8_t value) {
        asm volatile("outb %0,%w1" :: "a"(value),"Nd"(port) : "memory");
    }
};

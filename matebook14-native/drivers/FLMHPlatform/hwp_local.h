// SPDX-License-Identifier: BSD-2-Clause
// Tahoe 25G342 x86_64 package-control path, _xcpm_enable_pstate_ctrs + 0x1190.
// Keep the original entry route for tracing, counters, package-only changes,
// the direct (non-package) path and verification after the package update.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace FlmhLocal {
constexpr size_t Entry = 0x1190, Size = 0x211;
constexpr size_t Write = 0x1b3, Resume = 0x1c3;

// Match the entire hot routine through ret, including the stack layout,
// branches, register allocation, RIP-relative operands and both WRMSRs.
// FNV-1a is a build fingerprint. An unknown build stays on the post hook.
inline bool matches(const uint8_t *code, size_t len, size_t offset) {
    if (!code || len < Size || offset != Entry) return false;
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < Size; ++i) hash = (hash ^ code[i]) * 1099511628211ULL;
    return hash == 0x6101386de78478e9ULL;
}
} // namespace FlmhLocal

#if defined(__APPLE__) && defined(__x86_64__)
// The short route replaces only the five-byte MOV ECX,774h. At this point
// R9 is the complete local request, R10|RBX the pending package request,
// and CL the XCPM dirty flags. The original frame is 16-byte aligned. Save
// the caller-saved registers, reproduce R8=RDX and resume at Apple's flag
// reload, before the independent 772h branch. No private XCPM data writes.
// The host ABI test uses this same bridge with an unprivileged callback.
extern "C" {
    __attribute__((visibility("hidden"), used)) uintptr_t flmhHwpContinue;
    __attribute__((visibility("hidden"), used, noinline)) void flmhHwpLocalCommit(uint64_t, uint64_t, unsigned);
    __attribute__((visibility("hidden"), naked, noinline)) void flmhHwpLocalBridge() {
        __asm__ volatile(
            "pushq %rax\n pushq %rcx\n pushq %rdx\n pushq %rsi\n"
            "pushq %rdi\n pushq %r9\n pushq %r10\n pushq %r11\n"
            "movq %r9, %rdi\n movq %r10, %rsi\n orq %rbx, %rsi\n movzbl %cl, %edx\n"
            "callq _flmhHwpLocalCommit\n"
            "popq %r11\n popq %r10\n popq %r9\n popq %rdi\n"
            "popq %rsi\n popq %rdx\n popq %rcx\n popq %rax\n"
            "movq %rdx, %r8\n movl $0x774, %ecx\n"
            "jmpq *_flmhHwpContinue(%rip)\n");
    }
}
#endif

// SPDX-License-Identifier: MIT
#pragma once

// Wait-only classification. Never feed Failed into retirement or dependency checks.
namespace XeWait {
enum class WaitOutcome { Pending, Completed, Failed };

template<class Fence, class Failed>
inline WaitOutcome classify(bool complete, bool dgfx, bool available, bool wedged,
	const Fence *f, unsigned n, uint64_t point, Failed failed) {
	if (complete) return WaitOutcome::Completed;
	if (dgfx || available) return WaitOutcome::Pending;
	if (wedged) return WaitOutcome::Failed;
	// Binary: caller supplies syncBinSpan. Timeline: include all dependencies
	// through the first covering point, including ties (xeTimelineValue).
	for (unsigned i = 0; i < n; ++i) {
		if (failed(f[i])) return WaitOutcome::Failed;
		if (point && f[i].point >= point && (i + 1 == n || f[i + 1].point > f[i].point)) break;
	}
	return WaitOutcome::Pending;
}

struct Set {
	unsigned completed = 0;
	bool failed = false;
	bool add(WaitOutcome state, bool all) {
		if (state == WaitOutcome::Completed) { ++completed; return !all; }
		if (state == WaitOutcome::Failed) { failed = true; return all; }
		return false;
	}
};
}

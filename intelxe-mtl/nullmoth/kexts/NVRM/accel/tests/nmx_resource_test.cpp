// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "nmx_heads.h"
#include <cassert>
#include <cstdio>

int main() {
	for (unsigned head = 0; head != 5; ++head) {
		assert(!nmxIdleResource(false, head, true));
		assert(!nmxIdleResource(true, head, false));
		assert(nmxIdleResource(true, head, true) == (head != 0));
	}
	// A previously idle pipe becomes eligible on the first connection change.
	NmxHeadIn h = {};
	h.published = h.registered = h.piped = h.pipeFB = h.disconnected = true;
	assert(nmxHeadVerdict(1, h, {}) == kNmxHeadPipedOffline && nmxIdleResource(true, 1, h.disconnected));
	h.disconnected = false;
	assert(nmxHeadVerdict(1, h, {}) == kNmxHeadPiped && !nmxIdleResource(true, 1, h.disconnected));
	puts("NMX: offline secondary display re-enters on connect, other failures stay visible");
}

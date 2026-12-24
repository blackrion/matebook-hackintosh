// SPDX-License-Identifier: MIT
#include "../IntelXeFrameTrace.h"
#include <atomic>
#include <thread>
#include <cassert>
#include <cstdio>
using namespace xft;
static Record sample(uint32_t f, uint32_t flags) {
	Record r = {};
	r.flags = flags; r.hwFrame = f; r.hwStampUs = f*8333u; r.periodNs = 8333333; r.flipUs = f;
	return r;
}
int main() {
	IntelXeFrameTrace t = {};
	Snapshot s;
	for (unsigned f=0; f<300; ++f) t.add(sample(f,Scan));
	assert(rate(t.h.scan1,t.h.scanSamples)==1000 && !rate(t.h.flip1,t.h.presentSamples));
	t.newEpoch(0);
	for (unsigned f : {~1u,~0u,0u,1u}) {
		t.add(sample(f,Scan)); t.add(sample(f,Present|Tile4|DPT));
	}
	assert(t.h.scan1==3 && t.h.flip1==3 && t.h.tile4==4 && t.h.dpt==4);
	assert(t.h.writeSeq==304 && rate(t.h.flip1,t.h.presentSamples)==1000);
	t.add(sample(2,Immediate|Present)); t.add(sample(3,Present));
	assert(t.h.presentSamples==5 && t.last.dhwPresent==2 && t.h.flip2==1);
	t.newEpoch(0); t.add(sample(500,Present)); t.add(sample(500,Scan));
	assert(!t.last.dhwScan && !t.last.dhwPresent && t.snapshot(s) && p99(s)==500);
	assert(s.h.scanTotal==305 && s.h.presentTotal==6 && s.h.magic==0x31544658);
	std::atomic<bool> done{false}, observed{false};
	std::thread writer([&]{
		for (unsigned i=501;i<200000;++i) {
			t.add(sample(i,Scan));
			if (i == 1024) while (!observed) std::this_thread::yield();
			if (!(i%256)) std::this_thread::yield();
		}
		done=true;
	});
	do {
		if (!t.snapshot(s)) { std::this_thread::yield(); continue; }
		for (unsigned i=0;i<Capacity;++i) {
			const auto &r=s.rows[i];
			assert(r.hwStampUs==r.hwFrame*8333u && (r.seq-1)%Capacity==i);
			assert(s.h.writeSeq-r.seq<Capacity);
		}
		if (s.h.lastHwFrame >= 1024) observed = true;
	} while (!done);
	writer.join();
	assert(t.snapshot(s) && s.h.lastHwFrame==199999);
	puts("frame_trace: PASS");
}

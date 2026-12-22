// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../IntelXeFB/IntelXeUma.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
using namespace intelxeuma;

int main() {
	struct Run { uint64_t dpa, len; } runs[1353];
	uint64_t table[11 * 512 + 1];
	memset(table, 0xff, sizeof(table));
	for (unsigned i = 0; i < 1353; ++i)
		runs[i] = {0x123400000ull + 65536ull * i, (i < 4 ? 3ull : 4ull) * 4096};
	CHECK(dptPages(5120) == 10 && dptPages(5121) == 11 && dptPages(5408) == 11);
	CHECK(dptPages(5632) == 11 && dptPages(5633) == 12 && dptPages(16384) == 32);
	CHECK(fillDpt(table, 5408, runs, 1353, 0));
	unsigned n = 0;
	for (auto r : runs)
		for (unsigned j = 0; j < r.len; j += 4096)
			CHECK(table[n++] == ((r.dpa + j) | 1 | (2ull << 52)));
	CHECK(n == 5408);
	while (n < 11 * 512) CHECK(table[n++] == 0);
	CHECK(table[n] == ~0ull);
	CHECK(!fillDpt(table, 5408, runs, 1352, 0));
	CHECK(fillDpt(table, 5408, runs, 0, 0x100000));
	CHECK(table[5407] == ((0x100000ull + 5407 * 4096) | (2ull << 52) | 1));
	CHECK(!fillDpt(table, 1, runs, 0, 1));
	CHECK(displayPte(true, 0x100000, 3) == (0x100001 | (3ull << 52)));
	CHECK(displayPte(false, 0x100000, 3) == 0x100003);
	CHECK(usesDpt(true, true, 0x80) && !usesDpt(true, true, 0x80080));
	CHECK(!usesDpt(false, true, 0) && !usesDpt(true, false, 0));
	CHECK(dptSurf(0xe0000000, 0) == 0xe0000000 && dptSurf(0xe4000000, 2 << 20) == 0xe4001000);

	Watermarks linear = {{0x80008031, 0x8031, 0x8031, 0x8031, 0x8031, 0x8031, 0x80010061, 0x4007, 0x4007}};
	const auto saved = linear;
	Watermarks tiled{};
	auto compute = [&](uint32_t available) { return computeTile4Wm(linear, 2880, 11520, 3250, 798700, available, tiled); };
	CHECK(planeBlocks(0x07df0000) == 2016 && planeBlocks(0x07df0004) == 2012 && !planeBlocks(2));
	CHECK(compute(2016));
	CHECK(tiled.reg[0] == 0x8001005c);
	for (unsigned i = 1; i < 9; ++i) CHECK(tiled.reg[i] == linear.reg[i]);
	CHECK(!memcmp(&linear, &saved, sizeof(linear)));
	CHECK(control(control(0x84000008, true), false) == 0x84000008);
	CHECK(stride(11520, true) == 90 && stride(11520, false) == 180);
	CHECK(!compute(91) && !compute(182) && compute(183));
	linear.reg[7] |= 1u << 31;
	linear.reg[8] |= 1u << 31;
	CHECK(!compute(197) && compute(198));
	CHECK(tiled.reg[7] == 0x800100c5 && tiled.reg[8] == 0x800100c5);
	linear.reg[1] = 0x80014031;
	CHECK(compute(2016) && tiled.reg[1] == 0x80014073);

	// H1: VBL interleaved with mid-frame FIFO underruns across 3 consecutive frames must trip.
	FaultTracker ft{};
	CHECK(!ft.observe(false, faults, 10));
	CHECK(!ft.observe(true, 0, 100) && ft.streak == 0);        // Frame 1 VBL
	CHECK(!ft.observe(true, fifo, 100) && ft.streak == 1);     // Frame 1 mid-scan underrun
	CHECK(!ft.observe(true, fifo, 100) && ft.streak == 1);     // duplicate underrun same frame: capped at 1
	CHECK(!ft.observe(true, 0, 200) && ft.streak == 1);        // Frame 2 VBL: must NOT clear streak!
	CHECK(!ft.observe(true, fifo, 200) && ft.streak == 2);     // Frame 2 mid-scan underrun
	CHECK(!ft.observe(true, 0, 300) && ft.streak == 2);        // Frame 3 VBL: must NOT clear streak!
	CHECK(ft.observe(true, fifo, 300) && ft.streak == 3 && ft.tripped);

	// Clean frame clears streak: Frame 1 underrun -> Frame 2 clean -> Frame 3 VBL clears streak.
	FaultTracker ftClean{};
	CHECK(!ftClean.observe(true, 0, 100));
	CHECK(!ftClean.observe(true, fifo, 100) && ftClean.streak == 1);
	CHECK(!ftClean.observe(true, 0, 200) && ftClean.streak == 1);
	CHECK(!ftClean.observe(true, 0, 300) && ftClean.streak == 0 && !ftClean.tripped);

	// Delayed VBL service consumer: IRQ captures each frame's FRMTMSTMP immediately so even if
	// serviceFault() is blocked on fDispLock during Frame 2 and wakes on Frame 3, Frame 2 and Frame 3
	// underruns are never collapsed into one frame and streak reaches 3.
	FaultTracker ftDelay{};
	CHECK(!ftDelay.observe(true, fifo, 100) && ftDelay.streak == 1); // Frame 1 IRQ
	CHECK(!ftDelay.observe(true, fifo, 200) && ftDelay.streak == 2); // Frame 2 IRQ (service delayed)
	CHECK(ftDelay.observe(true, fifo, 300) && ftDelay.streak == 3 && ftDelay.tripped); // Frame 3 IRQ

	// H2: Hard fault latched during Tile4 survives a subsequent layout switch to Linear.
	FaultTracker ftHard{};
	CHECK(ftHard.observe(false, 0, 400, planeFault) && ftHard.tripped && ftHard.hardLatched == planeFault);
	ftHard.resetFifo();
	CHECK(ftHard.tripped && ftHard.hardLatched == planeFault);
	FaultTracker ftAts{};
	CHECK(ftAts.observe(true, atsFault, 500) && ftAts.tripped && ftAts.hardLatched == atsFault);
	puts("MTL Tile4 PASS");
}

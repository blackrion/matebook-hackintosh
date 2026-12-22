// SPDX-License-Identifier: MIT
// c++ -std=c++17 -I.. mtl_m1a_test.cpp ../xe_platform.cpp
#include <cassert>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include "xe_m1a.h"
#include "lrc.h"

static void stolen() {
	const auto st = xeStolenDecodeIgfx(0x1c0, 2 << 7, 0x100000000ull, 64 << 20, 0);
	assert(st.size == 28 << 20);
	assert(!xeStolenDecodeIgfx(0x1c0, 0, ~0ull - 4095, 64 << 20, 0).size);
	XeStolenRanges m{};
	uint64_t off = 0;
	assert(!m.alloc(4096, off));
	m.reset(st);
	const uint64_t gsm[] = {st.gpuBase | 3, (st.gpuBase + 4096) | 3, (st.gpuBase + 16384) | 3, 0};
	assert(xeReserveGop(m, st, {0, 12288}, gsm) && m.count == 2);
	assert(!xeReserveGop(m, st, {12288, 16384}, gsm));
	assert(!m.release(0, 8192) && !m.insert(4096, 8192, false));
	assert(!m.insert(0, 0, true) && !m.insert(8193, 4096, true));
	assert(!m.alloc(1, off) && !m.alloc(~4095ull, off));
	assert(!m.insert(st.size, 4096, false) && !m.insert(~4095ull, 8192, true));
	assert(m.alloc(8192, off) && off == 8192);
	assert(!m.release(off, 4096) && m.release(off, 8192) && !m.release(off, 8192));
	assert(m.alloc(12288, off) && off == 20480);
	for (unsigned i = 3; i < 128; ++i) assert(m.alloc(4096, off));
	assert(!m.alloc(4096, off));

	XeGopSpan g{};
	assert(g.stable(0x1001, 0x1fff) && !g.stable(0x1000, 0x2000));
	assert(!g.stable(0xfffff000, ~0u));
	constexpr unsigned enable = 1u << 31, rgb = enable | (4u << 24), order = 1u << 20;
	assert(g.decode(rgb, 0, 0x800, 32767, 0) && g.end == 131072);
	for (unsigned ctl : {rgb, rgb | order, enable | (2u << 24), enable | (2u << 24) | order}) {
		assert(g.decode(ctl, 0, 1, 14, 1));
		assert(!g.decode(ctl, 0, 1, 15, 1));
	}
	constexpr unsigned rgb565 = enable | (14u << 24), fp16 = enable | (6u << 24);
	assert(g.decode(rgb565, 0, 1, 31, 0) && !g.decode(rgb565, 0, 1, 32, 0));
	assert(g.decode(fp16, 0, 1, 7, 0) && !g.decode(fp16, 0, 1, 8, 0));
	assert(!g.decode(enable, 0, 1, 0, 0) && !g.decode(rgb | (1u << 23), 0, 1, 0, 0));
	const auto l = xeLayout(1270);
	assert(g.decode(rgb, 0, 120, (1079u << 16) | 1919, 0) && !g.bootstrap(l));
	assert(g.decode(rgb, 0, 120, (1079u << 16) | 1919, 16u << 16) && g.bootstrap(l));
	assert(!g.decode(rgb, 0xfffff000, 120, 1079u << 16, 0));
	assert(!g.decode(rgb | (1 << 10), 0, 120, 0, 0) && !g.decode(rgb, 0, 0, 0, 0));
	for (auto addr : {0x800000u, 0x1500000u, 0x1f00000u, l.pool, l.end() - 4096, l.end()}) {
		assert(g.decode(rgb, addr, 64, 0, 0));
		assert(g.bootstrap(l) == (addr != l.end()));
	}
}

int main() {
	constexpr uint64_t mib = 1ull << 20;
	assert(xeUmaBudgetBytes(2048 * mib) == 1536 * mib);
	assert(xeUmaBudgetBytes(8193 * mib) == 4096 * mib);
	assert(xeUmaBudgetBytes(16384 * mib) == 8192 * mib);
	assert(xeUmaBudgetBytes(32768 * mib) == 8192 * mib);
	stolen();
	constexpr unsigned gfx = 12u << 22 | 70u << 14, media = 13u << 22, display = 14u << 22;
	assert(xeMtlIdentity(gfx | 3, media, display));
	assert(xeMtlIdentity(0x0311c004, media, display));   // MateBook 14, 12.71 step 4
	assert(xeMtlIdentity(12u << 22 | 74u << 14, media, display));
	assert(!xeMtlIdentity(12u << 22 | 72u << 14, media, display));
	assert(!xeMtlIdentity(12u << 22 | 69u << 14, media, display));
	assert(!xeMtlIdentity(20u << 22 | 1u << 14, media, display));
	assert(!xeMtlIdentity(gfx, ~0u, display) && !xeMtlIdentity(gfx, media, 0));
	const auto m = xePlatformFind(0x7d55), b = xePlatformFind(0xe20b);
	assert(m && b && !m->supported && !strcmp(m->testerBootArg, "intelxe_allow_mtl"));
	for (unsigned i = 0; i < m->nIds; ++i) {
		const auto id = m->ids[i];
		assert(!xeTesterAllowed(m, id, false, 0) && !xeTesterAllowed(m, id, true, id));
		assert(xeTesterAllowed(m, id, true, 0) == (id == 0x7d55));
	}
	assert(xeSystemBoWC(m, true) && !xeSystemBoWC(m, false));
	assert(!xeSystemBoWC(b, true) && !xeSystemBoWC(b, false));
	assert(m->vmMaxLevel == 3 && b->vmMaxLevel == 4 && xePlatformVmSize(m) == 1ull << 48);
	assert(xeMemKernelRegion(m, XE_KOBJ_PAGETABLE) == XE_MEM_SYSTEM);
	for (unsigned i = 0; i <= 4; ++i) {
		assert(xePtIndex((1ull << 48) - 4096, i) == (i == 4 ? 0 : 511));
		assert(xePtIndex(1ull << (12 + 9*i), i) == 1);
	}
	assert(xePde(m, 4096) == 0x101b && xePde(b, 4096) == 0x101b);
	assert(xeGgttSystemPte(1270, 4096) == (4097 | 3ull << 52) && xeGgttSystemPte(2001, 4096) == (4097 | 1ull << 53));
	for (int lvl = 0; lvl <= 2; ++lvl) {
		assert(xeNullLeaf(m, lvl) == (lvl ? 0x29b : 0x21b));
		assert(xeNullLeaf(b, lvl) == (lvl ? 0xa93 : 0xa13));
		for (unsigned pat = 0; pat < 5; ++pat)
			assert(!(xeLeaf(m, 0, lvl, pat, false, true) & 0xc00));
	}
	assert(xeLeaf(b, 0, 0, 3, false, true) == 0xc1b);
	assert(xeLeaf(m, 0, 1, 4, true, false) == 0x1081);
	assert(xeLeafChild(0x201081, 1, 511) == 0x3ff081);
	assert(xeLeafChild(xeNullLeaf(m, 1), 1, 511) == xeNullLeaf(m, 0));
	assert(m->mocsUcIndex == 9 && xeMtlGlobal[9] == 0x10c && xeMtlL3[4] == 0x500050);
	const uint32_t pat[] = {0, 4, 12, 2, 3};
	assert(!memcmp(pat, xeMtlPat, sizeof pat));
	assert(xeLrcOffsets(1270, 0) == xp_mtl_rcs_offsets && xeLrcOffsets(1270, 1) == xp_gen12_xcs_offsets);
	assert(xeLrcOffsets(1270, 4) == xp_dg2_xcs_offsets && xeLrcOffsets(2001, 4) == xp_xe2_xcs_offsets);
	for (auto d : {m, b}) {
		const auto layout = xeLayout(d->graphicsVerx100);
		assert(layout.stride() == (d == m ? 0x12000 : 0x8000));
		assert(layout.goldenCompute() == (d == m ? 0x18000 : 0xe000));
		assert(layout.miscBytes() == (d == m ? 0x26000 : 0x11000));
		for (unsigned i = 0; i < kSlots; ++i) {
			const unsigned start = layout.pool + i * layout.stride();
			assert(start + 0x4000 + layout.compute <= start + layout.stride());
			assert(start + layout.stride() <= 0xa800000 || start >= 0xc503000);
		}
		for (unsigned drm : {0, 1, 4}) {
			uint32_t r[1024]{};
			lrcSetOffsets(r, xeLrcOffsets(d->graphicsVerx100, drm), 0x2000);
			assert(r[CTX_CONTEXT_CONTROL-1] == 0x2244 && r[CTX_RING_START-1] == 0x2038);
			assert(r[CTX_RING_HEAD-1] == 0x2034 && r[CTX_RING_TAIL-1] == 0x2030 && r[CTX_RING_CTL-1] == 0x203c);
			assert(r[CTX_PDP0_UDW-1] == 0x2274 && r[CTX_PDP0_LDW-1] == 0x2270);
			r[CTX_ASID] = 99;
			xeLrcRoot(r, 0x12345678101bull, d->hasAsid, 7);
			assert(r[CTX_ASID] == (d == b ? 7 : 99));
			assert(r[CTX_PDP0_UDW] == 0x1234 && r[CTX_PDP0_LDW] == 0x5678101b);
		}
	}
	puts("MTL M1a passed");
}

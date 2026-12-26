// SPDX-License-Identifier: MIT
#include "../IntelXeDisplayPower.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {
using namespace xepower;
constexpr uint32_t kMtl = 14u << 22, kBmg = kMtl | (1u << 14);
constexpr uint32_t ctl = 0x60800, ctl2 = 0x60900, status = 0x60840, status2 = 0x60940;
constexpr uint32_t irq = 0x60818, imr = 0x60814, debug = 0x60860, enabled = 1u << 31;
constexpr Mode panel{2880, 1920, 3040, 520, 747110400, true, true, true, false};

struct Op { char kind; uint32_t addr, value; };
struct Device {
	std::map<uint32_t, uint32_t> mmio{{kDc, 0x400}, {ctl, 0x20100001}, {ctl2, 0x4811},
	    {imr, 0x80}, {debug, 0x04008000}, {kDipCtl, 0x10000010}, {kVsc, 0x12345678},
	    {kVsc + 32, 0xffff}, {xepsr::CURSURFLIVE(0), 0xfb000000}};
	std::map<uint32_t, uint8_t> dpcd{{0x2e, 1}, {0x70, 3}, {0x71, 0x3a}, {0x72, 4}, {0x74, 1},
	    {0x100, 30}, {0x101, 0x84}, {0x700, 5}, {0x2009, 1}, {0x116, 0}, {0x344, 0x10}};
	std::vector<Op> log;
	uint32_t elapsed = 0, failRead = ~0u, dropReg = ~0u, badAux = ~0u;
	unsigned auxWrites = 0, failWrite = 0, dropCount = 0, dcReads = 0, revert = 0;
	bool vrr = false, arming = false, pending = false, injectVrr = false;
	bool failClear = false, errorOnArm = false, stuckDc = false, stuckSource = false;
	bool vrrBusy() {
		return xepsr::isVrrBusy(vrr, arming, pending, mmio[0x60420], mmio[0x6042c]);
	}
	uint32_t read(uint32_t r) {
		if (r == kDc && ++dcReads == revert) mmio[r] |= 2;
		return r == failRead ? ~0u : mmio[r];
	}
	void write(uint32_t r, uint32_t v) {
		log.push_back({'M', r, v});
		if (r == dropReg && dropCount) { --dropCount; return; }
		if (r == irq) { mmio[r] &= ~v; return; }
		if (r == kDc && stuckDc) return;
		if (r == ctl || r == ctl2) {
			assert(!(mmio[kDc] & 3u));
			if ((v & enabled) && errorOnArm) mmio[irq] |= 4;
			if (stuckSource && !(v & enabled)) return;
		}
		if (r == kDc && (v & 3u)) {
			assert((mmio[ctl2] & enabled) && !(mmio[ctl] & enabled) && !vrrBusy());
			assert(dpcd[0x170] & 1);
		}
		mmio[r] = v;
	}
	void beforeAux() {
		assert(!(mmio[kDc] & 3u));
		assert(!((mmio[ctl] | mmio[ctl2]) & enabled));
		assert((mmio[status] >> 29) == 0 && (mmio[status2] >> 28) == 0);
	}
	bool readAux(uint32_t a, uint8_t *p, uint32_t n) {
		beforeAux();
		log.push_back({'R', a, n});
		if (a == badAux) return false;
		for (unsigned i = 0; i < n; ++i) p[i] = dpcd[a + i];
		return true;
	}
	bool writeAux(uint32_t a, uint8_t v) {
		beforeAux();
		log.push_back({'A', a, v});
		dpcd[a] = v; // simulate an ACK lost after committing to the sink
		if (injectVrr && a == 0x170 && (v & 1)) vrr = true;
		return ++auxWrites != failWrite && !(failClear && a == 0x170 && !v);
	}
	void delay(uint32_t us) { elapsed += us; }
	bool finishAux() { return true; }
	size_t find(char k, uint32_t a, uint32_t v, size_t from = 0) const {
		for (size_t i = from; i < log.size(); ++i)
			if (log[i].kind == k && log[i].addr == a && log[i].value == v) return i;
		assert(false && "missing register transaction");
		return log.size();
	}
};

struct Fixture {
	Device d;
	State s{};
	xepsr::Caps c = xepsr::parseCaps(3, 0x3a, true, true);
	explicit Fixture(int dc = 6, int psr = 2) {
		s.req = request(true, kMtl, 0, psr, dc);
		if (psr == 2) s.sink = probe(d, c);
		d.log.clear();
	}
	bool start(Mode m = panel) { return sync(d, s, c, m); }
	void clean() {
		assert(!s.engaged() && !s.psr2Active && !s.active);
		assert(!d.dpcd[0x170] && !d.dpcd[0x116] && d.dpcd[0x344] == 0x10);
		assert(d.mmio[ctl] == 0x20100001 && d.mmio[ctl2] == 0x4811);
		assert(d.mmio[kManTrk] == 0 && d.mmio[imr] == 0x80 && d.mmio[debug] == 0x04008000);
		assert(d.mmio[kVsc] == 0x12345678 && d.mmio[kVsc + 32] == 0xffff);
		assert(d.mmio[kDc] == 0x400);
	}
};

void gates() {
	for (auto req : {request(false, kBmg, 0, 2, 6), request(true, kBmg, 0, 2, 6),
	                 request(false, kMtl, 0, 2, 6), request(true, ~0u, 0, 2, 6),
	                 request(true, kMtl, 1, 2, 6), request(true, kMtl, 0, 0, 6),
	                 request(true, kMtl, 0, 3, 5)}) {
		Fixture f;
		f.s.req = req;
		assert(!req.psr && !req.dc && f.start());
		assert(quiesce(f.d, f.s, true) && f.d.log.empty() && !f.d.dcReads);
	}
	assert(!request(true, kMtl, 0, 1, 5).dc);
	assert(!request(true, kMtl, 0, 2, 1).dc);
	uint8_t edid[128] = {};
	edid[8] = 0x14; edid[9] = 0x8f; edid[10] = 0x42; edid[11] = 0x01;
	assert(edo142(edid, sizeof edid) && !edo142(edid, 11) && !edo142(nullptr, 128));
	edid[11] = 0;
	assert(!edo142(edid, sizeof edid));
	Fixture a;
	Mode m = panel;
	m.internal = false;
	assert(a.start(m) && a.d.log.empty());
	m = panel; m.vblankUs = 54;
	assert(!a.start(m) && a.s.lastReason == Reason::SetupTimeExceedsVblank && a.d.log.empty());
	for (auto r : {0x60420u, 0x6042cu}) {
		Fixture f;
		f.d.mmio[r] = ~0u;
		assert(f.start() && f.s.vrrBlocked && !f.s.active && f.d.log.empty());
	}
}

void ladder() {
	for (int dc : {0, 5, 6}) {
		Fixture f(dc);
		auto &d = f.d; auto &s = f.s;
		assert(f.start() && s.active && s.psr2Active && s.dc == dc);
		assert(d.mmio[kDc] == uint32_t(0x400 + (dc == 5 ? 1 : dc == 6 ? 2 : 0)));
		assert(d.mmio[ctl2] == 0x9000fe26 && d.mmio[ctl] == 0x20000000);
		assert(d.mmio[kManTrk] == 0x80002000 && d.mmio[kDipCtl] == 0x14000010);
		assert(d.mmio[kVsc] == 0x0e040700 && d.mmio[debug] == 0x1e008000);
		for (unsigned i = 1; i <= 8; ++i) assert(!d.mmio[kVsc + 4 * i]);
		size_t p = d.find('M', imr, 0x87);
		p = d.find('M', irq, 7, p);
		p = d.find('M', kVsc, 0x0e040700, p);
		p = d.find('A', 0x116, 3, p);
		p = d.find('A', 0x170, 0x60, p);
		p = d.find('A', 0x170, 0x61, p);
		p = d.find('A', 0x600, 1, p);
		p = d.find('M', kManTrk, 0x80002000, p);
		p = d.find('M', ctl, 0x20000000, p);
		p = d.find('M', ctl2, 0x9000fe26, p);
		if (dc) d.find('M', kDc, d.mmio[kDc], p);
		const size_t ops = d.log.size();
		assert(f.start() && d.log.size() == ops && s.enables == 1);
		assert(activity(d, 2));
		assert(d.log.size() == ops + 2 && d.log[ops].value == 0x80006000);
		d.find('M', 0x700ac, 0xfb000000, ops);
		d.mmio[kDipCtl] &= ~0x10u; // live HDR slot changed
		d.log.clear();
		assert(quiesce(d, s));
		p = dc ? d.find('M', kDc, 0x400) : 0;
		p = d.find('M', ctl2, 0x1000fe26, p);
		p = d.find('A', 0x170, 0, p);
		p = d.find('A', 0x116, 0, p);
		d.find('M', kManTrk, 0, p);
		assert(d.mmio[kDipCtl] == 0x10000000);
		f.clean();
		assert(s.dcDisables == (dc ? 1u : 0u));
	}
	Fixture f(6, 1);
	assert(f.start() && f.s.active && !f.s.psr2Active && !f.s.dc);
	assert(f.d.dpcd[0x170] == 7 && f.d.mmio[kVsc] == 0x08020700);
	const auto n = f.d.log.size();
	assert(activity(f.d, 1) && f.d.log.size() == n + 1);
	assert(quiesce(f.d, f.s)); f.clean();
}

void capabilityFallback() {
	for (uint32_t addr : {0x2eu, 0x72u, 0x700u, 0x100u}) {
		Fixture f;
		f.d.badAux = addr;
		f.s.sink = probe(f.d, f.c);
		assert(!f.s.sink.valid);
		assert(f.start() && f.s.active && !f.s.psr2Active && !f.s.dc && f.s.fallbacks == 1);
		assert(!strcmp(f.s.dcReason, "needs-psr2"));
		assert(quiesce(f.d, f.s)); f.clean();
	}
	Fixture f;
	f.d.dpcd[0x100] = 0;
	f.d.dpcd[0x115] = 2;
	f.d.dpcd[0x14] = 0x78; f.d.dpcd[0x15] = 0x69; // 27000 x 200 kbit/s
	f.d.dpcd[0x72] = 0; f.d.dpcd[0x74] = 0;
	f.d.badAux = 0x2009;
	auto t = probe(f.d, f.c);
	assert(t.valid && t.rate == 20 && t.x == 4 && t.y == 1 && t.latency == 8);
	assert((psr2Plan(f.c, t, panel).ctl & 0xffu) == 0x99);
	Mode m = panel;
	m.htotal = 2960;
	t.rev = 4;
	assert(!psr2Plan(f.c, t, m).ctl);
	t.rev = 5;
	auto p = psr2Plan(f.c, t, m);
	assert((p.ctl & (1u << 25)) && p.cfg == 0x71);
	m.clockHz = 950000000;
	assert(!psr2Plan(f.c, t, m).ctl);
	t.y = 7;
	assert(!psr2Plan(f.c, t, panel).ctl);
	m = panel; m.edo = false;
	assert(f.start(m) && !f.s.psr2Active && !f.s.dc);
	assert(xepsr::isIdleFromHardware(0, 0, enabled, 7u << 28));
	assert(xepsr::isIdleFromHardware(0, 0, enabled, 8u << 28));
	assert(!xepsr::isIdleFromHardware(0, 0, enabled, 9u << 28));
}

void rollback() {
	// Lost ACK after each sink write. Confirm the PSR2 rollback precedes
	// fallback, including the case where only ALPM has been touched.
	for (unsigned i = 1; i <= 4; ++i) {
		Fixture f;
		f.d.failWrite = i;
		assert(f.start() && f.s.active && !f.s.psr2Active && f.s.auxFailures == 1 && !f.s.dc);
		size_t p = f.d.find('A', 0x116, 0);
		f.d.find('A', 0x170, 6, p);
		assert(quiesce(f.d, f.s)); f.clean();
	}
	for (auto r : {kManTrk, ctl2, kVsc, debug}) {
		Fixture f;
		f.d.dropReg = r; f.d.dropCount = 1;
		assert(f.start() && f.s.active && !f.s.psr2Active && !f.s.dc && f.s.fallbacks == 1);
		assert(quiesce(f.d, f.s)); f.clean();
	}
	Fixture a;
	a.d.failRead = ctl2;
	assert(!a.start() && a.s.cleanup && a.d.auxWrites == 0);
	a.d.failRead = ~0u;
	assert(quiesce(a.d, a.s)); a.clean();
	Fixture b;
	b.d.failWrite = 3; b.d.failClear = true;
	assert(!b.start() && b.s.cleanup && !b.s.active && !b.s.fallbacks);
	b.d.failClear = false;
	assert(quiesce(b.d, b.s)); b.clean();
	Fixture c;
	c.d.errorOnArm = true;
	assert(!c.start() && c.s.lastReason == Reason::SourceError); c.clean();
	Fixture e;
	e.d.mmio[kDipCtl] |= kVscEnable;
	assert(!e.start() && e.s.lastReason == Reason::BlockedByOutput && e.d.log.empty());
	Fixture v;
	v.d.injectVrr = true;
	assert(!v.start() && v.s.lastReason == Reason::BlockedByVrr && !v.s.fallbacks); v.clean();
}

void dcAndBusGuard() {
	Fixture f;
	assert(f.start());
	auto &d = f.d; auto &s = f.s;
	const unsigned writes = d.auxWrites;
	d.stuckDc = true;
	assert(!quiesce(d, s) && s.cleanup && d.auxWrites == writes && s.dc == 6 && s.dcFault);
	assert(!busIdle(d));
	assert(s.lastReason == Reason::DcNotOff && (d.mmio[ctl2] & enabled));
	d.stuckDc = false;
	d.revert = d.dcReads + 5; // first posted reads say off, DMC then returns old policy
	d.stuckSource = true;
	assert(!quiesce(d, s) && !s.dc && d.auxWrites == writes);
	assert(s.lastReason == Reason::ReadbackFailed && dcOff(d));
	d.stuckSource = false;
	d.mmio[status2] = 8u << 28;
	d.elapsed = 0;
	assert(!quiesce(d, s, false, 2500) && d.elapsed == 2500 && s.exitTimeouts == 1);
	assert(d.auxWrites == writes && s.cleanup); // no PHY/AUX until both engines are idle
	assert(!busIdle(d));
	d.mmio[status2] = 0;
	assert(quiesce(d, s)); f.clean();
	assert(busIdle(d));
	assert(f.start() && !s.dc && s.dcFault);
	Fixture fail;
	fail.d.stuckDc = true;
	assert(fail.start() && fail.s.psr2Active && !fail.s.dc && fail.s.dcFailures == 1);
	assert(dcOff(fail.d));
	for (auto dc : {~0u, 1u << 30, 1u << 3}) {
		Fixture other;
		other.d.mmio[kDc] = dc;
		assert(!other.start() && other.d.log.empty() && other.s.lastReason == Reason::DcNotOff);
	}
	Fixture inherited;
	inherited.d.mmio[kDc] |= 2;
	inherited.d.mmio[ctl] |= enabled;
	inherited.d.dpcd[0x170] = 7;
	assert(quiesce(inherited.d, inherited.s, true));
	inherited.clean();
}

void transitions() {
	for (int i = 0; i < 5; ++i) {
		Fixture f;
		assert(f.start());
		auto &d = f.d;
		d.vrr = i == 0; d.arming = i == 1; d.pending = i == 2;
		d.mmio[0x60420] = i == 3 ? enabled : 0;
		d.mmio[0x6042c] = i == 4 ? 1u << 27 : 0;
		assert(f.start() && f.s.vrrBlocked); f.clean();
		d.vrr = d.arming = d.pending = false;
		d.mmio[0x60420] = d.mmio[0x6042c] = 0;
		assert(f.start() && f.s.psr2Active && f.s.dc == 6 && !f.s.vrrBlocked);
	}
	Fixture f;
	assert(f.start());
	Mode m = panel;
	m.blocked = true; // before blank, suspend, second pipe or teardown
	assert(f.start(m)); f.clean();
	m.dmcLoaded = false;
	assert(f.start(m)); f.clean();
	m.blocked = false;
	assert(f.start(m) && f.s.psr2Active && !f.s.dc && !strcmp(f.s.dcReason, "needs-dmc"));
	assert(quiesce(f.d, f.s));
	assert(f.start() && f.s.dc == 6); // after successful wake reload
	f.s.fault = true;
	assert(f.start() && f.s.lastReason == Reason::SourceError); f.clean();
}
} // namespace

int main() {
	gates();
	ladder();
	capabilityFallback();
	rollback();
	dcAndBusGuard();
	transitions();
	puts("display_power_test: PASS");
}

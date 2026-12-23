#pragma once
// One serialized power callback per device. No MMIO or PCI access from sysctl.
struct XeSleepDiag {
	struct Sample { uint64_t ticks; unsigned pm, valid, reg[8]; };
	struct Slot { unsigned sequence; Sample sample; } slot[2];
	static bool accessible(IOPCIDevice *pci, Sample &s) {
		s.ticks = mach_absolute_time();
		s.pm = 0xffff;
		uint8_t off = 0;
		if (!pci || !pci->findPCICapability(kIOPCIPowerManagementCapability, &off) || !off || off > 0xf8) return false;
		s.pm = pci->configRead16(off + 4);
		const auto cmd = pci->configRead16(kIOPCIConfigCommand);
		return !(s.pm & 3) && cmd != 0xffff && (cmd & kIOPCICommandMemorySpace);
	}
	bool copy(unsigned index, Sample &s, bool store) {
		auto &v = slot[index];
		unsigned seq = __atomic_load_n(&v.sequence, __ATOMIC_SEQ_CST);
		if (seq & 1) return false;
		if (store && !__atomic_compare_exchange_n(&v.sequence, &seq, seq + 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return false;
		transfer(v.sample.ticks, s.ticks, store);
		transfer(v.sample.pm, s.pm, store);
		transfer(v.sample.valid, s.valid, store);
		for (unsigned i = 0; i < 8; ++i) transfer(v.sample.reg[i], s.reg[i], store);
		if (store) __atomic_store_n(&v.sequence, seq + 2, __ATOMIC_SEQ_CST);
		return store || seq == __atomic_load_n(&v.sequence, __ATOMIC_SEQ_CST);
	}
	template<class T> static void transfer(T &shared, T &local, bool store) {
		if (store) __atomic_store_n(&shared, local, __ATOMIC_SEQ_CST);
		else local = __atomic_load_n(&shared, __ATOMIC_SEQ_CST);
	}
	int read(struct sysctl_req *req, const char *names) {
		for (unsigned i = 0; i < 2; ++i) {
			Sample s{};
			if (!copy(i, s, false)) return EAGAIN;
			char buf[384]; auto *r = s.reg;
			snprintf(buf, sizeof buf, "%s ticks=%llu pmcsr=%04x dstate=%d mmio=%u %s=%x,%x,%x,%x,%x,%x,%x,%x\n",
				i ? "wake" : "sleep", s.ticks, s.pm, !s.ticks || s.pm == 0xffff ? -1 : int(s.pm & 3), s.valid,
				names, r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7]);
			int err = SYSCTL_OUT(req, buf, strlen(buf) + i);
			if (err) return err;
		}
		return 0;
	}
};

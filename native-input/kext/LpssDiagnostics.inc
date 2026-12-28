// SPDX-License-Identifier: MIT
// Included in FLMHLpss. Build an immutable snapshot only on the work loop,
// never for a steady-state report. Skip MMIO until its window is accessible.
    flmh::MeteorLake::Probe probe{};
    unsigned pciCommand=0,pmcsrBefore=0,pmcsr=0,irqTotal=0,resetChecks=0,dwBefore=0;
    unsigned hostBefore=0,enableBefore=0;
    bool controllerReady=false,pinReady=false,attempted=false;
    flmh::Community73 resolved{};
    const char *failure="";
    void snapshot(const char *step) {
        auto *d=OSDictionary::withCapacity(40);
        if (!d) return;
        auto number=[&](const char *key,unsigned value) {
            if (auto *n=OSNumber::withNumber(value,32)) {
                d->setObject(key,n);
                n->release();
            }
        };
        auto string=[&](const char *key,const char *value) {
            if (auto *s=OSString::withCString(value)) {
                d->setObject(key,s);
                s->release();
            }
        };
        string("step",step);
        string("failure",failure);
        number("retries",retries);
        number("pci_command",pciCommand);
        number("pci_pmcsr_before",pmcsrBefore);
        number("pci_pmcsr",pmcsr);
        number("i2c_reset_before",probe.before);
        number("i2c_reset_after",probe.after);
        number("i2c_caps",probe.caps);
        number("i2c_comp_type",probe.type);
        number("i2c_clk_200",probe.clock);
        if (controllerReady) {
            auto io=regs(bar);
            number("i2c_ic_con",io.read(io.context,0));
            number("i2c_ic_status",io.read(io.context,0x70));
            auto g=regs(community);
            auto get=[&](unsigned r){return g.read(g.context,r);};
            number("gpio_rev",get(0));
            number("gpio_padbar",get(12));
            number("gpio_pad_own",get(0xc4));
            number("gpio_lock",get(0x120));
            number("gpio_lock_tx",get(0x124));
            number("gpio_hostsw",get(0x148));
            number("gpio_int_sts",get(0x208));
            number("gpio_int_en",get(0x218));
            if (pinReady) {
                number("gpio_dw0_before",dwBefore);
                number("gpio_hostsw_before",hostBefore);
                number("gpio_int_en_before",enableBefore);
                number("gpio_dw0_after",attempted ? session->gpio.padReadback() : dwBefore);
                number("gpio_locked_reuse",!resolved.unlocked && attempted &&
                       session->gpio.wasPrepared());
            }
        }
        const auto claimed=session ? session->power.irqClaimed() : 0;
        number("irq_total",irqTotal);
        number("reset_pending_checks",resetChecks);
        number("irq_claimed",claimed);
        number("irq_spurious",irqTotal+resetChecks-claimed);
        number("power_state",session ? unsigned(session->power.state()) : 0);
        number("hid_state",attempted ? unsigned(session->hid.state()) : 0);
        number("i2c_abort_src",attempted ? session->bus.abortSource() : 0);
        number("i2c_last_result",unsigned(attempted ? session->bus.lastResult() : flmh::Result::offline));
        const flmh::HidOverI2C::Descriptor empty{};
        const auto &desc=attempted ? session->hid.diagnostics() : empty;
        number("hid_desc_ok",desc.valid);
        number("reset_done",desc.resetDone);
        string("hid_wake_step",desc.step);
        char words[75];
        for (unsigned i=0;i<15;++i) {
            for (unsigned j=0;j<4;++j)
                words[5*i+j]="0123456789abcdef"[(desc.words[i]>>(12-4*j))&15];
            words[5*i+4]=(i==14 ? 0 : ' ');
        }
        string("hid_desc_words",words);
        setProperty("FLMHDiag",d);
        d->release();
    }

"""Check one normalized sleep interval or multi-round matrix. Never query or change the live machine."""

import argparse
import json
import math
import re
import sys
from pathlib import Path


def parse_sn740(line):
    if not isinstance(line, str):
        return None
    match = re.fullmatch(
        r"#(?P<cycle>[1-9][0-9]*) (?P<result>[^,]+), CTL1/2 vs post-write: "
        r"SleepAction (?P<sleep>[a-z_]+), WakeAction (?P<wake>[a-z_]+), "
        r"(?:preRestore (?P<pre_restore>[a-z_]+)"
        r"(?: EP (?P<ep_post>[0-9a-f]{8}/[0-9a-f]{8})->(?P<ep_pre>[0-9a-f]{8}/[0-9a-f]{8}))?, )?"
        r"restore: (?P<restore>.+)", line)
    return match.groupdict() if match else None


def parse_pme_status(line):
    if not isinstance(line, str):
        return None
    none_match = re.fullmatch(
        r"none of (?P<scanned>[0-9]+) bus-0 functions had PME_Status set at wake",
        line.strip(),
    )
    if none_match:
        return dict(scanned=int(none_match["scanned"]), count=0, sources=[])
    sources = []
    for part in line.split("; "):
        match = re.fullmatch(
            r"(?P<bdf>00:[0-9a-f]{2}\.[0-7]) (?P<pci_id>[0-9a-f]{4}:[0-9a-f]{4}) "
            r"\(PMCSR 0x(?P<wake>[0-9a-f]{4}) at wake, 0x(?P<sleep>[0-9a-f]{4}) at sleep: "
            r"D(?P<d_state>[0-3]), PME_En (?P<pme_en>[01])(?P<already>, already set at sleep)?\)",
            part.strip(),
        )
        if not match:
            return None
        sources.append(dict(
            bdf=match["bdf"],
            pci_id=match["pci_id"],
            pmcsr_wake=int(match["wake"], 16),
            pmcsr_sleep=int(match["sleep"], 16),
            d_state=int(match["d_state"]),
            pme_en=bool(int(match["pme_en"])),
            already_set_at_sleep=bool(match["already"]),
        ))
    return dict(scanned=None, count=len(sources), sources=sources) if sources else None


def parse_ec_replay(line):
    if not isinstance(line, str):
        return None
    match = re.fullmatch(
        r"#(?P<sleep>[1-9][0-9]*): (?P<methods>[0-9]+) methods, "
        r"(?P<failed>[0-9]+) failed(?P<incomplete>, drain incomplete)?",
        line.strip(),
    )
    if not match:
        return None
    return dict(
        sleep=int(match["sleep"]),
        methods=int(match["methods"]),
        failed=int(match["failed"]),
        drain_incomplete=bool(match["incomplete"]),
    )


def parse_tpm_crb(line):
    if not isinstance(line, str):
        return None
    text = line.strip()
    if text in ("no TPM2 table", "no TPM2 table: -s0ixtpmidle has nothing to do"):
        return dict(state="no_tpm2", ok=True)
    match = re.fullmatch(
        r"TPM2 table: control area 0x(?P<ctrl>[0-9a-f]+), start method (?P<sm>[0-9]+) "
        r"\((?P<sm_name>[^)]+)\): no CRB to release \(PTT off, or a discrete TPM\)",
        text,
    )
    if match:
        return dict(state="no_crb", control_area=int(match["ctrl"], 16),
                    start_method=int(match["sm"]), start_method_name=match["sm_name"], ok=True)
    match = re.fullmatch(
        r"TPM2 table: control area 0x(?P<ctrl>[0-9a-f]+), start method (?P<sm>[0-9]+) "
        r"\((?P<sm_name>[^)]+)\); not touched \(-s0ixtpmidle\)",
        text,
    )
    if match:
        return dict(state="untouched", control_area=int(match["ctrl"], 16),
                    start_method=int(match["sm"]), start_method_name=match["sm_name"], ok=True)
    match = re.fullmatch(
        r"start method (?P<sm>[0-9]+) \((?P<sm_name>[^)]+)\): not a CRB this flag handles",
        text,
    )
    if match:
        return dict(state="unsupported_method", start_method=int(match["sm"]),
                    start_method_name=match["sm_name"], ok=True)
    match = re.fullmatch(r"CRB page 0x(?P<page>[0-9a-f]+) not mappable", text)
    if match:
        return dict(state="unmappable", page=int(match["page"], 16), ok=False)
    match = re.fullmatch(
        r"-s0ixtpmidle at start: CRB 0x(?P<ctrl>[0-9a-f]+) \((?P<sm_name>[^)]+)\); "
        r"LOC_STATE 0x(?P<loc_b>[0-9a-f]+) -> 0x(?P<loc_a>[0-9a-f]+), "
        r"CTRL_STS 0x(?P<sts_b>[0-9a-f]+) -> 0x(?P<sts_a>[0-9a-f]+)"
        r"(?P<err> \(TPM error bit\))?; (?P<idle>[^,]+), (?P<loc>.+)",
        text,
    )
    if match:
        ok = (not match["err"] and "timed out" not in match["idle"]
              and "timed out" not in match["loc"])
        return dict(
            state="released" if ok else "error",
            control_area=int(match["ctrl"], 16),
            start_method_name=match["sm_name"],
            loc_before=int(match["loc_b"], 16),
            loc_after=int(match["loc_a"], 16),
            sts_before=int(match["sts_b"], 16),
            sts_after=int(match["sts_a"], 16),
            tpm_error=bool(match["err"]),
            idle_result=match["idle"],
            locality_result=match["loc"],
            ok=ok,
        )
    return None


def parse_ish_status(line):
    if not isinstance(line, str):
        return None
    text = line.strip()
    if not text:
        return None
    if "pending" in text.lower():
        return dict(state="pending", detail=text)
    if text.startswith("no unbound"):
        return dict(state="absent", detail=text)
    if re.fullmatch(r"00:1[23]\.0 config unreadable", text):
        return dict(state="error", bdf=text.split()[0], detail=text)
    match = re.fullmatch(
        r"(?P<bdf>00:1[23]\.0) (?P<pci_id>8086:[0-9a-f]{4}): "
        r"(?P<state>ready|not ready) \(-s0ixishpm, rid=0x(?P<rid>[0-9a-f]+), "
        r"FWSTS 0x(?P<fwsts>[0-9a-f]{8}), PMCSR 0x(?P<pmcsr>[0-9a-f]{4})\)",
        text,
    )
    if match:
        return dict(
            state="ready" if match["state"] == "ready" else "not_ready",
            bdf=match["bdf"],
            pci_id=match["pci_id"],
            reset_id=int(match["rid"], 16),
            fwsts=int(match["fwsts"], 16),
            pmcsr=int(match["pmcsr"], 16),
        )
    match = re.fullmatch(
        r"(?P<bdf>00:1[23]\.0) (?P<pci_id>8086:[0-9a-f]{4}): "
        r"ISHTP suspend ack=(?P<ack>[0-9]+), FWSTS 0x(?P<pre>[0-9a-f]{8})->0x(?P<post>[0-9a-f]{8}), "
        r"PMCSR D(?P<d_state>[0-3])\(0x(?P<pmcsr>[0-9a-f]{4})\)",
        text,
    )
    if match:
        return dict(
            state="suspended",
            bdf=match["bdf"],
            pci_id=match["pci_id"],
            ack_count=int(match["ack"]),
            fwsts_pre=int(match["pre"], 16),
            fwsts_post=int(match["post"], 16),
            d_state=int(match["d_state"]),
            pmcsr=int(match["pmcsr"], 16),
        )
    return None


def parse_sata_link_pm(line):
    if not isinstance(line, str):
        return None
    text = line.strip()
    if text in ("AHCI BAR5 not assigned", "AHCI registers not mappable"):
        return dict(state="unavailable", detail=text, ports=[])
    parts = text.split("; ")
    head = re.fullmatch(
        r"(?P<bdf>00:[0-9a-f]{2}\.[0-7]) (?P<pci_id>[0-9a-f]{4}:[0-9a-f]{4})"
        r"(?:: CAP 0x(?P<cap>[0-9a-f]{8}) \(SALP (?P<salp>yes|no)\), "
        r"CAP2 0x(?P<cap2>[0-9a-f]{8}) \(DevSleep (?P<devslp>yes|no), aggressive (?P<aggr>yes|no)\), "
        r"PI 0x(?P<pi>[0-9a-f]{2}))?",
        parts[0],
    )
    if not head:
        return None
    result = dict(
        state="ok",
        bdf=head["bdf"],
        pci_id=head["pci_id"],
        salp=(head["salp"] == "yes") if head["salp"] else None,
        devslp_supported=(head["devslp"] == "yes") if head["devslp"] else None,
        aggressive_devslp=(head["aggr"] == "yes") if head["aggr"] else None,
        ports=[],
        wake_controller=None,
    )
    for part in parts[1:]:
        pm = re.match(r"port (?P<port>[0-7]): (?P<body>.+)", part)
        if pm:
            body = pm["body"]
            snaps = {}
            for when, key in (
                ("sleep", "sleep_ipm"),
                ("halt", "halt_ipm"),
                (r"wake \(before I/O\)", "wake_ipm"),
                ("awake", "awake_ipm"),
            ):
                m = re.search(rf"{when} (?P<ipm>no device|active|Partial|Slumber|DevSleep|\?) \(SSTS 0x(?P<ssts>[0-9a-f]+)\)", body)
                if m:
                    snaps[key] = m["ipm"]
            ctrl = re.search(
                r"PxCMD ALPE (?P<alpe>[01]) ASP (?P<asp>[01]), "
                r"PxSCTL IPM-disallowed 0x(?P<dis>[0-9a-f]+), "
                r"PxDEVSLP 0x(?P<dv>[0-9a-f]{8}) \(DSP (?P<dsp>[01]), ADSE (?P<adse>[01]), "
                r"DITO (?P<dito>[0-9]+) ms x \(DM (?P<dm>[0-9]+) \+ 1\) = (?P<eff>[0-9]+) ms idle, "
                r"MDAT (?P<mdat>[0-9]+)\)",
                body,
            )
            if not ctrl:
                return None
            result["ports"].append(dict(
                port=int(pm["port"]),
                **snaps,
                alpe=bool(int(ctrl["alpe"])),
                asp=bool(int(ctrl["asp"])),
                dsp=bool(int(ctrl["dsp"])),
                adse=bool(int(ctrl["adse"])),
                effective_dito_ms=int(ctrl["eff"]),
            ))
            continue
        wm = re.match(
            r"controller at wake \(before I/O\): D(?P<d_state>[0-3]) "
            r"\(PMCSR 0x(?P<pmcsr>[0-9a-f]{4})\), Command 0x(?P<cmd>[0-9a-f]{4}) "
            r"\(memory decoding (?P<dec>on|off)\), CAP 0x(?P<cap>[0-9a-f]{8}), "
            r"BAR5 0x(?P<bar5>[0-9a-f]{8})",
            part,
        )
        if wm:
            result["wake_controller"] = dict(
                d_state=int(wm["d_state"]),
                pmcsr=int(wm["pmcsr"], 16),
                command=int(wm["cmd"], 16),
                memory_decoding=(wm["dec"] == "on"),
                bar5=int(wm["bar5"], 16),
                bar5_reset=("BAR5 reset" in part),
                regs_all_ones=("read all-ones" in part),
            )
            continue
        return None
    return result


def parse_sata_devslp_exit(line):
    if not isinstance(line, str):
        return None
    entries = []
    for part in line.strip().split("; "):
        match = re.fullmatch(
            r"port (?P<port>[0-7]): (?P<status>left DevSleep|"
            r"not woken here \(BAR5 reset\), left to the driver|"
            r"link not back after 500 ms, left to the driver) "
            r"\(SSTS 0x(?P<ssts>[0-9a-f]+)\)(?: in (?P<us>[0-9]+) us)?",
            part,
        )
        if not match:
            return None
        ok = match["status"] == "left DevSleep" and match["us"] is not None
        entries.append(dict(
            port=int(match["port"]),
            ok=ok,
            status=match["status"],
            ssts=int(match["ssts"], 16),
            exit_us=int(match["us"]) if match["us"] is not None else None,
        ))
    return entries if entries else None


def sn740_verified(record, cycle):
    sample = parse_sn740(record.get("last_sleep"))
    if (not sample or record.get("sn740_ctl", sample) != sample
            or sample["cycle"] != str(cycle) or sample["result"] != "D0 verified"
            or sample["restore"] != "D0 restored"):
        return False
    if sample["pre_restore"] is None:
        return sample["sleep"] == sample["wake"] == "same"
    # A later D0 match cannot fill either missing Action sample.
    return (sample["sleep"] == sample["wake"] == sample["pre_restore"] == "unchanged"
            and sample["ep_post"] is not None and sample["ep_post"] == sample["ep_pre"]
            and "ffffffff" not in sample["ep_post"].split("/"))


def interval_matches(record):
    window = record.get("interval")
    disk = record.get("sn740")
    states = record.get("c_state_percent")
    if not all(isinstance(obj, dict) for obj in (window, disk, states)):
        return False
    start, end, seconds = (window.get(k) for k in ("sleep_epoch", "wake_epoch", "seconds"))
    us = record.get("residency_us")
    return (disk.get("pci") == "15b7:5017"
            and type(window.get("sleep_count")) is int and window["sleep_count"] == record.get("cycle")
            and type(window.get("darkwakes")) is int and window["darkwakes"] == record.get("darkwakes")
            and all(window.get(k) is record.get(k) for k in ("clamshell_sleep", "lid_open_wake"))
            and all(type(v) in (int, float) and 0 < v < 2**53 for v in (start, end, seconds))
            and end - start == seconds and type(us) is int and 0 < us <= seconds * 1000000
            and us / (seconds * 10000) == record.get("slp_s0_pct")
            and type(states.get("PC10")) in (int, float) and states["PC10"] == record.get("pc10_pct"))


def tile_matches(data, cycle, pct):
    if (not isinstance(data, dict) or data.get("valid") is not True
            or type(data.get("generation")) is not int or data["generation"] != cycle):
        return False
    ticks = []
    for phase in ("sleep", "wake"):
        side = data.get(phase)
        if not isinstance(side, dict):
            return False
        enable, value = side.get("enable"), side.get("s0i2_1_ticks")
        if (type(enable) is not int or not 0 <= enable < 0xffffffff or not enable & 2
                or type(value) is not int or not 0 <= value <= 0xffffffff):
            return False
        ticks.append(value)
    # Mirror publishTile's unsigned wrap, half-microsecond units and integer division.
    delta = (ticks[1] - ticks[0]) & 0xffffffff
    span = data.get("span_us")
    return (type(span) is int and 0 < span < (61 << 31) and delta * 61 <= span * 2
            and type(data.get("s0i2_1_delta")) is int and data["s0i2_1_delta"] == delta
            and type(data.get("s0i2_1_half_us")) is int and data["s0i2_1_half_us"] == delta * 61
            and pct == delta * 61 * 50 // span)


def rtc_wake_observed(record):
    if record.get("rtc_wake") is True:
        return True
    for text in (
        record.get("wake_source"),
        (record.get("interval") or {}).get("wake_reason")
        if isinstance(record.get("interval"), dict) else None,
    ):
        if isinstance(text, str) and re.search(r"\brtc\b|rtc_sts", text, re.I):
            return True
    return False


def _sata_valid(sata):
    if not isinstance(sata, dict):
        return False
    link_pm = sata.get("link_pm")
    if link_pm is not None:
        parsed = parse_sata_link_pm(link_pm)
        if parsed is None or sata.get("parsed_link_pm", parsed) != parsed:
            return False
    devslp_exit = sata.get("devslp_exit")
    if devslp_exit is not None:
        parsed = parse_sata_devslp_exit(devslp_exit)
        if (parsed is None or sata.get("parsed_devslp_exit", parsed) != parsed
                or not all(item["ok"] for item in parsed)):
            return False
    return True


def check(record, *, wake_mode="clamshell"):
    if not isinstance(record, dict):
        raise ValueError("expected a single cycle object")
    if wake_mode not in ("clamshell", "rtc"):
        raise ValueError(f"unsupported wake_mode: {wake_mode}")
    issues = []
    root = record.get("root_domain", {})
    if not isinstance(root, dict):
        issues.append("root_domain")
        root = {}
    for obj, key in ((record, "sleep_disabled"), (root, "SleepDisabled")):
        if key in obj and (type(obj[key]) not in (bool, int) or obj[key] != 0):
            issues.append(key)
    hib = record.get("hibernation_resume")
    if hib is not None and hib is not False:
        issues.append("hibernation_resume")
    # Legacy hand-written records have only the fields in example.json.
    automatic = any(key in record for key in (
        "automatic", "sn740_ctl", "interval_valid", "interval", "soc_m", "ioe_p", "sn740", "residency_us",
        "last_lpm", "c_state_percent", "halt_c_state_percent", "halt_pc10_pct", "halt_pc2_pct",
        "pci_d_states", "blocker_report", "halt_blockers", "pipe_a_power", "backlight",
        "sleep_disabled", "root_domain"))
    if automatic:
        if record.get("interval_valid") is not True or not interval_matches(record):
            issues.append("interval_valid")
        if "sleep_disabled" not in record:
            issues.append("sleep_disabled")
        for tile in ("soc_m", "ioe_p"):
            data = record.get(tile)
            if not tile_matches(data, record.get("cycle"), record.get(tile + "_s0i2_1_pct")):
                issues.append(tile)
    for key in ("pc10_pct", "slp_s0_pct", "soc_m_s0i2_1_pct", "ioe_p_s0i2_1_pct"):
        value = record.get(key)
        if type(value) not in (int, float) or not 0 < value <= 100:
            issues.append(key)
    if type(record.get("darkwakes")) is not int or record["darkwakes"] != 0:
        issues.append("darkwakes")
    cycle = record.get("cycle")
    if type(cycle) is not int or cycle < 1 or not sn740_verified(record, cycle):
        issues.append("SN740 D0 / cycle")
    if wake_mode == "clamshell":
        for key in ("clamshell_sleep", "lid_open_wake"):
            if record.get(key) is not True:
                issues.append(key)
    elif not rtc_wake_observed(record):
        issues.append("rtc_wake")
    # S0ixStandby 0.11.3 diagnostic properties (checked when present).
    pme_line = record.get("pme_status_at_wake")
    if pme_line is not None:
        parsed_pme = parse_pme_status(pme_line)
        if parsed_pme is None or record.get("pme_wake_sources", parsed_pme) != parsed_pme:
            issues.append("pme_status_at_wake")
    ec_line = record.get("ec_replay_result")
    if ec_line is not None:
        parsed_ec = parse_ec_replay(ec_line)
        if (parsed_ec is None or record.get("ec_replay", parsed_ec) != parsed_ec
                or parsed_ec["failed"] != 0 or parsed_ec["drain_incomplete"]):
            issues.append("ec_replay_result")
    tpm_line = record.get("tpm_crb")
    if tpm_line is not None:
        parsed_tpm = parse_tpm_crb(tpm_line)
        if (parsed_tpm is None or record.get("tpm_status", parsed_tpm) != parsed_tpm
                or not parsed_tpm["ok"]):
            issues.append("tpm_crb")
    if record.get("sata") is not None and not _sata_valid(record["sata"]):
        issues.append("sata")
    return issues


def _valid_number(value):
    return type(value) in (int, float) and math.isfinite(value)


def _avg(values):
    nums = [v for v in values if _valid_number(v)]
    return round(sum(nums) / len(nums), 3) if nums else None


def _min(values):
    nums = [v for v in values if _valid_number(v)]
    return min(nums) if nums else None


def summarize_matrix(matrix):
    cycles = matrix.get("cycles") if isinstance(matrix, dict) and isinstance(matrix.get("cycles"), list) else []
    wake_mode = matrix.get("wake_mode", "clamshell") if isinstance(matrix, dict) else "clamshell"
    darkwakes = [c.get("darkwakes") for c in cycles if isinstance(c, dict)]
    total_darkwakes = (sum(darkwakes) if cycles and all(type(d) is int and d >= 0 for d in darkwakes)
                       else None)
    durations = [
        c["interval"]["seconds"]
        for c in cycles
        if isinstance(c, dict) and isinstance(c.get("interval"), dict)
        and _valid_number(c["interval"].get("seconds"))
    ]
    pme_events = []
    ec_failures = 0
    hib_resumes = 0
    sata_devslp_ok = 0
    sata_devslp_fail = 0
    for c in cycles:
        if not isinstance(c, dict):
            continue
        if c.get("hibernation_resume") is True:
            hib_resumes += 1
        pme = parse_pme_status(c.get("pme_status_at_wake"))
        if pme and pme["sources"]:
            pme_events.append(dict(cycle=c.get("cycle"), sources=pme["sources"]))
        ec = parse_ec_replay(c.get("ec_replay_result"))
        if ec and (ec["failed"] > 0 or ec["drain_incomplete"]):
            ec_failures += 1
        sata = c.get("sata")
        if isinstance(sata, dict) and sata.get("devslp_exit") is not None:
            exits = parse_sata_devslp_exit(sata["devslp_exit"]) or []
            for item in exits:
                if item["ok"]:
                    sata_devslp_ok += 1
                else:
                    sata_devslp_fail += 1
    return dict(
        label=matrix.get("label") if isinstance(matrix, dict) else None,
        kext_version=matrix.get("kext_version") if isinstance(matrix, dict) else None,
        wake_mode=wake_mode,
        expected_cycles=matrix.get("expected_cycles") if isinstance(matrix, dict) else None,
        total_cycles=len(cycles),
        total_sleep_seconds=sum(durations) if durations else None,
        total_darkwakes=total_darkwakes,
        avg_pc10_pct=_avg([c.get("pc10_pct") for c in cycles if isinstance(c, dict)]),
        min_pc10_pct=_min([c.get("pc10_pct") for c in cycles if isinstance(c, dict)]),
        avg_slp_s0_pct=_avg([c.get("slp_s0_pct") for c in cycles if isinstance(c, dict)]),
        min_slp_s0_pct=_min([c.get("slp_s0_pct") for c in cycles if isinstance(c, dict)]),
        avg_soc_m_s0i2_1_pct=_avg([c.get("soc_m_s0i2_1_pct") for c in cycles if isinstance(c, dict)]),
        avg_ioe_p_s0i2_1_pct=_avg([c.get("ioe_p_s0i2_1_pct") for c in cycles if isinstance(c, dict)]),
        hibernation_resumes=hib_resumes,
        ec_replay_failures=ec_failures,
        pme_wake_events=pme_events,
        sata_devslp_ok=sata_devslp_ok,
        sata_devslp_fail=sata_devslp_fail,
    )


def check_matrix(matrix, *, expected_version=None):
    if not isinstance(matrix, dict):
        raise ValueError("expected a matrix object")
    missing_or_failed = []
    wake_mode = matrix.get("wake_mode", "clamshell")
    if wake_mode not in ("clamshell", "rtc"):
        missing_or_failed.append("wake_mode")
        wake_mode = "clamshell"
    version = matrix.get("kext_version")
    if version is not None:
        if not isinstance(version, str) or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
            missing_or_failed.append("kext_version")
        elif expected_version is not None and version != expected_version:
            missing_or_failed.append("kext_version")
    elif expected_version is not None:
        missing_or_failed.append("kext_version")
    expected_cycles = matrix.get("expected_cycles")
    if expected_cycles is not None and (type(expected_cycles) is not int or expected_cycles < 1):
        missing_or_failed.append("expected_cycles")
        expected_cycles = None
    min_duration = matrix.get("min_duration_seconds", 60)
    if type(min_duration) not in (int, float) or not math.isfinite(min_duration) or min_duration < 0:
        missing_or_failed.append("min_duration_seconds")
        min_duration = 60
    forbid_new_pme = matrix.get("forbid_new_pme", False)
    if type(forbid_new_pme) is not bool:
        missing_or_failed.append("forbid_new_pme")
        forbid_new_pme = False
    cycles = matrix.get("cycles")
    if not isinstance(cycles, list) or not cycles:
        missing_or_failed.append("cycles")
        cycles = []
    elif expected_cycles is not None and len(cycles) < expected_cycles:
        missing_or_failed.append("expected_cycles")

    cycle_issues = []
    prev_cycle = None
    prev_wake_epoch = None
    passed_cycles = 0
    for idx, record in enumerate(cycles):
        if not isinstance(record, dict):
            cycle_issues.append(dict(index=idx, cycle=None, issues=["not_an_object"]))
            continue
        issues = check(record, wake_mode=wake_mode)
        cnum = record.get("cycle")
        if type(cnum) is int and prev_cycle is not None and cnum <= prev_cycle:
            issues.append("cycle_order")
        if type(cnum) is int:
            prev_cycle = cnum
        window = record.get("interval")
        if isinstance(window, dict):
            start, end, secs = window.get("sleep_epoch"), window.get("wake_epoch"), window.get("seconds")
            if _valid_number(secs) and secs < min_duration:
                issues.append("min_duration")
            if _valid_number(start) and prev_wake_epoch is not None and start < prev_wake_epoch:
                issues.append("interval_overlap")
            if _valid_number(end):
                prev_wake_epoch = end
        if forbid_new_pme and record.get("pme_status_at_wake") is not None:
            parsed_pme = parse_pme_status(record["pme_status_at_wake"])
            if parsed_pme and any(not s["already_set_at_sleep"] for s in parsed_pme["sources"]):
                issues.append("unexpected_pme_wake")
        if issues:
            cycle_issues.append(dict(index=idx, cycle=cnum, issues=issues))
        else:
            passed_cycles += 1

    summary = summarize_matrix(matrix)
    summary["passed_cycles"] = passed_cycles
    summary["failed_cycles"] = len(cycles) - passed_cycles
    passed = not missing_or_failed and not cycle_issues
    return dict(
        passed=passed,
        wake_mode=wake_mode,
        missing_or_failed=missing_or_failed,
        cycle_issues=cycle_issues,
        summary=summary,
    )


def compare_matrices(run_a, run_b):
    if not isinstance(run_a, dict) or not isinstance(run_b, dict):
        raise ValueError("expected two matrix objects")
    sum_a = summarize_matrix(run_a)
    sum_b = summarize_matrix(run_b)
    args_a = set((run_a.get("boot_args") or "").split())
    args_b = set((run_b.get("boot_args") or "").split())

    def delta(key):
        va, vb = sum_a.get(key), sum_b.get(key)
        if _valid_number(va) and _valid_number(vb):
            return round(vb - va, 3)
        return None

    return dict(
        a=dict(label=sum_a["label"], kext_version=sum_a["kext_version"],
               cycles=sum_a["total_cycles"], avg_slp_s0_pct=sum_a["avg_slp_s0_pct"],
               avg_pc10_pct=sum_a["avg_pc10_pct"],
               avg_soc_m_s0i2_1_pct=sum_a["avg_soc_m_s0i2_1_pct"],
               avg_ioe_p_s0i2_1_pct=sum_a["avg_ioe_p_s0i2_1_pct"],
               total_darkwakes=sum_a["total_darkwakes"]),
        b=dict(label=sum_b["label"], kext_version=sum_b["kext_version"],
               cycles=sum_b["total_cycles"], avg_slp_s0_pct=sum_b["avg_slp_s0_pct"],
               avg_pc10_pct=sum_b["avg_pc10_pct"],
               avg_soc_m_s0i2_1_pct=sum_b["avg_soc_m_s0i2_1_pct"],
               avg_ioe_p_s0i2_1_pct=sum_b["avg_ioe_p_s0i2_1_pct"],
               total_darkwakes=sum_b["total_darkwakes"]),
        deltas=dict(
            avg_slp_s0_pct=delta("avg_slp_s0_pct"),
            avg_pc10_pct=delta("avg_pc10_pct"),
            avg_soc_m_s0i2_1_pct=delta("avg_soc_m_s0i2_1_pct"),
            avg_ioe_p_s0i2_1_pct=delta("avg_ioe_p_s0i2_1_pct"),
            total_darkwakes=delta("total_darkwakes"),
        ),
        boot_args_only_in_a=sorted(args_a - args_b),
        boot_args_only_in_b=sorted(args_b - args_a),
    )


def _no_duplicates(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate key: {key}")
        obj[key] = value
    return obj


def load_record(text):
    return json.loads(text, object_pairs_hook=_no_duplicates)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path, nargs="?", help="defaults to stdin")
    parser.add_argument("--matrix", action="store_true", help="validate a multi-round sleep matrix JSON")
    parser.add_argument("--wake-mode", choices=("clamshell", "rtc"), default="clamshell",
                        help="wake mode for single-cycle validation")
    parser.add_argument("--expected-version", help="require exact S0ixStandby version in --matrix mode")
    parser.add_argument("--compare", type=Path, nargs=2, metavar=("RUN_A", "RUN_B"),
                        help="compare two saved matrix JSON files")
    args = parser.parse_args()
    try:
        if args.compare:
            a = load_record(args.compare[0].read_text())
            b = load_record(args.compare[1].read_text())
            print(json.dumps(compare_matrices(a, b), allow_nan=False))
            raise SystemExit(0)
        data = load_record(args.record.read_text() if args.record else sys.stdin.read())
        if args.matrix:
            report = check_matrix(data, expected_version=args.expected_version)
            print(json.dumps(report, allow_nan=False))
            raise SystemExit(0 if report["passed"] else 1)
        issues = check(data, wake_mode=args.wake_mode)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps({"missing_or_failed": issues}))
    raise SystemExit(bool(issues))

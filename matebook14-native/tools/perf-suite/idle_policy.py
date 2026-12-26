"""Darwin process wake counters and opt-in, identity-checked taskpolicy transactions."""
from __future__ import annotations

import ctypes as ct
from dataclasses import asdict, dataclass
import errno
import fcntl
import json
import os
from pathlib import Path
import stat
import subprocess
import tempfile

# XNU proc_info_private.h. Only an external Darwin BG request can be undone
# by another process. Never take ownership of a pre-existing background flag.
DARWIN_BG, EXT_BG, APPLICATION = 0x8000, 0x10000, 0x1000000
SYSTEM, EXITING = 1, 4
INELIGIBLE = SYSTEM | EXITING | DARWIN_BG | EXT_BG | APPLICATION
PROTECTED = frozenset("""
    kernel_task launchd windowserver coreaudiod loginwindow securityd opendirectoryd
    notifyd powerd bluetoothd hidd watchdogd runningboardd taskgated syspolicyd
    airportd configd diskarbitrationd systemstats mds logd tccd amfid trustd
    distnoted dock finder systemuiserver controlcenter taskpolicy terminal
    bash zsh sh python python3 node ruby perl
""".split())


class BsdInfo(ct.Structure):
    """Darwin PROC_PIDTBSDINFO from sys/proc_info.h, including both start fields."""
    _fields_ = [(name, ct.c_uint32) for name in (
        "flags status xstatus pid ppid uid gid ruid rgid svuid svgid rfu".split()
    )] + [("comm", ct.c_char * 16), ("name", ct.c_char * 32),
          ("pad", ct.c_uint32 * 6), ("sec", ct.c_uint64), ("usec", ct.c_uint64)]


class Usage(ct.Structure):
    """Darwin RUSAGE_INFO_V0 from sys/resource.h."""
    _fields_ = [("uuid", ct.c_ubyte * 16)] + [(name, ct.c_uint64) for name in (
        "user system pkg intr pageins wired resident physical start exit".split()
    )]


@dataclass(frozen=True)
class Identity:
    pid: int
    uid: int
    start_us: int
    path: str


class Darwin:
    def __init__(self):
        self.uid = os.getuid()
        self.lib = ct.CDLL("/usr/lib/libproc.dylib", use_errno=True)
        self.lib.proc_pidinfo.argtypes = [ct.c_int, ct.c_int, ct.c_uint64, ct.c_void_p, ct.c_int]
        self.lib.proc_pidpath.argtypes = [ct.c_int, ct.c_void_p, ct.c_uint32]
        self.lib.proc_listallpids.argtypes = [ct.c_void_p, ct.c_int]
        self.lib.proc_pid_rusage.argtypes = [ct.c_int, ct.c_int, ct.c_void_p]

    def pids(self):
        count = self.lib.proc_listallpids(None, 0)
        if count <= 0:
            raise OSError("cannot enumerate processes")
        buf = (ct.c_int * (count + 128))()
        n = self.lib.proc_listallpids(buf, ct.sizeof(buf))
        if n <= 0 or n >= len(buf):
            raise OSError("incomplete process list")
        return [pid for pid in buf[:n] if pid > 1]

    def bsd(self, pid):
        info = BsdInfo()
        ct.set_errno(0)
        n = self.lib.proc_pidinfo(pid, 3, 0, ct.byref(info), ct.sizeof(info))
        if n == ct.sizeof(info) and info.pid == pid:
            return info
        if ct.get_errno() in (errno.ESRCH, errno.ENOENT):
            return None
        raise OSError(ct.get_errno(), f"cannot identify pid {pid}")

    def inspect(self, pid):
        info = self.bsd(pid)
        if info is None:
            return None
        if (info.uid != self.uid or info.ruid != self.uid or info.svuid != self.uid or
                info.flags & (SYSTEM | EXITING)):
            return None
        path = ct.create_string_buffer(4096)
        if self.lib.proc_pidpath(pid, path, len(path)) <= 0:
            if ct.get_errno() in (errno.ESRCH, errno.ENOENT):
                return None
            raise OSError(f"cannot resolve pid {pid}")
        if not info.sec or info.usec >= 1000000:
            raise OSError(f"no process start time for pid {pid}")
        identity = Identity(pid, info.uid, info.sec * 1000000 + info.usec, os.fsdecode(path.value))
        return identity, info.flags

    def wakeups(self):
        # Rusage counters are available without powermetrics privileges. Keep
        # start times in the join key so PID reuse never produces a delta.
        result = {}
        for pid in self.pids():
            if pid == os.getpid():
                continue
            try:
                info = self.bsd(pid)
            except OSError:
                continue
            if info is None or info.uid != self.uid:
                continue
            usage = Usage()
            if self.lib.proc_pid_rusage(pid, 0, ct.byref(usage)) or not usage.start or usage.exit:
                continue
            name = os.fsdecode(info.name or info.comm)
            result[pid, usage.start, name] = usage.intr, usage.pkg
        return result

    @staticmethod
    def change(pid, background):
        subprocess.run(["/usr/sbin/taskpolicy", "-b" if background else "-B", "-p", str(pid)],
                       check=True, capture_output=True, timeout=5)


def wake_rates(before, after, seconds):
    rates = []
    for key in before.keys() & after.keys():
        intr, pkg = (b - a for a, b in zip(before[key], after[key]))
        if intr < 0 or pkg < 0 or not (intr or pkg) or seconds <= 0:
            continue
        rates.append(dict(pid=key[0], name=key[2], intr_s=round(intr / seconds, 2),
                          pkg_s=round(pkg / seconds, 2)))
    return sorted(rates, key=lambda r: (-r["pkg_s"], -r["intr_s"], r["pid"]))[:10]


def permitted(path):
    p = Path(path)
    if not p.is_absolute() or str(p) != path or ".." in p.parts:
        return False
    name = p.name.casefold()
    if name in PROTECTED or name.startswith(("com.apple.", "python3.")):
        return False
    # No system executables, Apple agents, generic interpreters or shell globs.
    if any(c in path for c in "*?[]\r\n") or any(part.casefold().startswith("com.apple.") for part in p.parts):
        return False
    return any(root in p.parents for root in (
        Path.home(), Path("/Applications"), Path("/opt/homebrew"), Path("/usr/local"),
    ))


class Policy:
    """Serialize one private, recoverable set of external Darwin BG changes."""
    def __init__(self, os_api, directory, boot):
        self.api = os_api
        self.directory = Path(directory)
        self.file = self.directory / "policy.json"
        self.boot = boot
        self.entries = []

    def __enter__(self):
        self.entries.clear()
        if not self.boot or self.api.uid <= 0 or os.getuid() != os.geteuid():
            raise PermissionError("policy needs a non-root session with a known boot ID")
        self.directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        st = self.directory.lstat()
        if not stat.S_ISDIR(st.st_mode) or st.st_uid != self.api.uid or st.st_mode & 0o077:
            raise PermissionError("state directory must be private and owned by the current user")
        self.fd = os.open(self.directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.load()
        except BaseException:
            os.close(self.fd)
            raise
        return self

    def __exit__(self, *_):
        os.close(self.fd)

    def load(self):
        try:
            fd = os.open(self.file, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        except FileNotFoundError:
            return
        with os.fdopen(fd, encoding="utf-8") as f:
            st = os.fstat(fd)
            if (not stat.S_ISREG(st.st_mode) or st.st_uid != self.api.uid or st.st_nlink != 1
                    or st.st_mode & 0o077 or st.st_size > 1024 * 1024):
                raise PermissionError("unsafe state file")
            data = json.load(f)
        if (not isinstance(data, dict) or data.get("version") != 1 or data.get("uid") != self.api.uid
                or not isinstance(data.get("entries"), list) or not isinstance(data.get("boot"), str)):
            raise ValueError("invalid policy journal")
        if data["boot"] != self.boot:
            # An old boot can have no surviving processes. Do not issue -B.
            self.file.unlink()
            return
        for item in data["entries"]:
            if not isinstance(item, dict) or item.keys() != {"pid", "uid", "path", "start_us"}:
                raise ValueError("invalid process in journal")
            ident = Identity(**item)
            if (type(ident.pid) is not int or not 1 < ident.pid < 2**31 or ident.uid != self.api.uid
                    or type(ident.start_us) is not int or ident.start_us <= 0
                    or not isinstance(ident.path, str) or not permitted(ident.path)):
                raise ValueError("protected process in journal")
            self.entries.append(ident)

    def save(self):
        if not self.entries:
            self.file.unlink(missing_ok=True)
            return
        tmp = tempfile.NamedTemporaryFile(mode="w", dir=self.directory, delete=False, encoding="utf-8")
        try:
            with tmp:
                json.dump(dict(version=1, uid=self.api.uid, boot=self.boot,
                               entries=[asdict(p) for p in self.entries]), tmp)
                tmp.flush()
                os.fsync(tmp.fileno())
            os.replace(tmp.name, self.file)
        finally:
            Path(tmp.name).unlink(missing_ok=True)

    def targets(self, allow, pids):
        if not allow or not all(permitted(path) for path in allow):
            raise ValueError("use --allow with an exact, non-system executable path")
        if any(type(pid) is not int or not 1 < pid < 2**31 for pid in pids):
            raise ValueError("invalid target PID")
        found = []
        for pid in sorted(set(pids or self.api.pids())):
            if not 1 < pid < 2**31 or pid in (os.getpid(), os.getppid()):
                continue
            try:
                row = self.api.inspect(pid)
            except OSError:
                continue
            if row is None:
                continue
            ident, flags = row
            if ident.pid != pid or ident.uid != self.api.uid or ident.path not in allow or flags & INELIGIBLE:
                continue
            found.append(ident)
        return found

    def clamp(self, allow, pids):
        if self.entries:
            raise RuntimeError("a previous clamp is pending, use --restore first")
        targets = self.targets(allow, pids)
        if not targets:
            raise RuntimeError("no eligible helper matched the allowlist and PID filters")
        try:
            for ident in targets:
                self.entries.append(ident)
                self.save()  # crash recovery before each mutation
                current = self.api.inspect(ident.pid)
                if not current or current[0] != ident or current[1] & INELIGIBLE:
                    self.entries.pop()
                    self.save()
                    raise RuntimeError(f"pid {ident.pid} changed before clamp")
                self.api.change(ident.pid, True)
                current = self.api.inspect(ident.pid)
                if not current or current[0] != ident or not current[1] & EXT_BG:
                    raise RuntimeError(f"cannot verify clamp of pid {ident.pid}")
        except BaseException:
            self.restore()
            raise
        return [p.pid for p in targets]

    def verified(self):
        for ident in self.entries:
            row = self.api.inspect(ident.pid)
            if not row or row[0] != ident or not row[1] & EXT_BG:
                return False
        return bool(self.entries)

    def restore(self):
        restored, expired, failed = [], [], []
        for ident in reversed(self.entries[:]):
            try:
                row = self.api.inspect(ident.pid)
                if row and row[0] == ident and row[1] & EXT_BG and not row[1] & (SYSTEM | EXITING):
                    self.api.change(ident.pid, False)
                    check = self.api.inspect(ident.pid)
                    if check and check[0] == ident and check[1] & EXT_BG:
                        raise RuntimeError("external background flag still set")
                    restored.append(ident.pid)
                else:
                    expired.append(ident.pid)
            except (OSError, RuntimeError, subprocess.SubprocessError):
                failed.append(ident.pid)
                continue
            self.entries.remove(ident)
            self.save()
        if failed:
            raise RuntimeError(f"retry --restore for PIDs {failed}, journal retained")
        return dict(restored=restored, expired=expired)

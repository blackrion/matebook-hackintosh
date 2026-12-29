# SPDX-License-Identifier: MIT
"""Compile each host translation unit once per flag set, then link and test."""
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import os
import subprocess
import sys

jobs, cc, cxx, mode, work = sys.argv[1:]
cache = [] if os.environ.get("CCACHE_DISABLE") == "1" else ["ccache"]
flags = ["-arch", "x86_64", "-Wall", "-Wextra", "-Werror", "-O2"]
live = ["-DXE_ALLOW_LIVE_HW_START=1"]
asan = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
tsan = ["-fsanitize=thread"]
core = sorted(str(p) for root in ("XeGraphics", "XeFramebuffer")
              for folder in ("core", "hw") for p in (Path(root)/folder).glob("*.cpp"))
dual = ["XeFramebuffer/core/" + name + ".cpp" for name in ("Display", "DualDisplay", "FbCounters")]
firmware = [os.environ["XE_GUC_CSS"]] if os.environ.get("XE_GUC_CSS") else []
panel = [os.environ["XE_PANEL_EDID"]] if os.environ.get("XE_PANEL_EDID") else []
objects = {}
tests = []


def obj(src, opts):
    compiler, std = (cc, "c11") if src.endswith(".c") else (cxx, "c++17")
    key = (src, *opts)
    if key not in objects:
        out = f"{work}/{len(objects)}-{Path(src).stem}.o"
        objects[key] = (out, cache + [compiler, *flags, "-std="+std, *opts, "-c", src, "-o", out])
    return objects[key][0]


def test(name, sources, opts, suffix, args=(), leak=None, io=False):
    c = name in ("ioaccel", "texture_transfer")
    if name=="m1":
        sources=[*sources,"XeMTLDriver/Native.c","XeMTLDriver/IOAccel.c"]
    paths = [obj("tests/"+name+(".c" if c else ".cpp"), opts)]
    paths.extend(obj(src, opts) for src in sources)
    if io:
        paths.extend([obj("XeMTLDriver/IOAccel.c", asan), "-framework", "IOKit"])
    if name=="m1":
        paths.extend(["-framework","IOKit"])
    binary = f"build/{name}-{suffix}"
    link = [cc if c else cxx, *flags, *opts, *paths, "-o", binary]
    tests.append((link, [binary, *args], leak))


if mode in ("full", "fast"):
    suites = "counters core power sync hardware lifecycle connections transactions callbacks bringup display aux"
    for suite in suites.split():
        args = firmware if suite == "bringup" else panel if suite in ("display", "aux") else []
        test(suite, core, live + asan + ["-fno-omit-frame-pointer"], "tests", args, io=True)
    test("ioaccel", [], asan, "tests", io=True)
    test("texture_transfer", [], asan, "tests")
if mode in ("full","fast","m1"):
    test("m1", core, live + asan + ["-fno-omit-frame-pointer"], "tests")
if mode == "full":
    test("m1", core, live + tsan, "tsan")
    test("m1", core, live, "leaks", leak="m1-leaks.log")
    test("transactions", core, live + tsan, "tsan")
    test("transactions", core, live, "leaks", leak="transactions-leaks.log")
    test("callbacks", [], tsan, "tsan")
    test("counters", ["XeGraphics/core/Counters.cpp", "XeFramebuffer/core/FbCounters.cpp"], tsan, "tsan")
    test("dual", dual, asan, "address,undefined")
    test("dual", dual, tsan + ["-fno-sanitize-recover=all"], "thread")
    test("dual", dual, [], "leaks", leak="dual-leaks.log")
    test("connections", core, [], "leaks", leak="leaks.log")
    test("bringup", core, live, "leaks", firmware, "bringup-leaks.log")
    test("bringup", core, live + tsan, "tsan", firmware)
    test("display", ["XeFramebuffer/core/"+n+".cpp" for n in ("ColorPipeline", "Display", "EdidAndPower")],
         [], "leaks", leak="display-leaks.log")

for name, sources, log in (("surfaces", ["XeGraphics/core/Clients.cpp"], "surfaces-leaks.log"),
                           ("scheduler", ["XeGraphics/core/Scheduler.cpp"], "scheduler.log"),
                           ("binding", ["XeGraphics/hw/MTL.cpp", "XeGraphics/hw/Hardware.cpp"], "binding-leaks.log"), ("joint", core, "joint.log")):
    if mode not in ("full", name):
        continue
    for san in ("address,undefined", "thread", "none"):
        opts = live if name == "joint" else []
        if san != "none":
            opts = opts + ["-fsanitize="+san, "-fno-sanitize-recover=all"]
        suffix = "leaks" if san == "none" and name in ("surfaces", "scheduler") else san
        test(name, sources, opts, suffix, firmware if name == "joint" else (), log if san == "none" else None)


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True).stdout


def link_test(item):
    link, cmd, log = item
    output = run(link)
    if not log:
        return output + run(cmd)
    data = run(["leaks", "--atExit", "--", *cmd])
    (Path("build")/log).write_bytes(data)
    passed = [line for line in data.splitlines() if b"0 leaks for 0 total leaked bytes." in line]
    if not passed:
        raise RuntimeError(data.decode(errors="replace"))
    return output + passed[-1] + b"\n"


def parallel(task, inputs):
    with ThreadPoolExecutor(max_workers=int(jobs)) as pool:
        futures = [pool.submit(task, item) for item in inputs]
        try:
            for future in as_completed(futures):
                sys.stdout.buffer.write(future.result())
                sys.stdout.flush()
        except BaseException as exc:
            for future in futures:
                future.cancel()
            if isinstance(exc, subprocess.CalledProcessError):
                sys.stderr.buffer.write(exc.output)
            raise


if not tests:
    sys.exit("Unknown host suite: " + mode)
parallel(run, [cmd for _, cmd in objects.values()])
parallel(link_test, tests)

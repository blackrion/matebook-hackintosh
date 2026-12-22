# clangd / compile_commands.json

`compile_commands.json` at the repository root is generated, never checked in. It is
produced by running the real build under a capture shim, so every entry carries the
exact flags the kext or library was compiled with.

```sh
tools/clangd/gen.py --clear kernel    # kernel/IntelXe/build.py: IntelXe + IntelXeFB (14 TUs)
tools/clangd/gen.py zink-gl           # zink-gl/cgl/build.sh: libcglzink, IntelXeGL, tests
tools/clangd/gen.py -- <cmd...>       # any other build script; recorded commands merge in by file
```

Entries are keyed by source file, so each area can be regenerated on its own without
dropping the others. The shim lives in `tools/clangd/shim/` (`clang`, `clang++`,
`xcrun`) and only exists while `gen.py` runs; it records single-unit compile commands
and execs the real tool with unchanged arguments.

Requirements:

- kernel: MacKernelSDK in `external/MacKernelSDK`, firmware in `firmware/` (the build
  generates `build/obj/*.inc` that the compile commands include via `-I build/obj`).
- zink-gl: Xcode SDK only; output goes to `build/clangd-capture/zink`.

Verify an entry with:

```sh
clangd --check=kernel/IntelXe/xe_core.cpp
```

`--check` ends with `All checks completed, N errors`. Those N are clangd's own
"tweak" self-tests (ExtractFunction cannot always apply), not compile diagnostics;
the log shows `Loaded compilation database from ...` and a preamble built in ~0.1 s
when the flags are right. Real compile errors appear as `...: error:` lines.

Note: `build/clangd-capture/` keeps the zink-gl objects of the capture build; the
normal builds write to `build/` and are unaffected.

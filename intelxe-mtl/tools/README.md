# tools/ — measurement, verification and code-reading helpers

Small wrappers that make the tools installed on this machine usable from the repository.
They only add convenience; no build script calls them.

## Meteor Lake

- [xe-mtl.sh](mtl/xe-mtl.sh) — `bash tools/mtl/xe-mtl.sh status` reads loaded and installed UUIDs, UMA, Tile4, pacing and SLPC without root or build artifacts. `verify stage3` checks an installed system. See the [platform guide](../docs/platforms/mtl/README.md) and run `bash tools/mtl/test_xe_mtl.sh` for offline fixtures.

## Code navigation (clangd, cflow)

- **clangd**: `compile_commands.json` at the repo root is generated. `tools/clangd/gen.py kernel`
  records the exact compile commands of `kernel/IntelXe/build.py` (IntelXe + IntelXeFB);
  `tools/clangd/gen.py zink-gl` does `zink-gl/cgl/build.sh`; `tools/clangd/gen.py -- <cmd>`
  captures any other build script and merges entries by source file.
  See `tools/clangd/README.md`.
- **cflow** (C only): `tools/cflow/graph.sh FILE.c ...` (add `-r` for who-calls).
  The kext is C++: use clangd for it.

## ACPI (iasl, acpiexec)

- `tools/acpi/check.sh` compiles every `.dsl` under `efi/` with `iasl` and loads it into
  `acpiexec` (namespace init + `_INI`/`_STA`), offline and without sudo. `-v` shows the
  unresolved DSDT symbols (expected: acpiexec has no DSDT) and the namespace size.

## Vulkan (LunarG SDK 1.4.370.0, IntelXe ICD)

- `. tools/vulkan/env.sh` puts the SDK loader, validation layers and `VK_DRIVER_FILES` for the
  IntelXe ICD (`/Library/GPUBundles/nvmtl/intel_icd.json`) into the current shell; add
  `validation` to enable `VK_LAYER_KHRONOS_validation` for that shell.
- `vulkaninfo --summary`, `gfxrecon-capture.py`/`gfxrecon-replay`, `spirv-val`, `glslangValidator`
  all work from a shell that sourced it (the zsh profile sources the same variables).
- The validation layer and the gfxreconstruct layer live in
  `$VULKAN_SDK/share/vulkan/explicit_layer.d`.

## Analysis / other installed tools

- `gortex`: local code-graph daemon, indexed `intelxe-mtl` (run `gortex status`, `gortex context`,
  or its MCP tools from Pi/Codex). Repo config is `.pi/` (gitignored).
- `hyperfine`, `cpuid_tool`, `ismc` (SMC sensors), `ghidra`, `ipsw`, `ocvalidate` — on PATH for
  ad-hoc use; not wired into scripts yet.

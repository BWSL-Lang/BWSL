# Contributing

Thanks for contributing to BWSL.

## Getting Set Up

Clone the repository with submodules:

```bash
git clone --recurse-submodules https://github.com/apresthus/BWSL.git
```

If you already cloned it without submodules:

```bash
git submodule update --init --recursive
```

## Building

On macOS or Linux:

```bash
make build
make build CONFIG=debug
make test
```

On Windows:

```bat
build.bat bwslc
build.bat bwslc-debug
build.bat test
```

`build.bat` will locate and initialize MSVC automatically when possible.

Optional builds:

```bash
make build TARGET_OS=windows TARGET_ARCH=x86_64  # requires a matching sysroot/toolchain
make wasm
```

## Testing

- Run `make test` before opening a pull request on macOS or Linux.
- On Windows, run `build.bat test` from `cmd.exe` or PowerShell.
- On macOS, `./tests/run_tests.sh --metal` is useful when you change Metal output or golden files.
- If you change compiler behavior, parser rules, IR, or backends, add or update regression tests.

For changes spanning the native backends, run both Metal-only validation and
the complete validator/equivalence suite. Metal-only mode exercises vertex
pulling; enabling GLES changes vertex-input lowering.

```bash
python3 tests/run_tests.py --metal
python3 tests/run_tests.py --all-validators --equivalence
make wasm
node tests/wasm_smoke.mjs
python3 tests/run_compiler_service_smoke.py --runner build/equiv_runner
python3 tests/run_compiler_service_smoke.py --spirv-tools-library build/spirv-tools-build/source/libSPIRV-Tools.a
```

The service smoke test can run without `--runner` for compilation and reflection
checks. With the runner it also draws a triangle in both vertex pulling modes
and dispatches a compute pass with optimizations on and off. By default the
service uses the external `spirv-val` tool. The library option builds it with
`USE_SPIRV_TOOLS_LIB` to validate in memory. Both runs check concurrent
validation of valid and incomplete modules.

On a Mac with a Metal device, run `python3 tests/run_metal_service_smoke.py`
to check native library creation, pipeline setup, pixel readback and hot reload.
Use `--compile-only` for macOS hosts without a GPU. The test links the same
vendored SPIRV-Cross object as the CLI using `USE_SPIRV_CROSS_LIB`.

The [engine examples](tests/from_engine/README.md) run in the regular shader
suite and in `tests/wgsl_render_tests.py`. Keep the expected pass names in
`tests/engine_shaders.py` current when adding or renaming a pass. These checks
catch missing stages, including in otherwise successful compilations.

Equivalence tests require every backend by default. Add `expected_values` to
numerical regression specs so matching compiler mistakes cannot pass by agreeing
across backends. The suite labels comparisons without an independent expectation
as `differential only`. GLES validation also checks the direct emitter, with CPU
readback oracles enabled by `--equivalence`.

Raster tests can provide `expected_values` and `expected_depth` directly or
name a per-pixel calculation with `raster_reference` in the fixture JSON.
Add the corresponding calculation in `tests/raster_reference.py`. Each color
attachment contains one row-major image of RGBA floats. Depth is a separate
image of one float per pixel. Use pixel centers and distinguish the framebuffer
row from the interpolated vertical coordinate.

For a raster texture descriptor array, give each image in `textures` the
same `binding` and a distinct `array_index` starting at zero. The Vulkan
runner uploads each image to that array element. WebGPU uses consecutive
slots starting at the declared binding. See
`tests/equivalence/test_raster_texture_array_slots.json` for a fixture that
also includes a single texture. Rebuild the runner with `make equiv_runner`
after changing its descriptor handling.

For multi-pass compute tests, list each pass by `name` in dispatch order in
the JSON `passes` array. The name must match the generated pass name. Each
`groups` entry counts workgroups, so one group of eight threads already
covers eight outputs. The Vulkan and WebGPU runners share buffers across
dispatches. Both compare exact bytes by default and use an absolute
`tolerance` for floats when specified. See `tests/equivalence/test_multipass.json`.

## Patch Guidelines

- Keep changes focused. Prefer one behavior change or refactor per pull request.
- Do not edit `vendor/` unless the pull request is explicitly updating a vendored dependency.
- Keep generated build products and shader outputs out of commits.
- If you change output formats or code generation intentionally, explain the change in the pull request and update any affected golden files.

Generated artifacts that should not be committed include:

- `build/`
- `tests/output/`
- `*.spv`
- `*.metal`
- `*.hlsl`
- `*.glsl`
- `*.gles`
- Generated `*.vert.wgsl`, `*.frag.wgsl`, `*.comp.wgsl` and `*.wgsl.bindings.json`
- `*_pass*.json`
- `*.internals.json`

## Coding Notes

- BWSL uses a unity-build style for the CLI compiler: `tools/bwslc.cpp` includes the implementation units directly.
- `tools/spirv_cross_wrapper.cpp` is compiled separately to avoid macro conflicts with BWSL type aliases.
- Prefer small regression tests for bug fixes.

## Licensing

By submitting a contribution to BWSL, you agree that your contribution is
licensed under the Apache License, Version 2.0, unless you explicitly state
otherwise before submission.

## macOS HLSL validation tools

The DXC 1.7 development build can crash on valid switch/loop shaders at its
default optimization level. Provision the pinned official DXC 1.9 SDK locally:

```sh
python3 scripts/provision_dxc_macos.py
export BWSL_DXC="$PWD/build/toolchains/dxc-1.9.0.5399/macOS/bin/dxc"
```

DXC 1.9 fixes those DXIL crashes, but its bundled SPIRV-Tools 2026.3 optimizer
crashes in `simplify-instructions` on three color-conversion round trips.
For these equivalence runs, explicitly select a standalone SPIRV-Tools 2023.2
`spirv-opt` (verified on macOS). This uses DXC `-O0` for translation followed
by standalone `spirv-opt -O`; DXIL validation keeps its normal optimization.
There is no automatic fallback or skipped backend. Both tool versions are logged.

```sh
spirv-opt --version  # verify the selected standalone optimizer
python3 tests/run_tests.py --dxc "$BWSL_DXC" --hlsl-spirv-opt "$(command -v spirv-opt)" --all-validators --equivalence
```

`BWSL_HLSL_SPIRV_OPT` supplies the same optimizer choice to focused QA scripts.
For HLSL containing generated cbuffer padding, both optimizer paths run
`--eliminate-dead-members` after `-O`. DXIL allows unused fields in the
last row of an array. Removing them from the Vulkan translation keeps
the live fields at their DXIL offsets and permits strict SPIR-V validation.

# BWSL - Shader Language Compiler

BWSL (Brawl Shading Language) is a graphics and compute shader language. Its compiler generates SPIR-V and WGSL (WebGPU) directly and cross-compiles SPIR-V to Metal, HLSL, GLSL, and GLSL ES (WebGL).

[Documentation](https://www.bwsl.dev) · [Language reference](https://www.bwsl.dev/docs/language) · [Getting started](#getting-started)

## Example Shaders

A graphics pipeline keeps its vertex and fragment stages together. Values written
to `output.uv` in the vertex stage become interpolated `input.uv` values in the
fragment stage. Floating-point varyings use perspective-correct interpolation by
default. Decorate the vertex-stage output assignment with `@noperspective` for
linear interpolation in screen space, `@flat` to disable interpolation, or
`@centroid` to keep MSAA edge pixels inside the primitive—for example,
`@flat output.uv = attributes.texcoord;`. See
[varying interpolation](https://www.bwsl.dev/docs/language/shader-io#interpolation-qualifiers).

<!-- These are BWSL examples; hlsl provides approximate highlighting on GitHub. -->

```hlsl
pipeline Gradient {
    attributes {
        position: float3
        texcoord: float2
    }

    pass "Main" {
        use attributes { position, texcoord }

        vertex {
            output.position = float4(attributes.position, 1.0);
            output.uv = attributes.texcoord;
        }

        fragment {
            float3 color = float3(input.uv, 0.5);
            output.color = float4(color, 1.0);
        }
    }
}
```

Compute passes use the same pipeline structure, with explicit resources and
workgroup sizes. This shader squares the first 1,024 elements of a buffer, using
64 threads per workgroup. Bind a buffer with at least 1,024 floats and dispatch
16 workgroups along X:

```hlsl
pipeline SquareValues {
    resources {
        values: buffer<float>
    }

    pass "Compute" {
        use resources { values }

        compute "Main" [64, 1, 1] {
            uint index = input.global_id.x;
            if (index >= 1024u) {
                return;
            }

            float value = resources.values[index];
            resources.values[index] = value * value;
        }
    }
}
```

Explore [modules](https://www.bwsl.dev/docs/language/modules),
[generics](https://www.bwsl.dev/docs/language/generics),
[enums and pattern matching](https://www.bwsl.dev/docs/types/enums), and
[compile-time evaluation](https://www.bwsl.dev/docs/language/eval).

## Getting Started

```bash
# Clone with submodules
git clone --recurse-submodules https://github.com/BWSL-Lang/BWSL.git

# Or if already cloned without submodules:
git submodule update --init --recursive
```

See [CONTRIBUTING.md](CONTRIBUTING.md) for contributor setup, test expectations,
and pull request guidelines. See [CHANGELOG.md](CHANGELOG.md) for notable
language and tooling changes.

## Building

### Prerequisites

`make build` always compiles with `clang -target <triple>`; a native build is
just the case where `TARGET_OS`/`TARGET_ARCH` equal the host (see
[Build Commands](#build-commands) below). That means the package
requirements split into two groups: what you need to build *for the host*,
and what you additionally need to build *for another OS/architecture*.

**Native build (host == target):**
- macOS or Linux: `clang++` (or another C++20 compiler), plus CMake for the linked SPIRV-Tools validator
- Windows: Visual Studio Build Tools / Developer Command Prompt (`cl.exe`) for `build.bat`, or an MSYS2 CLANG64 environment for `make` (see below), plus CMake for the linked SPIRV-Tools validator

The default `make build` and `build.bat` builds link the vendored SPIRV-Tools
library so `-validation auto` runs in-process. Use
`make build USE_LINKED_SPIRV_TOOLS=0` or set `USE_LINKED_SPIRV_TOOLS=0` before
running `build.bat` to skip that library and fall back to external
`spirv-val`/`spirv-dis` tools.

**Cross-compilation** (`make build TARGET_OS=... TARGET_ARCH=...` with a
target other than the host):
- Always clang + lld, no extra build tool beyond what native builds already need.
- The matching sysroot/toolchain for the *target* must additionally be on
  `PATH` (e.g. mingw-w64 when targeting Windows). SPIRV-Tools is
  cross-compiled too, so in-process validation still works on cross builds.
  See the per-OS package lists below for what to install.

**For WebAssembly module:**
- [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html) (`em++` must be in PATH)

#### Windows 

On windows, it's recommended to use an [MSYS2](https://www.msys2.org/) CLANG64 env. Be careful to start the actual CLANG64 env after installing (it defaults to UCRT64).

Install dependencies for a native build:

     pacman -S mingw-w64-clang-x86_64-clang make mingw-w64-clang-x86_64-cmake mingw-w64-clang-x86_64-python mingw-w64-clang-x86_64-emscripten mingw-w64-clang-x86_64-sccache mingw-w64-clang-x86_64-vulkan-devel

#### macOS

Native build (Xcode's bundled clang already supports C++20):

    xcode-select --install
    brew install cmake

`make bwslc-sanitize` / `make bwslc-fuzz` prefer Homebrew's LLVM when present
(for ASan/UBSan/libFuzzer runtime support):

    brew install llvm

Cross-compilation, additionally:

| Target | Package |
|--------|---------|
| `TARGET_OS=windows` | `brew install mingw-w64` (x86_64/i686 only; ARM64 Windows needs building mingw-w64 from source) |
| `TARGET_OS=linux` | `brew install messense/macos-cross-toolchains/x86_64-unknown-linux-gnu` (or the `aarch64-unknown-linux-gnu` variant for `TARGET_ARCH=arm64`) |
| `TARGET_OS=macos`, other `TARGET_ARCH` | Nothing extra -- Xcode Command Line Tools already cover both architectures |

#### Ubuntu

Native build:

    sudo apt install clang lld cmake

Running the full test suite (`--all-validators --equivalence`, WASM and
compiler-service smoke tests), additionally:

    sudo apt install python3 nodejs glslang-tools spirv-tools libvulkan-dev mesa-vulkan-drivers vulkan-tools

- `libvulkan-dev` is needed to build `build/equiv_runner` (`make equiv_runner`).
  `mesa-vulkan-drivers` provides a Vulkan driver; without a GPU (e.g. WSL),
  its llvmpipe software driver works. `vulkaninfo --summary` shows which
  device is used.
- DXC isn't packaged. Download `linux_dxc_*.x86_x64.tar.gz` from the
  [DXC releases](https://github.com/microsoft/DirectXShaderCompiler/releases),
  extract it anywhere, and put its `bin/` on `PATH` or set `BWSL_DXC` to
  `bin/dxc`. With DXC 1.9, pass `--hlsl-spirv-opt "$(command -v spirv-opt)"`
  to the equivalence runs (see [CONTRIBUTING.md](CONTRIBUTING.md)).
- For `make wasm`, install the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html)
  (no apt package needed):

      git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
      ~/emsdk/emsdk install latest && ~/emsdk/emsdk activate latest
      source ~/emsdk/emsdk_env.sh

Cross-compilation, additionally:

| Target | Package |
|--------|---------|
| `TARGET_OS=windows` | `sudo apt install mingw-w64` (x86_64/i686 only; ARM64 Windows needs a newer mingw-w64 built from source) |
| `TARGET_OS=linux`, other `TARGET_ARCH` | `sudo apt install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libc6-dev-arm64-cross` (swap to the `x86-64-linux-gnu`/`amd64-cross` packages for the reverse direction) |
| `TARGET_OS=macos` | Not packaged -- requires [osxcross](https://github.com/tpoechtrager/osxcross) built manually against an Apple SDK extracted from Xcode |

### Build Commands

```bash
# Build CLI compiler for the host (default: release)
make build

# Build with debug symbols
make build CONFIG=debug

# Cross-compile for another OS/architecture (clang -target under the hood;
# see Prerequisites above for the toolchain each target needs)
make build TARGET_OS=windows TARGET_ARCH=x86_64
make build TARGET_OS=linux TARGET_ARCH=arm64 CONFIG=debug

# Build the native Windows CLI compiler with MSVC
# Run this from a Visual Studio Developer Command Prompt
build.bat
build.bat bwslc-debug

# Build WebAssembly module
make wasm

# Build WASM with debug info
make wasm-debug

# Clean all build artifacts
make clean
```

### Build Output

All build artifacts go into the `build/` directory:

```
build/
├── bwslc                       # Native CLI compiler on macOS/Linux
├── bwslc.exe                   # Native CLI compiler on Windows
├── bwslc-debug[.exe]           # CONFIG=debug build
├── bwslc-<os>-<arch>[.exe]     # Cross-compiled build, e.g. bwslc-windows-x86_64.exe
└── wasm/
    ├── bwsl.js        # WASM JavaScript wrapper
    └── bwsl.wasm      # WebAssembly binary
```

On Windows, the repo now also includes `build.bat` and `make.bat`. `build.bat` bootstraps the MSVC environment automatically, and `make bwslc` from `cmd.exe` or PowerShell will fall back to the local `make.bat` shim if `make.exe` is not installed.

## Usage

### CLI Compiler

```bash
# Basic usage - generates SPIR-V only
./build/bwslc shader.bwsl

# Generate all supported output formats and binding metadata
./build/bwslc shader.bwsl -all

# Specific output artifacts. Cross-compiled artifacts still use generated SPIR-V internally.
./build/bwslc shader.bwsl -metal           # Metal
./build/bwslc shader.bwsl -hlsl            # HLSL
./build/bwslc shader.bwsl -glsl            # GLSL 450
./build/bwslc shader.bwsl -gles            # GLSL ES 300 (WebGL 2.0)
./build/bwslc shader.bwsl -gles -spv       # GLSL ES + emitted SPIR-V sidecars
./build/bwslc shader.bwsl -wgsl            # WGSL (WebGPU)
./build/bwslc shader.bwsl -wgsl -bindings  # WGSL + WebGPU binding metadata
./build/bwslc shader.bwsl -wgsl -spv       # WGSL + SPIR-V

# Output to specific directory
./build/bwslc shader.bwsl -o output_dir/ -all

# Add module search paths
./build/bwslc shader.bwsl -modules ./modules -modules ./lib

# Select a pass or stage. Fragment-only builds lower the vertex interface
# to preserve types and locations, and emit only the requested shader.
./build/bwslc shader.bwsl -pass MainPass -stage fragment

# Compile a compute stage only
./build/bwslc shader.bwsl -pass ComputePass -stage compute

# Generate GLSL ES directly from BWSL IR
./build/bwslc shader.bwsl -gles-direct

# Check diagnostics without writing shader outputs
./build/bwslc shader.bwsl -check -errors-json

# Check unsaved editor text from stdin while reporting against a real source path
./build/bwslc -check --stdin --source-file shader.bwsl -errors-json < shader.bwsl

# Batch mode: pass multiple files, a directory (compiles every .bwsl found
# recursively, mirroring subdirectories under -o), or a manifest. Every unit
# is compiled and reported together instead of bailing on the first failure,
# module files are read once and shared across the whole batch, and
# -errors-json emits one aggregated document with a per-file breakdown.
./build/bwslc a.bwsl b.bwsl c.bwsl -check
./build/bwslc shaders/ -o build/shaders -metal
./build/bwslc -manifest shaders.txt -check -errors-json   # one path per line, # comments
```

### Formatting BWSL

```sh
./build/bwslc --format shader.bwsl
./build/bwslc --format - < shader.bwsl > formatted.bwsl
./build/bwslc --format-check shader.bwsl
```

The formatter takes one source file or reads standard input with `-`.
It writes the result to standard output and leaves the input file untouched.
Use a separate output file when redirecting in a shell.

Formatting uses four spaces per block, opening braces on the same line,
and consistent spacing for operators, type suffixes and argument lists.
It keeps comments, literal spellings and intentional line breaks in long
expressions. It also preserves which declaration owns a `@bounds` annotation.
Formatting works on modules and partially written shaders without resolving
imports. Use `-check` separately to check the language rules.

`--format-check` is silent on success and exits with status 1 when the
source would change. Both modes return 2 for input and formatting errors
such as an unclosed block. The formatter verifies that the output has the
same tokens and comments before printing it.

### CLI Options

| Option | Description |
|--------|-------------|
| `-o <dir>` | Output directory (default: current directory) |
| `-modules <dir>` | Add module search path (can be used multiple times) |
| `-pass <name>` | Compile specific pass (default: all) |
| `-stage <name>` | Compile specific stage: vertex, fragment, compute (default: all) |
| `-spv` | Write generated SPIR-V files alongside requested artifacts; this is the default artifact when no format is requested |
| `-metal` | Generate Metal Shading Language output via SPIR-V |
| `-hlsl` | Generate HLSL output via SPIR-V |
| `-glsl` | Generate GLSL output via SPIR-V (version 450) |
| `-gles` / `-webgl` | Generate GLSL ES output via SPIR-V (version 300 es) |
| `-gles-direct` | Generate GLSL ES directly from BWSL IR |
| `-wgsl` | Generate WGSL for WebGPU directly from BWSL IR |
| `-bindings` | Write resource binding metadata as JSON |
| `-all` | Generate all supported output formats, including WGSL, and binding metadata |
| `--format <file>` | Write formatted BWSL to standard output. Use `-` for standard input |
| `--format-check <file>` | Check whether a source is already formatted |
| `-check` | Run diagnostics without writing shader outputs |
| `--stdin` | Read BWSL source from stdin |
| `--source-file <path>` | Source path used for diagnostics and module resolution with `--stdin` |
| `-v` | Verbose output |
| `-timing` | Print timing information |
| `-dump-ir` | Dump BWSL IR |
| `-debug-names` | Emit debug names in SPIR-V |
| `-debug-info` | Emit source-level debug info for GPU debuggers (implies `-debug-names`); see [Source debugging](#source-debugging) |
| `-validation auto\|strict\|off` | Control SPIR-V validation (`auto` is default; linked native builds validate in-process) |
| `-no-validate` | Alias for `-validation off` |
| `--list-optimizations` | Print the optimization catalog as JSON. Use this flag alone |
| `--optimizations <list>` | Choose optimizations: at most one group (`off`, `default`, `amd`, `nvidia`, `intel`) plus names to enable, or to disable with `no-` (e.g. `amd,no-dead-values`). Names override the group; `default` applies when no group is given. See below |
| `-internals` | Write IR and SPIR-V disassembly to JSON, or IR and WGSL for WGSL-only builds |

### WebGPU output

WGSL is a fully supported target for vertex, fragment, and compute shaders.
`-wgsl` alone bypasses SPIR-V and writes a `.vert.wgsl`, `.frag.wgsl`, or
`.comp.wgsl` file for each selected stage. Use `-wgsl -check` to check the
shader without writing files.

With `-bindings` or `-all`, use the matching `.wgsl.bindings.json` file for
WebGPU bind groups, entry points, and required device features. WebGPU binding
numbers can differ from SPIR-V bindings. See the [WGSL binding layout](docs/wgsl-backend-design.md#implemented-backend)
and [target limitations](docs/spec/08-pipelines-passes-and-shader-io.md#target-limitations).

### Source debugging

`-debug-info` lets GPU capture tools such as RenderDoc and Nsight Graphics step
through a shader line by line against its `.bwsl` source. The SPIR-V gets:

- **Sources:** the source file's text (`OpSource`), and a `DebugSource` with
  the text of every file code comes from, imported and standard-library
  modules included.
- **Lines:** an `OpLine` and a `DebugLine` where the source line changes.
- **Inlined functions:** a `DebugFunction` for each function inlined into the
  stage, whose lines run in a scope inlined at the call (`DebugInlinedAt`), so
  stepping enters the function.
- **Variables:** a `DebugLocalVariable` for each named local, with a
  `DebugValue` where it's assigned, or a `DebugDeclare` of its `OpVariable`
  when it's kept in memory (a struct written field by field, an
  address-taken local, a local array). Scalars, vectors and matrices are
  described, structs as a `DebugTypeComposite` with a member per field, and
  fixed-size arrays of either as a `DebugTypeArray`.

The GLSL, GLSL ES, HLSL and Metal generated from that SPIR-V carry `#line`
directives. GLSL uses the standard numbered form (`#line 17 0`), with a comment
after `#version` listing which number is which file, since the quoted file
form needs an extension GL drivers don't have. `-gles-direct` and `-wgsl`
output carry no lines.

For Xcode's Metal debugger, compile the Metal output with debug info
(`xcrun metal -gline-tables-only` or `-g`): the `#line` directives make its
lines, the entry function and the locals point at the `.bwsl` file. The
`.bwsl` text isn't embedded: the debug info records the path bwslc was
given, a relative one against the directory the Metal source is compiled
in, so pass bwslc a path that still leads to the file where you debug.

The NonSemantic debug info needs `VK_KHR_shader_non_semantic_info` on Vulkan
before 1.3. Optimizations move, merge and remove code, so for stepping that
follows the source closely, combine it with `--optimizations off`.

### Optimizations

Run `bwslc --list-optimizations` on its own to read the compiler's catalog.
It writes a single JSON object to standard output. Editors can use the two
arrays to populate a picker and show which options each preset enables.

- Each `optimizations` entry has a `key` accepted by `--optimizations`, a
  plain text `description`, a list of group names in `groups`, and an HTML
  `longDescription` with an example.
- Each `groups` entry has a `name` and an `optimizations` array of enabled
  keys. The `off` group has an empty list. An option with no groups can
  still be enabled by key.

For example, `bwslc --list-optimizations | jq '.groups[] | select(.name == "default")'`
shows the default set. Combining the flag with another argument produces
diagnostic `BWSL0105`.

`--optimizations` takes a comma-separated list. A group picks a starting
set; names then enable optimizations (`dead-values`) or disable them
(`no-dead-values`), wherever they appear in the list, so
`off,common-subexpressions` and `common-subexpressions,off` both run only
`common-subexpressions`. Without a group the list starts from `default`, which holds
every optimization not known to slow down any vendor's GPU. The vendor
groups (`amd`, `nvidia`, `intel`) start from `default` and enable or disable
what is known to help or hurt on that vendor; today they equal `default`.
`split-structs`, `loop-unrolling` and `phi-variables` are in no group yet.

| Name | What it does |
|------|--------------|
| `constant-propagation` | Folds constants through the shader and keeps only the taken side of a constant branch. The names up to `dead-values` act only while this is on |
| `loop-evaluation` | Runs loops whose inputs are all constant at compile time |
| `value-ranges` | Uses `@bounds` and other known ranges to decide comparisons and simplify `min`/`max`/`clamp` |
| `store-forwarding` | A struct field read takes the value last stored to it |
| `algebraic-identities` | `x * 1`, `x + 0`, `pow(x, 2)`, bitwise identities, component reads of built vectors, vector and matrix indices known at compile time read and written like literal ones |
| `pow-expansion` | `pow(x, n)` with a small integer `n` becomes multiplications |
| `single-iteration-loops` | A loop that runs at most once is emitted as straight code |
| `dead-values` | Removes values nothing reads |
| `common-subexpressions` | A value computed again is reused |
| `select-ternaries` | A cheap, side-effect-free `?:` evaluates both arms and selects |
| `speculate-logical-ops` | A cheap, side-effect-free right operand of `&&`/`\|\|` is evaluated without a branch |
| `array-fill-stores` | SPIR-V and WGSL: an array filled element by element, in order, is stored at once. WGSL: one filled once with constants gets them in its declaration |
| `gles-const-tables` | `-gles-direct`: an array filled once with constants gets them in its declaration |
| `enforce-branch-hints` | `@branch if`: `&&`/`\|\|` inside branch on every operand, and values merged after it stay in memory, so drivers that ignore the branch hint (AMD's) keep the branch |
| `split-structs` | A local struct variable becomes one variable per field, so fields fold, merge and get removed like other variables. New: in no group yet |
| `loop-unrolling` | A `for` loop with a constant trip count of up to 32 becomes a copy of its body per iteration (up to 1024 instructions in all), each seeing its iterator as a constant. Loops with `break`, `skip` or `return`, or whose body changes the iterator or the bound, stay loops. New: in no group yet |
| `phi-variables` | SPIRV-Cross targets (Metal, HLSL, GLSL, GLSL ES): a variable carried through loops and branches stays one variable instead of a copy per edge. In no group yet |

Turning optimizations off never changes results. With `constant-propagation`
off, DXC's SPIR-V optimizer (and `spirv-opt -O`, SPIRV-Tools v2026.2) can
crash on the HLSL of some large shaders; DXIL, and SPIR-V at `-O0`, are fine.

### WebAssembly Module

```javascript
import initBWSL from './build/wasm/bwsl.js';

const bwsl = await initBWSL();

// Get version
const version = bwsl.ccall('getVersion', 'string', [], []);

// Compile shader
const result = bwsl.ccall('compile', 'string', ['string', 'string', 'string'], [
    shaderSource,               // BWSL source code
    configSource || '',         // Render config source (optional)
    '-source-file shader.bwsl -internals -modules ./modules' // Optional flags
]);

const output = JSON.parse(result);
if (output.success) {
    // output.shaders contains pass-keyed shader data
    // output.files contains downloadable shader files, e.g. shader.vert / shader.frag
    // Add -spv to include emitted shader.vert.spv / shader.frag.spv sidecars
} else {
    // output.errors contains error messages
}

// Get symbols for autocomplete / editor tooling
const symbolsJson = bwsl.ccall('getSymbols', 'string', ['string', 'string', 'string'], [
    shaderSource,
    configSource || '',
    '-modules ./modules'
]);
const symbols = JSON.parse(symbolsJson);
```

Supported WASM flags:

- `-internals`
- `-modules <path>` (repeatable)

See the [official language reference](https://www.bwsl.dev/docs/language).

## Language Overview

BWSL is organized around `pipeline` blocks containing passes, helper declarations, and optional imports. The current language surface includes:

- Graphics and compute passes.
- Pipeline attributes plus `use attributes { ... }` pass declarations.
- Attribute decorators such as `@compressed(...)` and `@instance`.
- `input`, `output`, `attributes`, and `resources` access patterns.
- Vertex and compute built-ins including `input.vertex_id`, `input.instance_id`, `input.global_id`, `input.local_id`, `input.workgroup_id`, `input.num_workgroups`, and `input.local_index`.
- Structs, fixed-size arrays, array indexing, and module-qualified custom types.
- Module files with `module Foo { ... }`, `import Foo`, and `Foo::member` access.
- Function overloading and pass-scoped helper functions.
- Constraint-based generic functions such as `constraint FloatVectors = float2 | float3 | float4;`.
- Type-pattern dispatch in constrained functions.
- Enums with explicit underlying integer types, flag-style values, payload variants, and `eval` methods.
- Compile-time control flow and expansion via `eval if`, `eval for`, `eval loop`, and `eval { ... }` blocks.
- Pointer syntax using `^` for address-of and dereference.
- Shader-stage composition with `vertex = someStageFunc()`, compile-time ternary stage selection, pass-stage reuse via `"OtherPass".vertex`, and `fragment = null` for depth-only passes.
- Compute features including workgroup sizes, `shared` memory, `barrier()`, atomics, storage image writes, and wave/subgroup intrinsics.

Current examples for these features live in `tests/`, especially:

- `tests/compute_basic.bwsl`
- `tests/compute_workgroups.bwsl`
- `tests/atomic_operations.bwsl`
- `tests/wave_operations.bwsl`
- `tests/modules_basic.bwsl`
- `tests/generics_basic.bwsl`
- `tests/generics_type_pattern.bwsl`
- `tests/enums_sumtype_sdf.bwsl`
- `tests/pointers_basic.bwsl`

### Notes

- In `attributes { ... }`, the first declared attribute must be `position`.
- Module files are regular `.bwsl` files that begin with `module` instead of `pipeline`.
- Angle-bracket generic parameter syntax and `where` clauses are not part of the current supported surface. Constraint-based generics are the active form.
- `eval { ... }` is expanded by a post-parse comptime pass before IR lowering. It supports compile-time locals, compile-time control flow, statement emission, and hygienic runtime shadowing of visible comptime names.

## Planned Changes

BWSL's compile-time features now use a dedicated comptime pass for `eval`
execution and expansion. Longer-term work is still moving toward richer
Zig-like comptime data and specialization.

Near-term planned work:

- Broaden compile-time values beyond scalar/vector literals and existing enum/module/variant constants.
- Add compile-time parameters and const-generic style specialization.
- Continue tightening diagnostics and conformance coverage for nested eval scopes, loop expansion, and budget limits.

## Resources Overview

Resources are declared directly in BWSL source with pipeline-level
`resources { ... }` blocks and imported into passes with `use resources { ... }`.

### Runtime vertex pulling

The [compiler service](src/core/bwsl_compiler_service_core.h) accepts a
`VertexPullingConfig` through `CompilationConfig`. Use the compiled variant's
`attributeBindings` to look up each live stream's declaration location, set and
binding. The order of names in `use attributes` does not change locations.

The `attributeMask` argument to `GetOrCompileVariant` uses one bit per
declaration location. For example, a mask of `0x5` supplies locations 0 and
2. The service uses these bits to resolve `variants.has_<attribute>` for
optional streams, including in stage selection and variant rules. Named
variants use their declared defaults. Optional resources default to present.
The service returns `nullptr` for selections that violate a rule.

* `SeparateBuffers` binds one read-only buffer per live location in ascending
  order, starting at `baseBufferBinding`. A three-component vector occupies a
  16-byte slot in the service's standard storage layout.
* `UnifiedWithOffsets` binds packed streams at `baseBufferBinding` and an array
  of unsigned 32-bit **byte offsets** at `baseBufferBinding + 1` in the same set.
  Index the table by declaration location, leaving entries for unused locations.
  Align each stream start to four bytes. Within the stream, each vertex occupies
  four bytes per component, so a `float3` takes 12 bytes. For example, with
  `offsets[2] = 96`, vertex 3 reads a `float3` at location 2 from bytes 132–143.

The [runtime draw test](tests/run_compiler_service_smoke.py) builds both buffer
layouts for the same triangle and checks the resulting pixels.

On Metal, the overload taking `std::vector<std::string>` resolves stream
names against the pipeline's attribute declarations. It ignores extra mesh
streams and repeated names. When editing a shader, a named request follows
the new declaration order. A numeric mask keeps its original bit positions.

### Runtime compute passes

Call `BWSLCompilerServiceCore::GetOrCompileVariant(pipeline, pass, 0)` for a
compute pass. A successful variant provides `computeSpirv`, the live resource
bindings in `resources`, and the declared `workgroupSizeX`, `workgroupSizeY`
and `workgroupSizeZ`. These dimensions describe a single workgroup. The host
chooses how many workgroups to dispatch. Compute passes reserve no vertex
streams. An invalid pass or one with no executable stage returns `nullptr`.

On Metal, `BWSLCompilerService::GetOrCompileVariant(pipeline, pass, 0)` also
provides `computeLib`, `computeSource` and the exported `functionName`.
Use `coreVariant` for the workgroup dimensions and buffer bindings.
`SetComputeUpdateCallback` receives the pipeline name, pass name and new
library after a successful reload of a compute pass.

### Metal resource bindings

The linked Metal service reports the actual slots in
`MetalCompiledVariant::bindingRemaps`. Match `originalSet`, `originalBinding`
and `stage` to a core resource. Bind `count` consecutive entries starting at
`newBinding` in the buffer, texture or sampler table indicated by `kind`.
A combined image can have separate texture and sampler entries. For example,
a texture array at slots 17 and 18 can use sampler slots 0 and 1.

## Syntax Highlighting

The [VS Code extension](tools/vscode-bwsl) provides BWSL syntax highlighting and
compiler diagnostics. On GitHub, this README and `.bwsl` files use HLSL
highlighting as an approximation; BWSL-specific keywords may remain uncolored.
Native GitHub support requires adding BWSL to
[GitHub Linguist](https://github.com/github-linguist/linguist/blob/main/CONTRIBUTING.md#adding-a-language).

## Project Structure

```
bwsl/
├── Makefile                 # Build system
├── build/                   # Build outputs
├── core/                    # Shared compiler types, arenas, AST, services
├── phases/
│   ├── lexing/              # Token definitions, token stream, lexer
│   ├── parser/              # SoA parser and parser slices
│   ├── evaluation/          # Compile-time/eval helpers
│   ├── ir_generation/       # IR, analysis, compute graph
│   ├── ir_lowering/         # AST-to-IR lowering
│   ├── control_flow/        # CFG construction
│   ├── ssa/                 # SSA conversion and verification
│   └── backends/
│       ├── spirv/           # SPIR-V backend
│       ├── wgsl/            # Native WGSL backend for WebGPU
│       └── gles/            # Direct GLES backend
├── tools/
│   ├── bwslc.cpp            # CLI compiler
│   ├── bwsl_wasm.cpp        # WASM entry point
│   └── spirv_cross_wrapper.cpp
├── vendor/                  # Git submodules
├── modules/                 # Standard library modules
└── tests/                   # Regression tests
```

## Attribution

If you use BWSL in a game, engine, tool, article, or presentation, a short
credit such as `Uses BWSL by Alexander Presthus` is appreciated. This is a
request, not a condition of the license.

## License

BWSL is licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE)
and [NOTICE](NOTICE).

Project name usage guidance is in [NAME_USAGE.md](NAME_USAGE.md).

# Types and Declarations

Status: `stable` with a few `provisional` compatibility aliases

Primary implementation sources:

- `phases/lexing/bwsl_token_defs.h`
- `core/bwsl_types.h`
- `phases/parser/bwsl_parser_soa.cpp`

## Canonical Source Types

The current source language includes these built-in scalar, vector, and matrix
type spellings:

- `bool`, `bool2`, `bool3`, `bool4`
- `int`, `int2`, `int3`, `int4`
- `uint`, `uint2`, `uint3`, `uint4`
- `float`, `float2`, `float3`, `float4`
- `mat2`, `mat3`, `mat4`
- `int64`, `int64x2`, `int64x3`, `int64x4`
- `uint64`, `uint64x2`, `uint64x3`, `uint64x4`
- `double`, `double2`, `double3`, `double4`
- `dmat2`, `dmat3`, `dmat4`
- `void`

The source language also includes resource-facing built-in type names such as:

- `texture2D`
- `texture3D`
- `textureCube`
- `texture2DArray`
- `sampler`

User-defined nominal types include:

- `struct` types
- `enum` types
- module-qualified custom types such as `Module::Type`

All scalar constructors take exactly one scalar argument. Select a component
before converting a vector or matrix to a scalar. Explicit conversion from `bool` gives zero for `false` and one
for `true`. Conversion to `bool` uses the same zero test as a condition.

Vector constructors take scalars and vectors. A lone scalar fills every
lane. A lone vector can have the target width or be wider, in which case
the constructor keeps its leading lanes. Multiple arguments must supply
exactly the target width in total. Each component converts independently,
including the boolean lanes of a comparison mask. A numeric lane converts
to `false` when zero and `true` otherwise. For example,
`int2(float3(1.5, 2.5, 3.5))` produces `int2(1, 2)`.

Matrix constructors accept one numeric scalar (the diagonal), one matrix
(conversion or resize), exactly one float-vector column per column of the
result, or exactly `rows * columns` numeric scalars in column order. Integer
scalar arguments convert to the matrix component type. Partial, excess, mixed-shape and
wrong-width argument lists are rejected rather than padded or truncated.

## 64-bit arithmetic and portability

Use 64-bit integers for values that exceed the 32-bit range. Use `double`
for computations that require more precision than `float` provides. Keep
indices and stage inputs and outputs 32-bit. An explicit constructor marks
where a value loses width.

```bwsl
uint i = input.global_id.x;
uint64 key = (uint64(i) << 40) | 0x123456789AUL;
uint low = uint(key);
double step = 1.0D / 1000000000.0D;
double2 offset = double2(double(i) * step, 0D);
```

- A scalar integer widens to the 64-bit integer operand's type. For two
  64-bit integers the left operand determines signedness. A scalar numeric
  operand paired with a double-precision value promotes to `double`.
  Mixing a 64-bit integer and `float` requires an explicit conversion.
- Scalar overloads can splat across vector lanes. Use a constructor to
  convert vectors or matrices between precisions. Narrowing a 64-bit scalar
  into 32-bit storage also requires a constructor.
- Scalar constants and `eval` expressions can use 64-bit arithmetic.
  Use runtime code for 64-bit vectors and matrices. Switch selectors,
  range bounds, array indices, enum payload slots and atomics retain their
  existing width limits.
- Supported operations include arithmetic, comparisons, `select`, integer
  bit operations, `min`, `max`, `clamp`, and signed `abs` and `sign`.
  Double precision also supports rounding, square roots, classification,
  `fma`, vector geometry and matrix operations. Unsupported overloads
  such as `sin(double)` are source errors.

### Choosing a target

Compile a separate 32-bit variant for devices that lack the required
features. Choose the variant before creating the pipeline. Profile the
actual device, since 64-bit throughput and register use can differ
substantially from 32-bit operations.

| Target | Integer support | Double support |
| --- | --- | --- |
| SPIR-V / Vulkan | Enable `shaderInt64` | Enable `shaderFloat64` |
| Desktop GLSL 450 | Requires `GL_ARB_gpu_shader_int64` or equivalent | Native |
| HLSL / DXC | Shader Model 6.0 and `Int64ShaderOps` | Check `DoublePrecisionFloatShaderOps` and the operations used |
| Metal | MSL 2.3 and a device supporting 64-bit integers | Unavailable |
| WGSL and GLSL ES | Unavailable | Unavailable |

SPIR-V declares `Int64` and `Float64` independently. Query and enable only
the features the selected module requires. See the [Vulkan feature
definitions](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceFeatures.html).
BWSL reports unsupported explicit targets as errors. With `-all`, the CLI
warns and omits targets with known capability limitations.

For HLSL, use Shader Model 6.2 or newer for wide storage buffers. The
backend expands double `dot` into multiplies and adds. It rejects operations
that DXC would reduce to single precision, including double square roots,
rounding and classification. Use a storage buffer for `dmat2` on HLSL
because the uniform layout cannot be preserved.

### Buffer layout

A 64-bit scalar occupies 8 bytes. A two-lane vector aligns to 16 bytes.
Three- and four-lane vectors align to 32 bytes. A three-lane vector contains
24 bytes of data and occupies a 32-byte array slot. Matrices use column
strides of 16, 32 and 32 bytes for `dmat2`, `dmat3` and `dmat4`, respectively.
Scalar arrays use 8-byte strides in std430 storage and 16-byte strides in
std140 uniforms. Match host-side offsets and strides to the shader layout.

## Type Aliases

Scoped type aliases use `using Alias = Type`:

```bwsl
import PBR as BRDF
using Material = BRDF::PBRMaterial
```

Aliases may target built-in types, local custom types, or module-qualified
custom types. They are resolved before declaration type checking and do not
create a new nominal type.

## Variable Declarations

The language supports ordinary variable declarations and `const` declarations.

Current `const` rules include:

- `const` declarations require an initializer
- top-level and pass-level `const` values are parsed and may be compile-time
  evaluated when possible
- a pipeline-level `const` initializer may call pipeline `eval` functions
  with compile-time arguments; each call is folded at the declaration
- module-level `const` declarations are folded at compile time. Their type
  must be a scalar or a `float`, `int` or `uint` vector. The initializer may
  use literals, other constants, arithmetic, swizzles, and scalar or vector
  constructors; matrices are not supported yet
- assignments, increments and stores through members or swizzles cannot modify
  a const value; taking a mutable address of a const value is also rejected
- a const pointer cannot be rebound, but its mutable pointee can be written

Local names must be unique within their lexical scope. Nested blocks, shader
stages and switch arms have separate scopes; sibling scopes may reuse a name.
Duplicate struct names are rejected.

A written local, parameter, or loop variable that hides a visible variable,
parameter, loop variable, constant, or struct field produces a non-blocking
`DiagnosticSeverity.Note`. The note points at the new name and identifies the
hidden declaration's file and position. This also applies to unused functions
and imported modules. Sibling scopes and unrelated functions or stages may
reuse names without a note. Compile-time unrolling reports the written
declaration once; implicit, synthesized iterator names have no name diagnostic.

CLI `-errors-json` includes these notes in `diagnostics` while keeping
`success: true` and zero errors/warnings when compilation succeeds. WASM results
also include a `diagnostics` array with severity and source spans; notes are
excluded from its legacy `errors` array. The compiler service prints notes
without rejecting or invalidating a compiled variant.

## Arrays

Fixed-size arrays are part of the current language surface.

Examples:

```bwsl
float[4] weights;
mat4[64] bones;
```

Current array-size rules:

- sizes must be compile-time values
- positive integer literal spellings are accepted; float and scientific
  spellings such as `[2.5]` and `[2e2]` are rejected
- already-evaluated compile-time constants are accepted where supported by the
  parser
- the implementation currently rejects sizes above 256k elements
- local array declarations can have up to 255 dimensions

A local `const` array requires a brace initializer with one value per
element. Its element type can be a struct, an enum, or a type alias.
Arrays of pointers are unsupported.

For a fixed-size array, `.length` gives the size of the next dimension.
For example, `Cell[2][3] grid` has `grid.length == 2` and
`grid[i].length == 3`. Once all dimensions have been indexed,
`grid[i][j].length` refers to a field named `length` on `Cell` if one exists.

Constant indices, including folded integer arithmetic and selected ternary
arms, are checked against the array bounds for reads, writes and address-taking.
Vector and matrix indices select components and columns respectively.
For an unsized storage buffer, a negative constant index is an error.
Structs and enums cannot be subscripted. Dereference a pointer with postfix
`^` before indexing a vector or matrix that it points to.
Mutable runtime indices are not treated as compile-time constants.

## Structs

Struct declarations are accepted at pipeline scope and module scope.

Current field forms include:

```bwsl
struct Light {
    float3 position;
    float intensity;
    mat4[64] bones;
}
```

Array sizes are attached to the type. The legacy postfix declarator form
`Type name[N]` is not part of the source grammar.

## Pointers

Pointer types are part of the current source language and use `^`:

- pointer type: `Type^`
- address-of: `^value`
- dereference: `ptr^`

Examples:

```bwsl
int x = 42;
int^ p = ^x;
int y = p^;
```

Taking an address selects its target once. For example, `int^ q = ^p^.items[i].value;`
keeps referring to the selected field even if `p` or `i` changes. Copying `q`
preserves that same address. Rebinding either pointer leaves the other
one unchanged.

## Declaration Notes

The parser accepts a few declaration conveniences that the public docs do not
fully standardize yet. In particular:

- parameter declarations support more than one concrete syntax form
- some already-evaluated constants are still substituted during parsing for
  legacy constant-expression paths

Those details are documented further in later sections and should be treated as
implementation-defined until the spec wording hardens.

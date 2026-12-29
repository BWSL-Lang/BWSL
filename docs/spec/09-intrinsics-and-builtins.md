# Intrinsics and Built-ins

Status: `stable` for the catalog, with some stage-policy details still
`provisional`

Primary implementation sources:

- `core/bwsl_stdlib.h`
- `phases/ir_lowering/bwsl_ir_lowering.h`

## Source of Truth

The canonical intrinsic catalog is the table in `core/bwsl_stdlib.h`.

That table currently defines families for:

- math
- trigonometry
- vector operations
- matrix operations
- derivatives
- texture operations
- synchronization
- wave/subgroup operations
- atomics
- bit operations
- control-flow selection
- boolean reductions
- float classification

## Families

Current intrinsic names include, among others:

- math: `lerp`, `smoothstep`, `saturate`, `fract`, `step`, `clamp`, `sign`,
  `abs`, `min`, `max`, `floor`, `ceil`, `round`, `mod`, `fmod`, `pow`, `sqrt`,
  `rsqrt`, `rcp`, `exp`, `exp2`, `log`, `log2`, `trunc`, `fma`
- trig: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sincos`,
  `sinh`, `cosh`, `tanh`, `degrees`, `radians`
- vector and matrix: `dot`, `cross`, `normalize`, `length`, `distance`,
  `reflect`, `refract`, `faceforward`, `transpose`, `determinant`, `inverse`
- derivatives: `ddx`, `ddy`, `ddx_fine`, `ddy_fine`, `ddx_coarse`,
  `ddy_coarse`, `fwidth`, `fwidth_fine`, `fwidth_coarse`
- texture and image: `sample`, `sample_lod`, `sample_bias`, `sample_grad`,
  `sample_cmp`, `gather`, `load`, `store`, `texture_size`, `texture_levels`
- synchronization: `barrier`, `memoryBarrier`, `storageBarrier`
- wave: `wave_sum`, `wave_product`, `wave_min`, `wave_max`, `wave_all`,
  `wave_any`, `wave_broadcast`, `wave_read_first`
- atomics: `atomic_add`, `atomic_min`, `atomic_max`, `atomic_and`,
  `atomic_or`, `atomic_xor`, `atomic_exchange`, `atomic_cmp_exchange`
- bit ops: `count_bits`, `reverse_bits`, `first_bit_low`, `first_bit_high`,
  `bitfield_extract`, `bitfield_insert`, `asfloat`, `asint`, `asuint`,
  `pack_unorm2x16`, `unpack_unorm2x16`, `pack_unorm4x8`,
  `unpack_unorm4x8`, `pack_snorm2x16`, `unpack_snorm2x16`,
  `pack_snorm4x8`, `unpack_snorm4x8`, `pack_half2x16`,
  `unpack_half2x16`. `count_bits`, `first_bit_low` and `first_bit_high`
  return their argument's type. `first_bit_low` and `first_bit_high` give
  the index of the lowest or highest set bit, or -1 when there is none; on
  an `int`, `first_bit_high` gives the highest bit that differs from the
  sign bit, so `first_bit_high(-1)` is -1.
- control/select: `select`
- reductions and classification: `any`, `all`, `isnan`, `isinf`, `isfinite`,
  `isnormal`

BWSL intrinsic names are intentionally opinionated; backend-specific spellings
are handled during target emission rather than accepted as source-level aliases.

## Arity and Validation

The parser validates intrinsic argument counts using the metadata in
`core/bwsl_stdlib.h`.

Sampling, gather and load operations accept an optional sampler immediately
after the texture. Coordinate, gradient and texel offset types follow the
texture dimension.

| Texture | Sampling or gather | Load | Gradients | Offset |
|---|---|---|---|---|
| `texture2D` | `float2` | `int2` | `float2` | `int2` |
| `texture2DArray` | `float3` | `int3` | `float2` | `int2` |
| `texture3D` | `float3` (sampling only) | `int3` | `float3` | `int3` |
| `textureCube` | `float3` | unavailable | `float3` | unavailable |

For a 2D array, the last coordinate selects the layer. The two gradients
and the offset describe only the spatial dimensions. A gather component
must be a constant integer from 0 through 3. Depth comparisons require a
2D, 2D array or cube texture.

Sampling and load offsets must be constant integer vectors. The compiler
checks this even with `--optimizations off`. For example, `int2(1, 0)` moves
one texel along x. For portability, use constant offsets from -8 through
7 per axis, including for `gather_offset`. Vulkan also allows a dynamic
gather offset when the extended gather capability is available.

Sampling levels, bias and comparison values accept a numeric scalar and
convert it to `float`. A mip level passed to `load` or `texture_size` must be
an `int` or `uint`. A storage image write takes the form
`store(image, int2(x, y), float4(r, g, b, a))`.

## Stage Restrictions

Currently enforced restrictions include:

- derivative intrinsics (`ddx`, `ddy`, `fwidth` and their fine and coarse
  forms) are fragment-only
- implicit-LOD sampling (`sample`, `sample_offset`, `sample_bias`,
  `sample_bias_offset` and `sample_cmp`) is fragment-only; vertex and compute
  stages use `sample_lod`, `sample_lod_offset` or `sample_grad`
- both rules also apply to helper functions: a call is rejected, during
  lowering, when a vertex or compute stage calls the helper that contains it
- `barrier`, `memoryBarrier`, and `storageBarrier` are rejected outside compute
  stages during lowering
- built-in input names such as `input.vertex_id` and `input.global_id` are
  stage-restricted as described in the shader-I/O section

## Compute-Oriented Intrinsics

Wave and atomic intrinsics are clearly part of the compute feature surface and
are exercised by tests and docs in that role.

The exact validation boundary for every one of those intrinsics is still partly
implementation-defined, because some policy lives in lowering rather than in a
single declarative front-end rule set.

## 64-bit overloads

The [64-bit type reference](03-types-and-declarations.md#64-bit-arithmetic-and-portability)
lists supported operations and target restrictions. An unsupported overload
is an error. For example, use `sin(float(x))` to choose single precision
explicitly when `x` is a `double`.

## `select`

The current intrinsic form is:

```bwsl
select(false_value, true_value, condition)
```

This ordering is part of the implementation today and should be documented
exactly as such.

`false_value` and `true_value` must have the same type. `condition` must be
`bool`, which picks the whole value, or a `bool` vector as wide as the values,
which picks per component. Anything else, including a numeric condition, is
an error at the call.

Function and method declarations must not use a built-in intrinsic name,
even in a module or when the declaration is unused. Such declarations are
errors at the function name. Use a distinct name, such as `blend` instead
of `lerp`, or `signed_distance` instead of `distance` for an SDF method.

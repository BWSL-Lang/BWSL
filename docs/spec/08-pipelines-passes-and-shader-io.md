# Pipelines, Passes, and Shader I/O

Status: `stable`, with `compute_graph` still `provisional`

Primary implementation sources:

- `phases/parser/bwsl_parser_soa.cpp`
- `phases/ir_lowering/bwsl_ir_lowering.h`

## Resources

Pipeline resources are declared in a `resources` block:

```bwsl
resources {
    viewProj: mat4
    colorTex: texture2D
    colorSampler: sampler
    particles: buffer<Particle>
}
```

Current intended model:

- Module-defined payloads use `Module::Type`, including `buffer<Module::Type>`
  and `cbuffer<Module::Type>`. The legacy `Module.Type` resource spelling is
  deprecated but remains accepted as an alias. Unknown payload types are errors.
  Payload types and imports may be declared later in the same pipeline or module body.
- `resources.*` names are pipeline-scoped.
- A resource declaration gives a name plus a type.
- Index a storage buffer or fixed-size uniform array to read an element.
  Storage buffers allow writes to indexed elements and their fields.
  A uniform array such as `weights: float[3]` also provides
  `resources.weights.length` and supports `for (weight in resources.weights)`.
  Each iteration receives a local copy. Unsized storage buffers have no
  compile-time length. To store a fixed-size array in each storage buffer
  element, put it in a struct field.
- `grid: float[2][3]` and `grid: cbuffer<float[2][3]>` declare the same
  uniform. Both store six elements in row-major order using the ordinary
  uniform array stride. `resources.grid.length` is 2 and
  `resources.grid[i].length` is 3. Use both indices to read an element.
  Collection loops visit all six elements in order.
- Declare textures, samplers and images directly as resources. They cannot
  serve as buffer elements.
- Pipeline `resources {}` declarations are authoritative for
  `use resources {}` and `resources.*` access.
- Binding numbers and stage visibility are compiler-managed details, not part of
  the surface syntax.
- The compiler may emit resolved resource reflection as part of compilation
  output. That reflection is the authoritative ABI for set, binding, stage, and
  access information.

Texture and sampler handles come from resource bindings. They can be passed
to matching helper parameters and texture operations. Arithmetic, numeric
conversions and aggregate fields cannot use a handle as a number. For a
sampling, gather or load call with a separate sampler, pass the sampler
immediately after the texture. For example, both
`sample_lod(tex, uv, lod)` and `sample_lod(tex, samp, uv, lod)` are valid.
`store(image, coords, value)` requires an `image2D` target.

Texture/sampler pairs that are used one-to-one may use a combined sampled-image
descriptor. Reusing a texture with different samplers, or sharing a sampler
between textures, preserves each sampler's identity through separate image and
sampler descriptors. Reflection marks these with `abi: "separate_image"` and
`abi: "sampler"`; separate samplers use descriptor set 2. If the same separate
texture also uses implicit sampling, reflection includes its generated sampler
with `defaultSamplerFor` naming that texture. For GLSL and GLES, each separate
pair becomes a combined sampler uniform; the texture's `combinedSamplerUniforms`
entries give its uniform name and sampler descriptor. Hosts should use these
resolved mappings rather than infer bindings from declaration order.

A pipeline or module may declare up to 255 resources. A compiled pipeline
has 32 resource slots. Each element of a texture array occupies one slot.
If the declarations exceed the available slots, the compiler drops unused
resources and packs referenced resources into the remaining slots. It does
this after resolving the mappings of reusable passes.

Metal shares buffer indices 0 through 30 across uniforms, storage buffers,
and vertex-pulling streams. If a buffer falls outside that range, the compiler
uses a free lower index when available. Moving a uniform can also move an
image descriptor, including all elements of a texture array. Use the bindings
reported for the compiled pass. Both stages use the same assignments.

External uniform and storage-buffer types cannot contain `bool`, including
boolean vectors and fields nested in structs or fixed arrays. Such declarations
are rejected with a source diagnostic. Store a flag as `uint` and read it with
`flag != 0u`; local boolean values and boolean aggregate fields remain supported.

Metal buffer bindings must fit 0–30 and sampler bindings 0–15. The compiler
reports an error when its resolved bindings exceed those limits. Ordinary
shaders target MSL 2.0; subgroup vote, arithmetic, ballot, clustered and quad
operations select MSL 2.1, which supports those operations on macOS.

### Target limitations

When an explicitly requested target cannot be generated, the CLI reports the
backend's diagnostic and returns a nonzero exit code. With `-all`, the CLI
warns and omits the affected target for known capability limits, including
[unsupported 64-bit operations](03-types-and-declarations.md#choosing-a-target),
GLSL subgroup operations requiring Vulkan semantics, and compute, storage
or ES 3.1 integer operations unavailable in GLSL ES 300.

WGSL also disallows vertex-stage writes to storage buffers and storage
textures. For such a vertex shader, `-all` omits both the `.vert.wgsl` file
and its `.wgsl.bindings.json` metadata.

Other target failures still fail the compilation. Successfully generated
stages or targets may remain in the output directory when another requested
target fails. Callers must check the exit code.

## Attributes

Pipeline attributes are declared in an `attributes` block:

```bwsl
attributes {
    position: float3
    normal: float3
}
```

The first declared attribute must be `position`. Attributes use `float`,
`int`, `uint`, or a two-, three-, or four-component vector of one of
these types. A type alias resolves to its underlying numeric type.
Pipeline attributes occupy locations 0 through 15 in declaration order.
Additional `attributes` blocks continue numbering from the previous block.

Current documented decorators:

- `@compressed(...)`
- `@instance`

## Passes

A pass is either:

- a graphics pass using `vertex` and optional `fragment`
- a compute pass using `compute`
- an instantiation of a `pass_block` helper

Current parser rules include:

- compute passes may not include `vertex` or `fragment`
- compute passes may not use `use attributes`
- only one compute block is allowed per pass
- a pass may declare each graphics stage once, whether inline, inherited or
  selected by an expression. A depth-only `fragment = null` occupies that slot.

## Pass Blocks

Pass blocks are pass-returning functions that let modules or pipelines define a
complete reusable graphics or compute pass shape while callers supply the
concrete pipeline interfaces.

A pass-block instantiation uses a direct function call:

```bwsl
pass "Sprites" = SpritePasses::sprite() {
    use attributes { position = meshPosition, normal = meshNormal, uv }
    use resources { viewProj = cameraVP, atlas = uiAtlas, atlasSampler = uiSampler }
    variants { localTint = tintEnabled }
}
```

The right-hand side must be a direct function call that resolves to a
`pass_block` function. Ternaries or arbitrary expressions are rejected.

Each pass instance binds its arguments throughout the pass, including inside
generic type arms and enum patterns. A local, helper parameter, loop iterator
or pattern binding can shadow a pass parameter within its own scope. The
initializer of a shadowing local can still read the outer value.

When the pass block comes from a module and uses module-local attributes or
resources, the caller must provide mappings to names declared by the caller
pipeline. Mapping entries use `localName = pipelineName`; a bare entry maps a
name to itself. Attribute mappings require matching type, compression
decorator, and `@instance` status. Resource mappings require matching resource
type. Variant mappings require both sides to be declared variants with matching
types.

The instantiation body is only for interface mapping:

```bwsl
use attributes { localAttr = pipelineAttr, sameName }
use resources { localResource = pipelineResource, sameName }
variants { localVariant = pipelineVariant }
```

The caller cannot add or override `vertex`, `fragment`, `compute`, `outputs`,
pass-local constants, or pass-local helper functions inside the mapping body.

Optional attribute and resource facts are remapped with their interface names.
For example, if a module pass uses `normal?` and refers to
`variants.has_normal`, then `normal = meshNormal` maps that fact to the
caller's `has_meshNormal`. Optional resources follow the same rule using
`has_resource_<name>`.

## `use attributes`

Attribute names must be unique within a pipeline or module, including
across multiple `attributes` blocks. Each pass may list an attribute once,
even when it splits the list across several `use attributes` blocks.

Graphics passes opt into attribute use with:

```bwsl
use attributes { position, normal }
```

The parser also accepts optional attributes:

```bwsl
use attributes { position, normal? }
```

This introduces an implicit variant fact named `has_normal`.

The CLI's `-bindings` output preserves each attribute's declaration
`location`. For a vertex shader using separate storage buffers, an active
attribute also has `bufferSet` and `bufferBinding`. Streams are packed by
active location. For example, active locations 0 and 2 use buffers 0 and 1
even when the pass lists location 2 first. An unused input has no buffer
fields. The pass still reserves its full declared input range when assigning
resource bindings, so a separate fragment build uses the same layout.

## `use resources`

Resource names must be unique within a pipeline or module. A pass may
list a resource only once across all its `use resources` blocks. Adding
`?` changes optionality and still refers to the same resource. Other
passes can use it independently.

Passes opt into resource use with:

```bwsl
use resources { viewProj, colorTex, colorSampler }
```

The parser also accepts optional resources:

```bwsl
use resources { viewProj, colorTex?, colorSampler? }
```

This introduces an implicit variant fact named `has_resource_colorTex` or
`has_resource_colorSampler`.

The `resourceIndex` for each fact in `-dump-variant-space` is the zero-based
declaration index in the pipeline. It remains stable when the compiler
compacts bindings. Use `-bindings` for the actual slot of a live resource.

Current intended rules:

- `use resources` is pass-scoped.
- `resources.*` access is validated against the resources declared for the pass.
- Optional resources participate in the same variant/rule system as declared
  variants.

## Stage Bodies and Stage Assignment

Stages may be written inline:

```bwsl
vertex {
    output.position = float4(attributes.position, 1.0);
}
```

Or assigned from stage-returning expressions:

```bwsl
vertex = makeVertex()
fragment = condition ? a() : b()
```

Pass-stage reuse is also part of the current syntax:

```bwsl
vertex = "Base".vertex
fragment = null
```

## Fragment Outputs

Graphics passes may declare fragment color outputs with an `outputs` block:

```bwsl
pass "GBuffer" {
    outputs {
        color: float4        // location 0
        bloom: float4        // location 1
        material: float4 @location(3)
    }

    fragment {
        output.color = float4(1.0);
        output.bloom = float4(0.0);
        output.material = float4(0.0, 0.5, 1.0, 1.0);
    }
}
```

If a pass omits `outputs`, the fragment stage defaults to the legacy surface:
`output.color` as color attachment location 0 and `output.depth` as the depth
builtin. Extra fragment outputs require an explicit `outputs` declaration.

The first use of an implicit `output.color` sets its type for the
stage. For example, after `output.color = float2(0.0);`, a read returns a
`float2` and later assignments must also supply a `float2`. A first read
or a first write through a swizzle such as `output.color.xy` assumes a `float4`.

Reading a known output before it has been written returns zero in its
declared or inferred type. Partial updates preserve the other components.
Each invocation starts with its own initial values, including when a loop
or branch contains the first update. Reading `output.depth` alone does not
enable depth replacement. A vertex varying must be introduced by an
assignment before it can be referenced by name.

The `outputs` block declares color attachments only. `output.depth` remains a
builtin depth output and is not listed in `outputs`.

## Compute Stage Form

Compute stages use:

```bwsl
compute "Main" [64, 1, 1] {
    ...
}
```

The quoted name and the workgroup-size tuple are part of the concrete syntax.

## Shader Namespaces

The implementation gives special meaning to:

- `attributes.*`
- `input.*`
- `output.*`
- `resources.*`
- `variants.*`

## Built-in Inputs

The current implementation enforces:

- `input.vertex_id` only in vertex stages
- `input.instance_id` only in vertex stages
- `input.global_id`, `input.local_id`, `input.workgroup_id`,
  `input.num_workgroups`, and `input.local_index` only in compute stages
- `input.position` in fragment stages refers to fragment coordinates

## Built-in Outputs

The current lowering model treats:

- `output.position` as a builtin output in all vertex stages
- `output.color` as a builtin fragment color output when no `outputs` block is
  specified, or when declared in an `outputs` block
- `output.depth` as a `float` builtin in fragment stages. Signed and unsigned
  scalar integer writes convert to `float` before the depth test.

Other vertex-stage `output.*` names become varyings from vertex to fragment.
Other fragment-stage `output.*` names must be declared in the pass `outputs`
block.

Varyings and fragment colors each occupy one location and must be a scalar
or vector of `float`, `int` or `uint`. Pass matrix columns and struct fields
through separate locations. Compute stages use resources for results and
cannot read or write `output.*` or read interpolated inputs.

## Varyings

Named varyings are formed implicitly by writing a field on `output` in the
vertex stage and reading the matching field from `input` in the fragment stage.
A pass supports up to 16 distinct varying names. Writing a name again reuses
its location. The built-in vertex position consumes no varying location.

The current implementation builds the varying set dynamically from actual
vertex-stage writes.

Vertex-stage varying writes may be decorated with interpolation qualifiers:

```bwsl
vertex {
    @flat output.materialIndex = meta.materialIndex;
    @noperspective output.screenUV = uv;
    @centroid output.atlasUV = atlasUV;
    @centroid @noperspective output.edgeUV = uv;
}
```

`@flat` and `@noperspective` select the interpolation mode. `@centroid` selects
where an interpolated varying is evaluated under multisampling: at a point
inside both the pixel and the primitive instead of the pixel center.

Current rules:

- `@flat`, `@noperspective` and `@centroid` may only decorate `output.*`
  assignments.
- The decorated output must be a vertex-to-fragment varying, not a built-in
  output such as `output.position`.
- Later writes to the same varying may omit the qualifiers, but a write that
  specifies qualifiers must specify the same set as earlier decorated writes.
- Integer scalars and vectors always use flat interpolation. The compiler
  applies it at both stages even when `@flat` is omitted.
- `@noperspective` and `@centroid` are only valid for floating-point
  scalar/vector varyings.
- `@centroid` may be combined with `@noperspective`, but not with `@flat`.

| Qualifiers | SPIR-V | GLSL / GLSL ES | HLSL | Metal | WGSL |
| --- | --- | --- | --- | --- | --- |
| `@centroid` | `Centroid` | `centroid` | `centroid` | `centroid_perspective` | `@interpolate(perspective, centroid)` |
| `@centroid @noperspective` | `Centroid`, `NoPerspective` | `noperspective centroid` | `noperspective centroid` | `centroid_no_perspective` | `@interpolate(linear, centroid)` |

## Resources

`resources.*` names come from the pipeline `resources` block plus pass
`use resources` selection.

## Variants

The current pipeline-level form is:

```bwsl
variants {
    enabled: bool = false;

    rules {
        require enabled -> has_normal;
    }
}
```

Current implementation rules include:

- variant declarations are pipeline-scoped
- supported declared variant types are `bool` and enum types
- rule forms are `require lhs -> rhs;` and `conflict lhs, rhs;`
- implicit `has_<attribute>` variants come from optional pass attributes
- implicit `has_resource_<name>` variants come from optional pass resources

## Compute Graph

`compute_graph` exists in the parser and compiler, but the public usage surface
is not yet settled. It should remain documented as provisional until a stable
example and semantics write-up exist.

For HLSL compute shaders using `input.num_workgroups`, the host must bind a
16-byte constant buffer at `b0, space3` containing three uint32 dispatch counts
`(x, y, z)` and one padding word. Space 3 is reserved for this auxiliary
buffer. Reflection lists it separately in `hlslResources` with
`builtin: "num_workgroups"`, `valueType: "uint3"` and `byteSize: 16`; it is
not part of the common `resources` list. This target uses at least shader
model 5.1. Native SPIR-V and Metal obtain the counts from their builtins.

# Engine shader examples

These eight multi-pass pipelines exercise 34 passes and 67 shader stages.
`Character_ShadowPass` only has a vertex stage. The remaining 33 passes
have both vertex and fragment stages.

Run `make test` to compile the examples and check the emitted SPIR-V stage
names. The [backend tests](../../CONTRIBUTING.md#testing) also check target
compilation and WGSL stage linkage. They do not render complete game scenes.

## Host bindings

- The opaque passes in Character, Crowd, World, and WorldDebug write
  `color: float4` at location 0 and `velocity: float2` at location 1.
  Velocity uses the difference between current and previous normalized
  device coordinates, scaled by one half. Supply the previous view-projection
  matrix without jitter. The current jitter affects rasterization only.
- Light and shadow storage buffers use the first record for the shared
  `LightSourcesSoA` and `ShadowData` structures. The light index selects
  elements inside that record.
- UI's `FocusedWindowPass` takes one `windowStyle` uniform. The `WindowStyle`
  structure groups `windowSize`, `shadowOffsetY`, `shadowBlur`, `borderColor1`,
  `borderColor2`, `shadowPadding`, and `rotationSpeed` to keep the pipeline
  within its resource limit.

Compile with `-bindings` and use the emitted metadata for the chosen backend
and vertex input mode. The [clip-space regression](../equivalence/test_raster_clip_velocity.bwsl)
checks motion and fragment coordinates separately with a known camera shift.

"""Expected pass names for the multi-pass shaders shared by the backend suites."""

ENGINE_PASSES = {
    "Character": ("OpaquePass", "ShadowPass"),
    "Crowd": ("OpaquePass", "ShadowPass"),
    "Particles": ("ParticlePass", "ParticlePassAdditive"),
    "PostProcess": ("BloomDownsample", "BloomExtract", "BloomPass", "BloomUpsample",
                    "FXAAPass", "TAAPass", "ToneMappingPass"),
    "Shadow": ("PointShadowPass", "ShadowPass", "ShadowPassAlphaTest", "SpotShadowPass"),
    "UI": ("CheckerboardPass", "ColorAlphaPass", "ColorHuePass", "ColorPreviewPass",
           "ColorSVPass", "FocusedWindowPass", "MSDFTextPass", "NineSlicePass",
           "ProgressBarPass", "RoundedRectPass", "SDFTextPass", "TexturedPass", "UIPass"),
    "World": ("OpaquePass", "ShadowPass"),
    "WorldDebug": ("OpaquePass", "ShadowPass"),
}


def engine_stages(name: str) -> set[str]:
    return {f"{name}_{render_pass}.{stage}"
            for render_pass in ENGINE_PASSES[name]
            for stage in ("vert", "frag")
            if (name, render_pass, stage) != ("Character", "ShadowPass", "frag")}

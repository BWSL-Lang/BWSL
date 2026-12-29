#!/usr/bin/env python3
"""Generated regressions for control flow, types, modules and reflection."""
from __future__ import annotations

import json
import re
import subprocess
import tempfile
from pathlib import Path

from local_debug_names_tests import instructions


def _write_lf(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    return path


def _run(cmd: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(part) for part in cmd],
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )


def run_compiler_regression_suite(compiler: Path, verbose: bool = False) -> tuple[int, int]:
    compiler = Path(compiler).resolve()
    passed = 0
    failed = 0

    def check(name: str, ok: bool, detail: str = "") -> None:
        nonlocal passed, failed
        if ok:
            passed += 1
            if verbose:
                print(f"  PASS {name}")
        else:
            failed += 1
            print(f"  FAIL {name}: {detail}")

    with tempfile.TemporaryDirectory(prefix="bwsl_regressions_") as tmp:
        root = Path(tmp)
        mods = root / "mods"
        mods.mkdir()

        # Empty blocks still count. Skip nested braces in rejected blocks and
        # continue parsing declarations in their original enclosing scope.
        for label, text, expected in [
            ("pipeline", """pipeline Bad {
    resources {}
    resources { extra: float }
    variants { feature: bool = true; }
    variants { rules { conflict feature, feature; } }
    compute_graph {}
    compute_graph {}
    pass "P" {
        outputs { color: float4 }
        outputs { extra: float4 }
        vertex { output.position = float4(1.0); }
    }
    resources {}
}""", [(3, "resources", "pipeline"), (5, "variants", "pipeline"),
       (7, "compute_graph", "pipeline"), (10, "outputs", "pass"),
       (13, "resources", "pipeline")]),
            ("module", """module Shared {
    resources { value: float }
    resources { other: float }
    variants {}
    variants {}
}""", [(3, "resources", "module"), (5, "variants", "module")]),
            ("submodule", """module Shared { resources {} variants {} }
submodule Extra extends Shared {
    resources {}
    variants {}
}
pipeline P { import Shared }""", [(3, "resources", "module"), (4, "variants", "module")]),
        ]:
            source = _write_lf(root / f"blocks_{label}.bwsl", text)
            result = _run([compiler, source, "-check", "-errors-json"], root)
            actual = [(d["line"], d["column"], d["message"])
                      for d in json.loads(result.stdout)["diagnostics"]]
            wanted = [(line, text.splitlines()[line - 1].index(keyword) + 1,
                       f"Only one {keyword} block is allowed per {owner}")
                      for line, keyword, owner in expected]
            check(f"duplicate_blocks_{label}", result.returncode != 0 and actual == wanted, result.stdout)

        vertex = "vertex { output.position = float4(1.0); }"
        fragment = "fragment { output.color = float4(1.0); }"
        compute = 'compute "K" [1,1,1] { if (true) { uint n = 7u; } }'
        stage_errors = {
            "vertex": "Only one vertex stage is allowed per pass",
            "fragment": "Only one fragment stage is allowed per pass",
            "compute": "Only one compute block is allowed per pass",
            "mixed": "Compute passes cannot include vertex/fragment stages",
        }
        for label, first, second, error in [
            ("vertex", vertex, vertex, "vertex"),
            ("fragment", fragment, fragment, "fragment"),
            ("inherit", vertex, 'vertex = "Base".vertex', "vertex"),
            ("expression", fragment, "fragment = true ? red() : green()", "fragment"),
            ("null_first", "fragment = null", fragment, "fragment"),
            ("null_second", fragment, "fragment = null", "fragment"),
            ("compute", compute, compute, "compute"),
            ("after_compute", compute, vertex, "mixed"),
            ("before_compute", vertex, compute, "mixed"),
            ("null_compute", "fragment = null", compute, "mixed"),
        ]:
            text = ('pipeline P {\n    pass "P" {\n        ' + first +
                    '\n        ' + second + '\n    }\n    resources {}\n    resources {}\n}')
            source = _write_lf(root / f"stage_{label}.bwsl", text)
            result = _run([compiler, source, "-check", "-errors-json"], root)
            actual = [(d["line"], d["column"], d["message"])
                      for d in json.loads(result.stdout)["diagnostics"]]
            wanted = [(4, 9, stage_errors[error]), (7, 5, "Only one resources block is allowed per pipeline")]
            check(f"stage_conflict_{label}", result.returncode != 0 and actual == wanted, result.stdout)

        for spelling in ("bool", "bool3", "mat2", "mat3", "mat4", "double", "uint64",
                         "texture2D", "sampler", "void", "Unknown"):
            source = _write_lf(root / f"attribute_{spelling}.bwsl",
                               f"pipeline Bad {{ attributes {{ position: {spelling} }} }}")
            result = _run([compiler, source, "-check", "-errors-json"], root)
            diagnostics = json.loads(result.stdout)["diagnostics"]
            check(f"attribute_{spelling}", result.returncode != 0 and len(diagnostics) == 1 and
                  diagnostics[0]["phase"] == "parse" and "Vertex attributes must use" in
                  diagnostics[0]["message"], result.stdout)

        # Point at the second identifier, even with a leading decorator or a
        # trailing '?'. A new block in the same scope does not reset names.
        for label, prefix, name, suffix, message in (
            ("attribute", "pipeline E { attributes { position:float } attributes {",
             "position", ":float3 } }", "Duplicate attribute declaration"),
            ("resource", "pipeline E { resources { seed:float",
             "seed", ":uint } }", "Duplicate resource declaration"),
            ("module_resource", "module M { resources { seed:float",
             "seed", ":float } }", "Duplicate resource declaration"),
            ("module_attribute", "module AttrGroup { attributes { uv:float2 } }\nsubmodule E extends AttrGroup { attributes {",
             "uv", ":float3 } }\npipeline U { import AttrGroup }", "Duplicate attribute declaration"),
            ("resource_use", 'pipeline E { resources { seed:float } pass "P" { use resources { seed,',
             "seed", "? } } }", "Duplicate resource in 'use resources'"),
            ("resource_lists", 'pipeline E { resources { seed:float } pass "P" { use resources { seed? } use resources {',
             "seed", " } } }", "Duplicate resource in 'use resources'"),
            ("attribute_lists", 'pipeline E { attributes { position:float } pass "P" { use attributes { position } use attributes {',
             "position", "? } } }", "Duplicate attribute in 'use attributes'"),
            ("pass_block", "module ResourceBlock { resources { seed:float } make :: () -> pass_block { pass { use resources { seed?,",
             "seed", " } } } }", "Duplicate resource in 'use resources'"),
        ):
            indent = "    @bounds(>=0,<=1) " if label in ("attribute", "resource") else "    "
            source = _write_lf(root / f"duplicate_{label}.bwsl", prefix + "\n" + indent + name + suffix)
            result = _run([compiler, source, "-check", "-errors-json"], root)
            diagnostics = json.loads(result.stdout)["diagnostics"]
            check(f"duplicate_{label}", result.returncode != 0 and len(diagnostics) == 1 and
                  diagnostics[0]["phase"] == "parse" and message in diagnostics[0]["message"] and
                  diagnostics[0]["line"] == prefix.count("\n") + 2 and
                  diagnostics[0]["column"] == len(indent) + 1, result.stdout)

        source = _write_lf(root / "distinct_owners.bwsl", """module A { resources { seed:uint } }
module B { resources { seed:int } }
pipeline E {
    attributes { position:float seed:float }
    resources { seed:float }
    pass "A" { use resources { seed } vertex { output.position = float4(resources.seed); } }
    pass "B" { use resources { seed } vertex { output.position = float4(resources.seed); } }
}
""")
        result = _run([compiler, source, "-check", "-errors-json"], root)
        check("distinct_owners", result.returncode == 0, result.stdout)

        # These spellings share a hash. Only the second attribute is in
        # scope, and reflection must keep its original declaration location.
        for first, second in (("costarring", "liquid"), ("liquid", "costarring")):
            for access in (first, second):
                name = f"pass_use_{second}_{access}"
                source = _write_lf(root / f"{name}.bwsl", f"""pipeline Names {{
    attributes {{ position:float2 {first}:float {second}:float }}
    pass "P" {{
        use attributes {{ position, {second} }}
        vertex {{ output.position = float4(attributes.position, attributes.{access}, 1.0); }}
    }}
}}
""")
                out = root / name
                result = _run([compiler, source, "-metal", "-bindings", "-errors-json", "-o", out], root)
                if access == first:
                    check(name, result.returncode != 0 and
                          "Attribute not declared in 'use attributes'" in result.stdout, result.stdout)
                else:
                    reflection = out / f"{name}.bindings.json"
                    attrs = json.loads(reflection.read_text())["attributes"] if reflection.exists() else []
                    check(name, result.returncode == 0 and
                          [(a["name"], a["location"]) for a in attrs] == [("position", 0), (second, 2)],
                          result.stdout + repr(attrs))

        # A new block continues location numbering. The alias denotes the
        # physical input type in both the generated shader and reflection.
        source = _write_lf(root / "locations.bwsl", """pipeline Locations {
    using Index = uint2
    attributes { position: float3 }
    attributes { weight: float }
    attributes { ids: Index }
    pass "P" {
        use attributes { ids, position, weight }
        vertex { output.position = float4(attributes.position * weight, float(attributes.ids.y)); }
    }
}
""")
        for flag in ("-all", "-spv", "-wgsl", "-gles-direct"):
            out = root / f"locations{flag}"
            result = _run([compiler, source, flag, "-bindings", "-validation", "strict", "-o", out], root)
            if flag == "-wgsl":
                bindings = out / "locations.vert.wgsl.bindings.json"
                inputs = json.loads(bindings.read_text())["inputs"] if bindings.exists() else []
                actual = {a["location"]: a["type"] for a in inputs}
                expected = {0: "FLOAT3", 1: "FLOAT", 2: "UINT2"}
            else:
                bindings = out / "locations.bindings.json"
                attrs = json.loads(bindings.read_text())["attributes"] if bindings.exists() else []
                actual = {a["name"]: (a["location"], a["type"]) for a in attrs}
                expected = {"position": (0, "float3"), "weight": (1, "float"), "ids": (2, "uint2")}
            check(f"attribute_locations{flag}", result.returncode == 0 and actual == expected,
                  f"{result.stdout}\n{actual=}")

        # Pulling three vertex streams shifts the last uniform beyond Metal
        # buffer 30. The second layout also fills every low set-zero gap
        # with textures, so an array has to move without splitting it.
        for layout, gap in (("sparse", "sampler"), ("full", "texture2D")):
            padding = "\n".join(f"unused{i}: texture2D" for i in range(24))
            source = _write_lf(root / f"{layout}.bwsl", f"""pipeline Bindings {{
    attributes {{ position: float x: float y: float }}
    resources {{
        layers: texture2D[3]
        {padding}
        gap: {gap}
        scale: float
        data: buffer<float>
    }}
    pass "P" {{
        use attributes {{ position, x, y }}
        use resources {{ layers, scale, data }}
        vertex {{
            float p = attributes.position + attributes.x + attributes.y;
            output.position = float4(p * resources.scale + resources.data[0]);
        }}
        fragment {{
            output.color = sample_lod(resources.layers[1], float2(0.5), 0.0) * resources.scale;
        }}
    }}
}}""")
            directory = root / layout
            result = _run([compiler, source, "-spv", "-metal", "-bindings", "-validation", "strict",
                           "-o", directory], root)
            if result.returncode:
                check(f"vertex_buffer_{layout}", False, result.stdout)
                continue
            metadata = json.loads((directory / f"{layout}.bindings.json").read_text())
            resources = {r["name"]: r for r in metadata["resources"]}
            scale = resources["scale"]["binding"]
            storage = resources["data"]["binding"]
            texture = resources["layers"]["binding"]
            check(f"vertex_buffer_{layout}", 3 <= scale < 31 and storage == 29 and scale != storage
                  and resources["layers"]["count"] == 3 and scale not in range(texture, texture + 3)
                  and (layout == "full" or texture == 3), str(resources))
            for stage in ("vert", "frag"):
                base = directory / f"{layout}.{stage}"
                metal = Path(f"{base}.metal").read_text()
                buffers = sorted(map(int, re.findall(r"\[\[buffer\((\d+)\)\]\]", metal)))
                descriptors = {}
                for op, args in instructions(Path(f"{base}.spv")):
                    if op == 71 and args[1] in (33, 34):  # OpDecorate Binding / DescriptorSet
                        descriptors.setdefault(args[0], {})[args[1]] = args[2]
                pairs = sorted((d[34], d[33]) for d in descriptors.values())
                expected = [(0, scale)]
                if stage == "vert":
                    expected += [(0, 0), (0, 1), (0, 2), (1, storage)]
                else:
                    expected += [(0, texture)]
                check(f"vertex_buffer_{layout}_{stage}", pairs == sorted(expected)
                      and buffers == (sorted([0, 1, 2, storage, scale]) if stage == "vert" else [scale])
                      and (stage == "vert" or f"[[texture({texture})]]" in metal),
                      f"SPIR-V={pairs} Metal={buffers} reflection={resources}")

        # Standalone fragment compilation still needs the vertex stage's
        # sparse locations, types and interpolation, even with no WGSL output.
        source = _write_lf(root / "select.bwsl", """pipeline Selected {
    pass "Draw" {
        vertex {
            output.position = float4(1.0);
            output.padding = float(input.vertex_id);
            @noperspective output.uv = float2(output.padding, 0.25);
            @flat output.id = input.vertex_id;
        }
        fragment {
            float2 uv = input.uv;
            output.color = float4(uv, float(input.id), 1.0);
        }
    }
    pass "Other" {
        compute "C" [1,1,1] { int x = int(input.global_id.x); }
    }
}
""")
        for flag in ("-spv", "-all", "-gles-direct", "-wgsl"):
            paired = root / f"both{flag}"
            selected = root / f"selected{flag}"
            args = [compiler, source, flag]
            if flag != "-all":
                args.append("-bindings")
            both = _run([*args, "-o", paired], root)
            single = _run([*args, "-o", selected, "-stage", "fragment"], root)
            if flag == "-all":
                for stem, stage in (("Draw.vert", "vertex"), ("Draw.frag", "fragment"), ("Other.comp", "compute")):
                    shader = paired / f"select_{stem}.wgsl"
                    bindings = paired / f"select_{stem}.wgsl.bindings.json"
                    metadata = json.loads(bindings.read_text()) if bindings.is_file() else {}
                    check(f"all_wgsl_{stage}", shader.is_file() and f"@{stage}" in shader.read_text()
                          and metadata.get("target") == "wgsl" and metadata.get("stage") == stage, both.stdout)
            expected = {p.name: p.read_bytes() for p in paired.glob("*.frag*")}
            actual = {p.name: p.read_bytes() for p in selected.glob("*.frag*")}
            extras = [p.name for p in selected.glob("*") if
                      ".frag" not in p.name and p.name != "select_Draw.bindings.json"]
            check(f"fragment_filter{flag}", both.returncode == single.returncode == 0 and
                  bool(expected) and expected == actual and not extras,
                  f"{both.stdout}{single.stdout} unexpected files {extras}")

        # WGSL-only SSA cleanup used to fold the loop into an unconditional
        # discard, making DXC reject the HLSL when WGSL was requested too.
        loop = Path(__file__).resolve().parent / "unsorted" / "loop_switch_case_return.bwsl"
        hlsl = root / "hlsl"
        mixed = root / "mixed"
        first = _run([compiler, loop, "-hlsl", "-o", hlsl], root)
        second = _run([compiler, loop, "-hlsl", "-wgsl", "-o", mixed], root)
        artifact = f"{loop.stem}.frag.hlsl"
        check("mixed_wgsl_preserves_hlsl", first.returncode == second.returncode == 0 and
              (mixed / f"{loop.stem}.frag.wgsl").is_file() and
              (hlsl / artifact).read_bytes() == (mixed / artifact).read_bytes(), first.stdout + second.stdout)

        for label, args in (("missing", []), ("unknown", ["geometry"])):
            result = _run([compiler, source, "-errors-json", "-stage", *args], root)
            check(f"stage_filter_{label}", result.returncode != 0 and
                  "Expected vertex, fragment or compute after -stage" in result.stdout, result.stdout)

        # Locations 0 through 15 are legal. A later name must not alias
        # location 0, even when the fragment only reads the first name.
        names = [f"output.v{i} = {i}.0;" for i in range(18)]
        names.insert(16, "output.v0 = 5.0;")
        lines = ['pipeline Limit {', 'pass "P" {', 'vertex {', 'output.position = float4(1.0);',
                 *names, '}', 'fragment { output.color = float4(input.v0); }', '}', '}']
        source = _write_lf(root / "locations.bwsl", "\n".join(lines))
        overflow_line = lines.index("output.v16 = 16.0;") + 1
        for flag in ("-spv", "-wgsl", "-gles-direct"):
            result = _run([compiler, source, flag, "-check", "-errors-json"], root)
            diagnostics = json.loads(result.stdout)["diagnostics"]
            check(f"varying_limit{flag}", result.returncode != 0 and len(diagnostics) == 1 and
                  diagnostics[0]["severity"] == "error" and diagnostics[0]["code"] == "BWSL1301" and
                  diagnostics[0]["stage"] == "vertex" and diagnostics[0]["line"] == overflow_line,
                  result.stdout)

        def check_lowering_error(name, shader, body, expected):
            body_line = shader.splitlines().index("        BODY") + 1
            source = _write_lf(root / f"{name}.bwsl", shader.replace("BODY", body))
            result = _run([compiler, source, "-check", "-validation", "off", "-errors-json"], root)
            try:
                errors = [d for d in json.loads(result.stdout)["diagnostics"] if d["severity"] == "error"]
            except (ValueError, KeyError):
                errors = []
            check(name, result.returncode != 0 and len(errors) == 1 and
                  errors[0].get("line") == body_line and expected in errors[0]["message"], result.stdout)

        pattern = """pipeline Pattern {
    constraint V = float2 | float3;
    pick :: (V v) -> float {
        BODY
    }
    pass "P" { compute "C" [1,1,1] {
        float result = pick(float3(1.0));
    } }
}"""
        for name, arm, message in (
            ("duplicate", "float2: 1.0 float2: 2.0", "Duplicate type pattern arm"),
            ("defaults", "default: 1.0 default: 2.0", "Duplicate default arm"),
            ("impossible", "int: 1.0", "cannot match any parameter constraint"),
            ("empty", "float2: {} float3: 1.0", "return a value on every reachable path"),
            ("bare", "default: { return; }", "return a value on every reachable path"),
            ("partial", "float3: { if (v.x > 0.0) { return 1.0; } }",
             "return a value on every reachable path"),
        ):
            check_lowering_error(f"type_pattern_{name}", pattern, arm, message)
        invocation = "float result = pick(float3(1.0));"
        check_lowering_error("type_pattern_missing",
                             pattern.replace("BODY", "float2: 2.0").replace(invocation, "BODY"),
                             invocation, "no matching type pattern in 'pick' for float3")
        void_pattern = pattern.replace("-> float", "-> void").replace("float result = ", "")
        check_lowering_error("type_pattern_void_block", void_pattern,
                             "default: { return 1.0; }", "cannot return a value")
        check_lowering_error("type_pattern_void_expression", void_pattern,
                             "default: 1.0", "cannot return a value")

        # Invalid interface values used to reach a backend or silently
        # disappear. Check their source locations even with validation off.
        for stage, cases in (
            ("vertex", (
                ("array", "float[2] a = {1.0, 2.0}; output.a = a;", "cannot assign a whole array"),
                ("pointer", "int k = 1; output.p = ^k;", "cannot store a pointer"),
                ("mask", "output.bits = int2(1) == int2(2);", "varyings must be numeric"),
                ("matrix", "output.m = mat3(1.0);", "varyings must be numeric"),
                ("unknown_read", "output.a = float4(1.0); output.b = output.typo;",
                 "output.typo is read before its first assignment"),
                ("unknown_update", "output.a = float4(1.0); output.b += output.a;",
                 "output.b is read before its first assignment"),
                ("scalar_swizzle", "output.a = 1.0; output.a.z = 2.0;", "scalar only has"),
            )),
            ("fragment", (
                ("bool", "output.color = true;", "fragment color outputs must be numeric"),
                ("struct", "output.color = Pair(1.0, 2.0);", "fragment color outputs must be numeric"),
                ("matrix", "output.color = mat2(1.0);", "fragment color outputs must be numeric"),
                ("unknown_read", "output.color = output.typo;", "undeclared output"),
                ("width", "output.color = float2(1.0); output.color = float4(0.0);",
                 "first assigned as float2, now assigned float4"),
                ("type", "output.color = 1; output.color = 2u;", "first assigned as int, now assigned uint"),
                ("swizzle", "output.color = uint2(1u); output.color.z = 1u;", "out of range for UINT2"),
            )),
            ('compute "C" [1,1,1]', (
                ("store", "output.value = 1;", "output.* is not available in compute"),
                ("swizzle", "output.color.xy = float2(1.0);", "output.* is not available in compute"),
                ("load", "float x = output.color.x;", "output.* is not available in compute"),
                ("varying", "float x = input.value;", "input.value is not available in compute"),
            )),
        ):
            shader = """pipeline StageValues {
    struct Pair { float a; float b; }
    pass "P" { STAGE {
        BODY
    } }
}
""".replace("STAGE", stage)
            for name, body, expected in cases:
                check_lowering_error(f"stage_{stage.split()[0]}_{name}", shader, body, expected)

        # A legacy color has the type of its first write. Reading it as
        # float4 on a later update used to emit mismatched loads and stores.
        for kind in ("int", "uint", "float", "int2", "uint3", "float2"):
            source = _write_lf(root / f"color_{kind}.bwsl", f"""pipeline Color {{
    pass "P" {{
        vertex {{ output.position = float4(1.0); }}
        fragment {{
            output.color = {kind}(2);
            {kind} copy = output.color;
            output.color += copy;
            output.color++;
        }}
    }}
}}
""")
            for policy in ("default", "off"):
                flags = [] if policy == "default" else ["--optimizations", "off"]
                result = _run([compiler, source, "-spv", "-wgsl", "-validation", "strict",
                               "-o", root, *flags], root)
                check(f"color_read_{kind}_{policy}", result.returncode == 0, result.stdout)

        # Constant coordinates are checked before flattening, even when
        # the resulting linear index would refer to a different valid row.
        grid = """pipeline Grid {
    resources { data: cbuffer<float[2][3]> }
    pass "P" { use resources { data } vertex {
        BODY
        output.position = float4(1.0);
    } }
}
"""
        for name, indices, expected in (
            ("row", "[2][0]", "index 2 is out of bounds for array of length 2"),
            ("column", "[0][1 + 2]", "index 3 is out of bounds for array of length 3"),
            ("partial", "[1]", "expected one index for each array dimension"),
        ):
            check_lowering_error(f"uniform_{name}", grid, f"float x = resources.data{indices};", expected)

        for name, declaration, expected in (
            ("array_element", "buffer<float[2]>", "storage buffer element cannot be an array"),
            ("texture_element", "buffer<texture2D>", "cannot be a buffer element"),
            ("sampler_element", "cbuffer<sampler>", "cannot be a buffer element"),
            ("image_element", "cbuffer<image2D[2]>", "cannot be a buffer element"),
            ("uniform_extent", "float[65536][65536]", "256k elements"),
            ("uniform_rank", "float" + "[1]" * 256, "255 dimensions"),
        ):
            source = _write_lf(root / f"{name}.bwsl", f"pipeline Bad {{ resources {{ data: {declaration} }} }}")
            result = _run([compiler, source, "-check", "-errors-json"], root)
            diagnostics = json.loads(result.stdout)["diagnostics"]
            check(name, result.returncode != 0 and len(diagnostics) == 1 and
                  diagnostics[0]["phase"] == "parse" and expected in diagnostics[0]["message"], result.stdout)

        # Resource declaration 255 is reserved as the missing index. A
        # module must reject it before pass mappings can wrap back to 0.
        fields = "\n".join(f"item{i}: float" for i in range(256))
        for owner in ("pipeline", "module"):
            source = _write_lf(root / f"too_many_{owner}.bwsl",
                               f"{owner} Limits {{ resources {{ {fields} }} }}")
            result = _run([compiler, source, "-check", "-errors-json"], root)
            diagnostics = json.loads(result.stdout)["diagnostics"]
            check(f"{owner}_resource_capacity", result.returncode != 0 and len(diagnostics) == 1 and
                  "resource declarations exceed the supported limit of 255" in diagnostics[0]["message"],
                  result.stdout)

        # A compound store needs a read and a write, but a bad subscript
        # must be reported just once at the original index.
        indexed = """pipeline Indices {
    struct Pair { float x; float y; }
    enum Mode { Idle, Active(float x) }
    resources { data: buffer<Pair> numbers: buffer<float> vectors: buffer<float4> }
    pass "P" { use resources { data, numbers, vectors } compute "C" [1, 1, 1] {
        float2 v = float2(1.0, 2.0);
        mat2 m = mat2(1.0);
        BODY
    } }
}
"""
        for name, body, expected in (
            ("negative_load", "float x = resources.numbers[-1];", "storage buffer index cannot be negative"),
            ("negative_store", "resources.numbers[0 - 1] = 2.0;", "storage buffer index cannot be negative"),
            ("negative_field", "resources.data[-1].x++;", "storage buffer index cannot be negative"),
            ("negative_field_read", "float x = resources.data[-1].y;", "storage buffer index cannot be negative"),
            ("pointer_load", "float^ p = ^v.x; float x = p[0];", "cannot index a pointer"),
            ("pointer_store", "float^ p = ^v.x; p[0] = 1.0;", "cannot index a pointer"),
            ("struct", "Pair p; p[1] = p;", "cannot index a struct"),
            ("struct_read", "Pair p; Pair q = p[1];", "cannot index a struct"),
            ("enum", "Mode m0 = Mode::Active(1.0); Mode n = m0[0];", "cannot index a struct or enum"),
            ("vector_update", "v[0xffffffffu] += 1.0;", "index 4294967295 is out of bounds"),
            ("matrix_column", "m[2][0] = 1.0;", "index 2 is out of bounds for mat2"),
            ("matrix_type", "m[true][0] = 1.0;", "index must be an int or uint"),
            ("mixed_shift", "float x = v[2 << 1u];", "index 4 is out of bounds"),
        ):
            check_lowering_error(f"index_{name}", indexed, body, expected)

        for name, body, expected in (
            ("array", "float[2] a = {1.0, 2.0}; a[0].g = 4.0;", "a scalar only has"),
            ("field", "Pair p = Pair(1.0, 2.0); p.y.z = 3.0;", "a scalar only has"),
            ("lane", "float a = v[0].b;", "a scalar only has"),
            ("storage", "resources.numbers[0].y = 1.0;", "a scalar only has"),
            ("storage_range", "resources.vectors[0].wz.z = 1.0;", "out of range for FLOAT2"),
            ("storage_index", "resources.vectors[0].wz[2] = 1.0;", "out of bounds for float2"),
            ("storage_duplicate", "resources.vectors[0].yw.xx = v;", "duplicate components"),
            ("storage_repeated", "resources.vectors[0].ww.y = 1.0;", "duplicate components"),
            ("storage_invalid", "resources.vectors[0].xyz.xr = v;", "invalid swizzle"),
            ("repeated", "float2 a = v.x.xx;", "a scalar only has"),
            ("pointer", "float a = 1.0; float^ p = ^a; float b = p.r;", "dereference a pointer"),
            ("pointer_write", "float a = 1.0; float^ p = ^a; p.x = 2.0;", "dereference a pointer"),
            ("mixed", "v.xr = float2(1.0);", "invalid swizzle"),
            ("unknown", "float a = 1.0; a.missing = 2.0;", "invalid swizzle"),
        ):
            check_lowering_error(f"component_{name}", indexed, body, expected)

        # GPU results alone cannot tell a component store from an
        # unnecessary read/modify/write of the entire storage vector.
        source = _write_lf(root / "lanes.bwsl", """pipeline LaneStore {
    struct Sample {
        float4 value;
        edit :: (uint i) -> void {
            value.wzy[i] = 7.0;
            self.value.xy.yx = float2(2.0, 3.0);
        }
    }
    resources { samples: buffer<Sample> vectors: buffer<float4> }
    pass "P" {
        use resources { samples, vectors }
        compute "C" [3, 1, 1] {
            uint i = input.global_id.x;
            resources.samples[i].edit(i);
            resources.vectors[i].wxy.zx = float2(4.0, 5.0);
        }
    }
}
""")
        result = _run([compiler, source, "-spv", "-validation", "strict", "-o", root], root)
        binary = root / "lanes.comp.spv"
        ops = list(instructions(binary)) if result.returncode == 0 and binary.exists() else []
        floats = {a[0] for op, a in ops if op == 22}  # OpTypeFloat
        pointers = {a[0]: a[2] for op, a in ops if op == 32 and a[1] == 12}  # StorageBuffer
        chains = {a[1]: pointers[a[0]] for op, a in ops if op == 65 and a[0] in pointers}
        loads = [a[2] for op, a in ops if op == 61 and a[2] in chains]
        stores = [chains[a[0]] for op, a in ops if op == 62 and a[0] in chains]
        check("storage_component_stores", not loads and len(stores) == 5 and set(stores) == floats,
              f"{result.stdout}\n{loads=} {stores=} {floats=}")

        # A known name with the wrong arguments used to fall through to an
        # invalid constructor or an unlocated "Function not found" message.
        overload_shader = """pipeline Calls {
    double :: (float x) -> float { return x * 2.0; }
    pick :: (float x) -> float { return x; }
    pick :: (float x, float y, float z) -> float { return z; }
    T :: (float x) -> float { return x; }
    pass "P" { vertex {
        BODY
        output.position = float4(1.0);
    } }
}
"""
        for name, body, expected in (
            ("double_arity", "float x = double(1.0, 2.0);", "'double' expects 1 argument, got 2"),
            ("double_fallback", "float x = double(true);", "cannot implicitly convert double to float"),
            ("placeholder_arity", "float x = T();", "'T' expects 1 argument, got 0"),
            ("multiple_arities", "float x = pick(1.0, 2.0);", "no overload of 'pick' accepts 2 arguments"),
            ("wide_scalar_narrowing", "float x = int64(1);", "cannot implicitly convert int64 to float"),
            ("wide_vector_narrowing", "float2 x = double2(1.0);", "cannot implicitly convert double2 to float2"),
            ("wide_matrix_narrowing", "mat2 x = dmat2(1.0);", "cannot implicitly convert dmat2 to mat2"),
        ):
            check_lowering_error(name, overload_shader, body, expected)

        # A handle and an ordinary uint can have identical IR operands.
        # Check both direct bindings and parameters inside an inlined helper.
        handle_shader = """pipeline Handles {
    struct Pair { float a; float b; }
    enum Item { Empty, Value(uint x) }
    resources {
        tex: texture2D samp: sampler img: image2D result: buffer<float4>
        tiles: texture2D[4] volume: texture3D layers: texture2DArray sky: textureCube
    }
    fetch :: (texture2D t, sampler s, uint i) -> float4 {
        BODY
        return sample_lod(t, s, float2(0.5), 0.0);
    }
    pass "P" {
        use resources { tex, samp, img, result, tiles, volume, layers, sky }
        compute "C" [1, 1, 1] {
            resources.result[0] = fetch(resources.tex, resources.samp, input.global_id.x);
        }
    }
}
"""
        for name, body, expected in (
            ("texture_arithmetic", "float x = t + 1.0;", "matching resource parameter"),
            ("sampler_bitcast", "uint x = asuint(s);", "matching resource parameter"),
            ("texture_unary", "float x = -resources.tex;", "matching resource parameter"),
            ("sampler_condition", "if (s) { return float4(1.0); }", "matching resource parameter"),
            ("image_value", "float x = resources.img;", "target of store()"),
            ("texture_from_number", "texture2D(1u);", "must come from resource bindings"),
            ("matrix_from_sampler", "mat2 x = mat2(s);", "matrix constructor requires numeric"),
            ("struct_from_texture", "Pair x = Pair(t, 2.0);", "cannot be stored as a value"),
            ("enum_from_sampler", "Item x = Item::Value(s);", "cannot be stored as a value"),
            ("numeric_texture", "texture_size(0u);", "must be a sampled texture"),
            ("sampler_texture", "texture_levels(s);", "must be a sampled texture"),
            ("texture_lod", "texture_size(t, resources.tex);", "expected a numeric argument"),
            ("missing_coordinates", "sample_lod(t, s, 0.0);", "expects 4 arguments"),
            ("extra_sample_argument", "sample_lod(t, float2(0.0), 0.0, 1.0);", "expects 3 arguments"),
            # One source call has one error, even with a branch per texture.
            ("array_sample_argument", "sample_lod(resources.tiles[i], s, 0.0);", "expects 4 arguments"),
            ("array_sample_index", "texture_size(resources.tiles[1.0]);", "index must be an int or uint"),
            ("numeric_image", "store(1u, int2(0), float4(1.0));", "writes to a storage image"),
            ("image_dimensions", "store(resources.img, int3(0), float4(1.0));", "requires int2"),
            ("image_texel", "store(resources.img, int2(0), 1.0);", "requires float4"),
            ("sample_width", "sample_lod(t, s, float3(0.5), 1.0);", "requires float2"),
            ("sample_kind", "sample_lod(t, int2(0), 1.0);", "requires float2"),
            ("sample_level", "sample_lod(t, s, float2(0.5), true);", "requires a numeric scalar"),
            ("sample_gradient", "sample_grad(t, float2(0.5), float2(0.0), float3(0.0));", "requires float2"),
            ("texture_offset", "sample_lod_offset(t, s, float2(0.5), 0, int3(0));", "requires int2"),
            ("texture_mip", "texture_size(t, 0.0);", "requires an int or uint mip level"),
            ("load_coordinate", "load(t, s, float2(0.0), 0);", "requires int2"),
            ("load_level", "load(t, int2(0), int2(0));", "requires an int or uint mip level"),
            ("gather_component", "gather(t, float2(0.5), 4);", "constant integer from 0 through 3"),
            ("gather_dynamic", "gather(t, s, float2(0.5), i);", "constant integer from 0 through 3"),
            ("gather_volume", "gather(resources.volume, float3(0.5), 1);", "3D textures do not support"),
            ("array_gradient", "sample_grad(resources.layers, float3(0.5), float3(0.0), float3(0.0));",
             "requires float2"),
            ("cube_load", "load(resources.sky, int3(0), 0);", "cube textures do not support"),
        ):
            check_lowering_error(name, handle_shader, body, expected)

        # A long chain of constants needs just the final value at runtime.
        # Lowering each arithmetic tree used to run out of uint operands.
        chain = ["const uint v0 = 7u;"]
        expected = 7
        for i in range(1, 1025):
            expr = f"v{i - 1}"
            for j in range(4):
                expr = f"({expr} * 3u + {i + j}u)"
                expected = (expected * 3 + i + j) & 0xFFFFFFFF
            chain.append(f"const uint v{i} = {expr};")
        src = _write_lf(root / "const_chain.bwsl", """pipeline ConstChain {
    resources { output: buffer<uint> }
    pass "P" {
        use resources { output }
        compute "C" [1, 1, 1] {
""" + "\n".join(chain) + """
            resources.output[0] = v1024;
        }
    }
}
""")
        out = root / "const_chain"
        res = _run([compiler, src, "-spv", "-wgsl", "-validation", "strict", "-o", out], root)
        wgsl = out / "const_chain.comp.wgsl"
        check("const_chain", res.returncode == 0 and wgsl.exists() and
              f"{expected}u" in wgsl.read_text(encoding="utf-8"), res.stdout)

        # An unpatched exit used to branch back to the shader entry block
        # after 32 exits of either kind. Nested loops must also preserve the
        # exit sites that the outer loop emitted before entering the inner one.
        for name, body in (
            ("many_breaks", "loop (2) { " + "".join(
                f"break if (i == {v}u); " for v in range(64)) + "result++; }"),
            ("many_skips", "loop (2) { " + "".join(
                f"skip if (i == {v}u); " for v in range(64)) + "result++; }"),
            ("nested_exits", "loop (1) { result++; break if (i == 1u); " * 24 +
             "result += 2; " + "skip if (i == 0u); } " * 24),
        ):
            src = _write_lf(root / f"{name}.bwsl", f"""pipeline Exits {{
    resources {{ output: buffer<int> }}
    pass "P" {{
        use resources {{ output }}
        compute "C" [2, 1, 1] {{
            uint i = input.global_id.x;
            int result = 0;
            {body}
            resources.output[i] = result;
        }}
    }}
}}
""")
            res = _run([compiler, src, "-spv", "-validation", "strict", "-o", root / name], root)
            check(name, res.returncode == 0, res.stdout)

        # A long alias chain used to stop at 16 in lowering and at 32 in
        # reference indexing. Keep the chain in the source for both passes.
        aliases = "\n".join(f"    using M{i} = M{i - 1}" for i in range(1, 65))
        src = _write_lf(root / "alias_chain.bwsl", f"""pipeline AliasChain {{
    enum Mode : uint {{ Bright = 23u, Dark = 42u }}
    using M0 = Mode
{aliases}
    resources {{ output: buffer<uint> }}
    pass "P" {{
        use resources {{ output }}
        compute "C" [1, 1, 1] {{
            M64 value = M64::Bright;
            resources.output[0] = uint(value);
        }}
    }}
}}
""")
        out = root / "alias_chain"
        res = _run([compiler, src, "-spv", "-wgsl", "-validation", "strict", "-o", out], root)
        wgsl = (out / "alias_chain.comp.wgsl").read_text() if res.returncode == 0 else ""
        check("enum_alias_chain", res.returncode == 0 and "23u" in wgsl, res.stdout + wgsl)

        # Switch and label tables grow independently. The outer switch must
        # retain its own targets when a nested arm grows both tables.
        labels = ", ".join(f"{i}u" for i in range(1, 1025))
        many = "switch (i) { case 0u: n++; default: n += 2u; }\n" * 24
        for name, body in (
            ("wide_switch", f"switch (i) {{ case {labels}: n++; default: n += 2u; }}"),
            ("many_switches", many),
            ("growing_switch", f"""switch (i) {{
                case 0u: {many}
                case {labels}: n += 3u;
                default: n += 4u;
            }}"""),
        ):
            src = _write_lf(root / f"{name}.bwsl", f"""pipeline SwitchTables {{
    resources {{ output: buffer<uint> }}
    pass "P" {{
        use resources {{ output }}
        compute "C" [2, 1, 1] {{
            uint i = input.global_id.x;
            uint n = 0u;
            {body}
            resources.output[i] = n;
        }}
    }}
}}
""")
            out = root / name
            res = _run([compiler, src, "-spv", "-wgsl", "-validation", "strict", "-o", out], root)
            wgsl = (out / f"{name}.comp.wgsl").read_text() if res.returncode == 0 else ""
            check(name, res.returncode == 0 and "switch (" in wgsl and
                  (name == "many_switches" or "1023u, 1024u:" in wgsl), res.stdout + wgsl)

        src = _write_lf(root / "alias_payload.bwsl", """pipeline Payload {
    enum Item { None, Some(uint value) }
    using Option = Item
    pass "P" { compute "C" [1, 1, 1] { Option item = Option::Some(); } }
}
""")
        res = _run([compiler, src, "-spv", "-o", root / "alias_payload"], root)
        check("enum_alias_payload_arity", res.returncode != 0 and
              "enum variant constructor expects 1 argument(s), got 0" in res.stdout, res.stdout)

        # 1. Uniform struct with >32 members (36 float4 fields).
        fields = "\n".join(f"        float4 f{i};" for i in range(36))
        src = _write_lf(root / "big_struct.bwsl", f"""pipeline BigStruct {{
    struct Big {{
{fields}
    }}
    attributes {{ position: float3 }}
    resources {{ s: Big }}
    pass "Main" {{
        use attributes {{ position }}
        use resources {{ s }}
        outputs {{ color: float4 }}
        vertex {{ output.position = float4(attributes.position, 1.0); }}
        fragment {{ output.color = resources.s.f0 + resources.s.f32 + resources.s.f35; }}
    }}
}}
""")
        out = root / "out_big"
        out.mkdir()
        res = _run([compiler, src, "-spv", "-gles", "-validation", "strict", "-o", out], root)
        check("struct_over_32_fields", res.returncode == 0, res.stdout)


        # Vulkan requires flat integer fragment inputs. Check both ends of
        # the link and make sure the neighboring float keeps its default.
        stem = "test_raster_integer_varyings"
        fixture = Path(__file__).resolve().parent / "equivalence" / f"{stem}.bwsl"
        out = root / stem
        result = _run([compiler, fixture, "-spv", "-gles-direct", "-o", out], root)
        for stage, direction in (("vert", "out"), ("frag", "in")):
            spv = out / f"{stem}.{stage}.spv"
            gles = out / f"{stem}.{stage}"
            ops = list(instructions(spv)) if spv.is_file() else []
            # OpDecorate (71) takes the target ID, then Flat (14) or Location (30).
            flat = {a[0] for op, a in ops if op == 71 and a[1] == 14}
            slots = {a[2] for op, a in ops if op == 71 and a[1] == 30 and a[0] in flat}
            text = gles.read_text(encoding="utf-8") if gles.is_file() else ""
            check(f"flat_integer_varyings_{stage}",
                  result.returncode == 0 and slots == {0, 1} and
                  f"flat {direction} ivec2 v_pair;" in text and f"flat {direction} uint v_id;" in text and
                  f"flat {direction} float v_factor;" not in text, result.stdout or text)

        # Check both signednesses and all-ones keys after several table
        # growths. Synthesized SPIR-V constants must also be interned.
        ops = "\n".join(f"a += {i}u; b += {i}; a ^= 100000u;" for i in range(1, 300))
        src = _write_lf(root / "pool.bwsl", """pipeline Pool {
    resources { output: buffer<uint> }
    pass "P" {
        use resources { output }
        compute "C" [1, 1, 1] {
            uint a = input.global_id.x;
            int b = int(a);
""" + ops + """
            a ^= 0xffffffffu;
            resources.output[0] = a + uint(b);
            resources.output[1] = a & 0xffffffffu;
        }
    }
}
""")
        out = root / "pool"
        res = _run([compiler, src, "-spv", "-debug-info", "--optimizations", "off",
                    "-validation", "strict", "-o", out], root)
        if res.returncode:
            check("typed_scalar_constant_pool", False, res.stdout)
        else:
            code = list(instructions(out / "pool.comp.spv"))
            # OpTypeInt carries the signedness. OpConstant carries the bits.
            types = {args[0]: args[2] for op, args in code if op == 21}
            constants = [(types[args[0]], args[2]) for op, args in code
                         if op == 43 and args[0] in types]
            expected = {(sign, i) for sign in (0, 1) for i in range(1, 300)}
            expected.add((0, 100000))
            expected.add((0, 0xFFFFFFFF))
            check("typed_scalar_constant_pool", expected <= set(constants) and
                  len(constants) == len(set(constants)), f"{len(constants)} constants, "
                  f"{len(set(constants))} unique, {len(expected - set(constants))} missing")

        # Both dimensions of the struct metadata can outgrow their old
        # capacities. Registering nested types also grows the tables while
        # the outer struct's layout is still being computed.
        for nested in (False, True):
            name = "many_nested_structs" if nested else "wide_uniform"
            count = 80 if nested else 300
            types = "\n".join(
                f"    struct T{i} {{ float a; float b; float c; float4[2] values; }};"
                for i in range(count)) if nested else ""
            fields = "\n".join(f"        T{i} e{i};" if nested else f"        float4 e{i};"
                               for i in range(count))
            suffix = ".values[uint(input.position.x) % 2u]" if nested else ""
            src = _write_lf(root / f"{name}.bwsl", f"""pipeline Growth {{
{types}
    struct Params {{
{fields}
    }};
    resources {{ data: Params }}
    pass "P" {{
        use resources {{ data }}
        vertex {{ output.position = float4(0.0, 0.0, 0.0, 1.0); }}
        fragment {{
            output.color = resources.data.e0{suffix} + resources.data.e{count-1}{suffix};
        }}
    }}
}}
""")
            out = root / name
            out.mkdir()
            res = _run([compiler, src, "-spv", "-glsl", "-wgsl", "-validation", "strict",
                        "-o", out], root)
            ok = res.returncode == 0
            detail = res.stdout
            if ok:
                ops = list(instructions(out / f"{name}.frag.spv"))
                # OpTypeStruct operands are the result ID and member types.
                parents = [args[0] for op, args in ops if op == 30 and len(args) == count + 1]
                offsets = {args[1]: args[3] for op, args in ops if op == 72 and
                           args[0] in parents and args[2] == 35}  # Offset
                stride = 48 if nested else 16
                expected = {i: i * stride for i in range(count)}
                glsl = (out / f"{name}.frag").read_text(encoding="utf-8")
                wgsl = (out / f"{name}.frag.wgsl").read_text(encoding="utf-8")
                ok = (len(parents) == 1 and offsets == expected and
                      f".e{count-1}" in glsl and f"array<vec4<u32>, {count * stride // 16}>" in wgsl)
                detail = f"{len(parents)} parent structs, {len(offsets)} offsets, last={offsets.get(count-1)}"
            check(name, ok, detail)

        # 2. Module function with >16 parameters (20 float parameters).
        params = ", ".join(f"float p{i}" for i in range(20))
        expr = " + ".join(f"p{i}" for i in range(20))
        args = ", ".join(f"{float(i)}" for i in range(20))
        _write_lf(mods / "ManyParams.bwsl", f"""module ManyParams {{
    fn20 :: ({params}) -> float {{ return {expr}; }}
}}
""")
        src = _write_lf(root / "many_params.bwsl", f"""pipeline ManyParamsPipe {{
    import ManyParams
    attributes {{ position: float3 }}
    pass "Main" {{
        use attributes {{ position }}
        outputs {{ color: float4 }}
        vertex {{ output.position = float4(attributes.position, 1.0); }}
        fragment {{ output.color = float4(ManyParams::fn20({args}), 0.0, 0.0, 1.0); }}
    }}
}}
""")
        out = root / "out_params"
        out.mkdir()
        res = _run([compiler, src, "-modules", mods, "-gles", "-validation", "strict", "-o", out], root)
        check("function_over_16_params", res.returncode == 0, res.stdout)

        # 2b. Generic function with >16 parameters exercises the large argument path.
        gparams = ", ".join(f"T p{i}" for i in range(18))
        gexpr = " + ".join(f"p{i}" for i in range(18))
        gargs = ", ".join(f"{float(i)}" for i in range(18))
        src = _write_lf(root / "generic_many_params.bwsl", f"""pipeline GenericManyParams {{
    constraint T = float | int;
    attributes {{ position: float3 }}
    pass "Main" {{
        use attributes {{ position }}
        outputs {{ color: float4 }}
        gsum :: ({gparams}) -> T {{ return {gexpr}; }}
        vertex {{ output.position = float4(attributes.position, 1.0); }}
        fragment {{ output.color = float4(gsum({gargs}), 0.0, 0.0, 1.0); }}
    }}
}}
""")
        out = root / "out_gparams"
        out.mkdir()
        res = _run([compiler, src, "-gles", "-validation", "strict", "-o", out], root)
        check("generic_over_16_params", res.returncode == 0, res.stdout)

        # 2c. Generic return type matching parameter index 256 avoids s8 wrap.
        g257_params = ", ".join([*(f"int p{i}" for i in range(256)), "F tail"])
        g257_args = ", ".join([*(str(i) for i in range(256)), "float2(0.5, 0.25)"])
        src = _write_lf(root / "generic_return_256.bwsl", f"""pipeline GenericReturn256 {{
    constraint F = float2;
    attributes {{ position: float3 }}
    pass "Main" {{
        use attributes {{ position }}
        outputs {{ color: float4 }}
        pickTail :: ({g257_params}) -> F {{ return tail; }}
        vertex {{ output.position = float4(attributes.position, 1.0); }}
        fragment {{
            float2 v = pickTail({g257_args});
            output.color = float4(v.x, v.y, 0.0, 1.0);
        }}
    }}
}}
""")
        out = root / "out_g257"
        out.mkdir()
        res = _run([compiler, src, "-gles", "-validation", "strict", "-o", out], root)
        frag_text = (out / "generic_return_256.frag").read_text() if res.returncode == 0 else ""
        check(
            "generic_return_param_index_256",
            res.returncode == 0 and "0.5" in frag_text and "0.25" in frag_text,
            frag_text if res.returncode == 0 else res.stdout,
        )

        # 3a. Module scalar, vector, and array constants declared below use.
        _write_lf(mods / "ConstOrder.bwsl", """module ConstOrder {
    getAll :: (int i) -> float4 {
        return float4(SCALAR_C, VEC_C.x, VEC_C.y, ARR_C[i]);
    }
    const float SCALAR_C = 1.5;
    const float2 VEC_C = float2(2.0, 3.0);
    const float[2] ARR_C = { 4.0, 5.0 };
}
""")
        src = _write_lf(root / "const_order.bwsl", """// PIPELINE_MARKER
pipeline ConstOrderPipe {
    import ConstOrder
    attributes { position: float3 }
    resources { idx: int }
    pass "Main" {
        use attributes { position }
        use resources { idx }
        outputs { color: float4 }
        vertex { output.position = float4(attributes.position, 1.0); }
        fragment { output.color = ConstOrder::getAll(resources.idx); }
    }
}
""")
        out = root / "out_const"
        out.mkdir()
        res = _run([compiler, src, "-modules", mods, "-gles", "-validation", "strict", "-o", out], root)
        check("module_const_used_above_decl", res.returncode == 0, res.stdout)

        # 3b. Unknown identifier inside a module reports the real name.
        _write_lf(mods / "BadIdent.bwsl", """module BadIdent {
    badFn :: () -> float {
        return NO_SUCH_NAME;
    }
}
""")
        src = _write_lf(root / "bad_ident.bwsl", """// PIPELINE_MARKER_MUST_NOT_LEAK
pipeline BadIdentPipe {
    import BadIdent
    attributes { position: float3 }
    pass "Main" {
        use attributes { position }
        outputs { color: float4 }
        vertex { output.position = float4(attributes.position, 1.0); }
        fragment { output.color = float4(BadIdent::badFn(), 0.0, 0.0, 1.0); }
    }
}
""")
        res = _run([compiler, src, "-modules", mods, "-gles", "-check"], root)
        ok = (
            res.returncode != 0
            and "NO_SUCH_NAME" in res.stdout
            and "PIPELINE_MARKER_MUST_NOT_LEAK" not in res.stdout
        )
        check("module_unknown_identifier_diagnostic", ok, res.stdout)

        # 4. Module pass_block keeps real varying names and resolves pass helpers.
        _write_lf(mods / "PassBlockMod.bwsl", """module PassBlockMod {
    myBlock :: () -> pass_block {
        pass {
            outputs { color: float4 }
            helper :: (float3 v) -> float3 { return v * 0.5; }
            vertex {
                output.myVarying = float3(1.0, 2.0, 3.0);
                output.position = float4(0.0, 0.0, 0.0, 1.0);
            }
            fragment {
                output.color = float4(helper(input.myVarying), 1.0);
            }
        }
    }
}
""")
        src = _write_lf(root / "mod_pass_block.bwsl", """pipeline ModPassBlock {
    import PassBlockMod
    attributes { position: float3 }
    pass "Main" = PassBlockMod::myBlock();
}
""")
        out = root / "out_pb"
        out.mkdir()
        res = _run([compiler, src, "-modules", mods, "-gles", "-validation", "strict", "-o", out], root)
        vert_text = (out / "mod_pass_block.vert").read_text() if res.returncode == 0 else ""
        frag_text = (out / "mod_pass_block.frag").read_text() if res.returncode == 0 else ""
        ok = (
            res.returncode == 0
            and "out vec3 v_myVarying;" in vert_text
            and "in vec3 v_myVarying;" in frag_text
        )
        check("module_pass_block_varying_and_helper", ok, res.stdout or vert_text + "\n" + frag_text)

        # 5. Nested uniform struct array indexed by a variable doesn't copy the struct.
        src = _write_lf(root / "nested_uniform_array.bwsl", """pipeline NestedUniformArray {
    struct Deep {
        float4[8] vals;
    }
    struct Terrain {
        float4[8] dens;
        Deep deep;
        float4 a;
        float4 b;
        float4 c;
    }
    struct Cam {
        Terrain terrain;
    }
    attributes { position: float3 }
    resources {
        cam: Cam
        n: int
    }
    pass "Main" {
        use attributes { position }
        use resources { cam, n }
        outputs { color: float4 }
        vertex { output.position = float4(attributes.position, 1.0); }
        fragment {
            float4 acc = resources.cam.terrain.a;
            for (int i = 0; i < resources.n; i++) {
                acc += resources.cam.terrain.dens[2 * i];
                acc += resources.cam.terrain.deep.vals[i];
            }
            output.color = acc;
        }
    }
}
""")
        out = root / "out_nested"
        out.mkdir()
        res = _run([compiler, src, "-gles", "-validation", "strict", "-o", out], root)
        frag_text = (out / "nested_uniform_array.frag").read_text() if res.returncode == 0 else ""
        has_struct_copy = bool(re.search(r"\bTerrain\s+_\d+\s*=", frag_text))
        has_direct_index = (
            "bwsl_u_cam.terrain.dens[" in frag_text
            and "bwsl_u_cam.terrain.deep.vals[" in frag_text
        )
        check(
            "nested_uniform_struct_array_no_copy",
            res.returncode == 0 and not has_struct_copy and has_direct_index,
            res.stdout or frag_text,
        )

        # 6. Attribute reflection uses declaration locations in vert.json and bindings.json.
        src = _write_lf(root / "attr_locations.bwsl", """pipeline AttrLocations {
    attributes {
        position: float3
        unused: float2
        color: float4
    }
    pass "Main" {
        use attributes { position, color }
        outputs { outColor: float4 }
        vertex {
            output.c = attributes.color;
            output.position = float4(attributes.position, 1.0);
        }
        fragment { output.outColor = input.c; }
    }
}
""")
        out = root / "out_attr"
        out.mkdir()
        res = _run([compiler, src, "-gles", "-bindings", "-o", out], root)
        ok = False
        detail = res.stdout
        if res.returncode == 0:
            sidecar = json.loads((out / "attr_locations.vert.json").read_text())
            bindings = json.loads((out / "attr_locations.bindings.json").read_text())
            attrs = bindings.get("attributes", [])
            ok = (
                sidecar.get("attributes") == {"position": 0, "color": 2}
                and attrs == [
                    {"name": "position", "type": "float3", "location": 0},
                    {"name": "color", "type": "float4", "location": 2},
                ]
            )
            detail = f"sidecar={sidecar} bindings={bindings}"
        check("attribute_reflection_locations", ok, detail)

        # Declared inputs reserve the same resource prefix for both stages.
        # Vertex buffers themselves pack only active locations, even when
        # the pass lists the inputs in reverse order.
        source = _write_lf(root / "pulled.bwsl", """pipeline Pulled {
    attributes { position: float3 unused: float2 tint: float4 }
    resources { scale: float data: buffer<float> }
    pass "P" {
        use attributes { tint, unused, position }
        use resources { scale, data }
        vertex {
            output.c = attributes.tint;
            output.position = float4(attributes.position * resources.scale, resources.data[0]);
        }
        fragment { output.color = input.c * resources.scale + resources.data[1]; }
    }
}""")
        for selected in ("both", "vertex", "fragment"):
            directory = root / f"pulled_{selected}"
            flags = [] if selected == "both" else ["-stage", selected]
            result = _run([compiler, source, "-bindings", "-spv", "-metal", "-o", directory, *flags], root)
            if result.returncode:
                check(f"pulling_{selected}", False, result.stdout)
                continue
            metadata = json.loads((directory / "pulled.bindings.json").read_text())
            attrs = {a["location"]: (a["bufferSet"], a["bufferBinding"])
                     for a in metadata["attributes"] if "bufferBinding" in a}
            slots = {r["name"]: (r["set"], r["binding"]) for r in metadata["resources"]}
            check(f"pulling_{selected}_reflection",
                  attrs == ({} if selected == "fragment" else {0: (0, 0), 2: (0, 1)})
                  and slots == {"scale": (0, 3), "data": (1, 4)}, str(metadata))
            for stage in ("vertex", "fragment"):
                if selected not in ("both", stage):
                    continue
                path = directory / f"pulled.{stage[:4]}.metal"
                buffers = sorted(map(int, re.findall(r"\[\[buffer\((\d+)\)\]\]", path.read_text())))
                check(f"pulling_{selected}_{stage}", buffers == ([0, 1, 3, 4] if stage == "vertex" else [3, 4]),
                      str(buffers))

    print(f"Compiler regressions: {passed} passed, {failed} failed")
    return passed, failed


if __name__ == "__main__":
    import sys

    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path-to-bwslc>")
    _, failed = run_compiler_regression_suite(Path(sys.argv[1]), verbose=True)
    raise SystemExit(1 if failed else 0)

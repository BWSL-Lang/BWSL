#!/usr/bin/env python3
"""Regression checks for resource bindings, 3D images and sampler identity."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent


def run_resource_p1_suite(compiler: Path, output_dir: Path, verbose: bool = False) -> tuple[int, int]:
    compiler = Path(compiler).resolve()
    out = Path(output_dir).resolve() / "resource_p1"
    out.mkdir(parents=True, exist_ok=True)
    records = []
    passed = failed = 0

    def command(args):
        result = subprocess.run([str(v) for v in args], cwd=ROOT, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        return {"command": [str(v) for v in args], "exit": result.returncode, "output": result.stdout}

    sources = sorted((ROOT / "tests/resource_p1").glob("*.bwsl"))
    sources += [ROOT / "tests/unsorted/Particles.bwsl", ROOT / "tests/unsorted/raster_vertex_skinning.bwsl"]
    for source in sources:
        directory = out / source.stem
        directory.mkdir(exist_ok=True)
        row = {"source": str(source.relative_to(ROOT)), "steps": [], "errors": []}
        result = command([compiler, source, "-metal", "-spv", "-bindings", "-validation", "strict", "-o", directory])
        row["steps"].append(result)
        if result["exit"]:
            row["errors"].append("BWSL compilation failed")
        else:
            metal_files = sorted(directory.glob("*.metal"))
            metal = "\n".join(p.read_text() for p in metal_files)
            if not metal_files:
                row["errors"].append("Missing Metal output")
            bindings = [r for p in directory.glob("*.bindings.json") for r in json.loads(p.read_text())["resources"]]
            by_name = {r["name"]: r for r in bindings}
            if source.stem == "binding_collision":
                if by_name.get("scale", {}).get("binding") != 1 or by_name.get("values", {}).get("binding") != 2:
                    row["errors"].append("Reflection does not match collision-free buffer slots")
            if source.stem == "attribute_binding_sixteen":
                if by_name.get("scale", {}).get("binding") != 16 or "[[buffer(16)]]" not in metal:
                    row["errors"].append("Uniform does not follow all 16 attribute buffers")
            if source.stem.startswith("texture3D_") or source.stem == "texture3d_drops_z":
                if "texture3d<float>" not in metal or "texture2d<float>" in metal:
                    row["errors"].append("3D texture dimension was lost")
            if source.stem == "texture3D_queries" and "get_depth(1)" not in metal:
                row["errors"].append("texture_size dropped the 3D texture depth")
            if source.stem == "texture_slot_32":
                if set(by_name) != {"tex32"} or by_name["tex32"]["binding"] != 0 or ".sample(" not in metal:
                    row["errors"].append("High-slot live texture was not compacted/reflected")
            if source.stem == "resource_slot_32_mixed":
                if set(by_name) != {"lead", "tex32"} or by_name["tex32"]["binding"] != 1 or by_name["lead"]["binding"] != 0:
                    row["errors"].append("Compaction changed a live low slot or lost the high texture")
            if source.stem in {"explicit_samplers_collapse", "sampler_gpu", "sampler_cross_stage", "sampler_operations", "sampler_mixed_default", "sampler_helper", "sampler_shared"}:
                samplers = [r for r in bindings if r["type"] == "sampler"]
                if not samplers or any(r.get("abi") != "sampler" or r["set"] != 2 for r in samplers):
                    row["errors"].append("Independent sampler descriptor ABI missing")
                if source.stem != "sampler_shared" and len(samplers) < 2:
                    row["errors"].append("Independent samplers collapsed")
                if source.stem == "sampler_mixed_default" and not any(r.get("defaultSamplerFor") == "tex" for r in samplers):
                    row["errors"].append("Implicit default sampler mapping missing")
            if source.stem == "sampler_pair_groups":
                for names, abi in [(("a", "b", "c"), "separate_image"),
                                   (("one", "two", "three"), "sampler")]:
                    for name in names:
                        if by_name.get(name, {}).get("abi") != abi:
                            row["errors"].append(f"Expected {name} to use {abi}")
                for name, partner in [("independent", "single"), ("single", "independent")]:
                    entry = by_name.get(name, {})
                    if entry.get("abi") != "combined_sampled_image" or entry.get("combinedWith") != partner:
                        row["errors"].append(f"Repeated samples split the independent pair at {name}")
            if source.stem == "texture_array":
                textures, extra = by_name.get("textures", {}), by_name.get("extra", {})
                if textures.get("count") != 3 or extra.get("binding") != textures.get("binding", -9) + 3:
                    row["errors"].append("Texture array elements do not occupy consecutive reflected slots")
                if "array<texture2d<float>, 3> t_textures" not in metal or "array<sampler, 3>" not in metal:
                    row["errors"].append("Metal lost the texture array")
                # The array's samplers take three slots; the next sampler follows them.
                array_sampler = re.search(r"array<sampler, 3> \w+ \[\[sampler\((\d+)\)\]\]", metal)
                extra_sampler = re.search(r"sampler t_extraSmplr \[\[sampler\((\d+)\)\]\]", metal)
                if not array_sampler or not extra_sampler or \
                        int(array_sampler.group(1)) <= int(extra_sampler.group(1)) < int(array_sampler.group(1)) + 3:
                    row["errors"].append("Metal sampler slots overlap the texture array")
            if source.stem == "pipeline_scope" and by_name.get("tex", {}).get("abi") != "combined_sampled_image":
                row["errors"].append("A previous pipeline changed the current pipeline's sampler ABI")
            for path in metal_files:
                for signature in re.findall(r"(?:vertex|fragment|kernel) [^\n]+", path.read_text()):
                    for kind in ("buffer", "texture", "sampler"):
                        slots = re.findall(r"\[\[" + kind + r"\((\d+)\)\]\]", signature)
                        if len(slots) != len(set(slots)):
                            row["errors"].append(f"Duplicate Metal {kind} binding")
                if sys.platform == "darwin" and shutil.which("xcrun"):
                    result = command(["xcrun", "-sdk", "macosx", "metal", "-c", path, "-o", "/dev/null"])
                    row["steps"].append(result)
                    if result["exit"]: row["errors"].append("Metal validation failed")
        good = not row["errors"]
        passed += int(good)
        failed += int(not good)
        print(f"[{'PASS' if good else 'FAIL'}] resource_p1/{source.stem}")
        if not good or verbose:
            for error in row["errors"]: print("  " + error)
            for step in row["steps"]:
                if step["exit"]: print(step["output"])
        records.append(row)

    # Validate OpenGL output paths and the host-visible pair mapping.
    for name in ("texture3d_drops_z", "texture_slot_32", "resource_slot_32_mixed", "sampler_gpu", "sampler_shared",
                 "sampler_shared_attributes_1", "sampler_shared_attributes_2",
                 "sampler_mixed_default", "sampler_cross_stage", "sampler_helper", "pipeline_scope",
                 "sampler_operations", "texture_query_size_levels", "pointer_address_taken_control_flow",
                 "texture_sample_grad_cmp_gather", "gl_interface_names", "gl_interface_names_mixed",
                 "gl_interface_names_keyword_fallback", "gl_interface_names_nested",
                 "gl_interface_names_uniform_arrays", "texture_array",
                 "texture_size_dimensions", "texture_size_texture_array"):
        modes = ("-gles", "-gles-direct")
        if name.startswith("gl_interface_names"):
            modes += ("-glsl",)
        for mode in modes:
            directory = out / (name + mode)
            directory.mkdir(exist_ok=True)
            source = ROOT / "tests/resource_p1" / (name + ".bwsl")
            if name in {"texture_query_size_levels", "pointer_address_taken_control_flow", "texture_sample_grad_cmp_gather",
                        "texture_size_dimensions", "texture_size_texture_array"}:
                source = ROOT / "tests/unsorted" / (name + ".bwsl")
            result = command([compiler, source, mode, "-bindings", "-validation", "strict", "-o", directory])
            row = {"source": name + mode, "steps": [result], "errors": []}
            if result["exit"]: row["errors"].append("GL compilation failed")
            shaders = [p for p in directory.iterdir() if p.suffix in {".vert", ".frag"}]
            if {p.suffix for p in shaders} != {".vert", ".frag"}:
                row["errors"].append("Missing GL vertex or fragment artifact")
            text = "\n".join(p.read_text() for p in shaders)
            for shader in shaders:
                if shutil.which("glslangValidator"):
                    validation = command(["glslangValidator", shader])
                    row["steps"].append(validation)
                    if validation["exit"]: row["errors"].append("GL validation failed")
            if name.startswith("gl_interface_names") and shaders and shutil.which("glslangValidator"):
                linked = command(["glslangValidator", "-l", *sorted(shaders)])
                row["steps"].append(linked)
                if linked["exit"]: row["errors"].append("GL interface stages failed to link")
            for binding_file in directory.glob("*.bindings.json"):
                for resource in json.loads(binding_file.read_text())["resources"]:
                    for pair in resource.get("combinedSamplerUniforms", []):
                        for stage in pair["stages"]:
                            suffix = {"vertex": ".vert", "fragment": ".frag"}[stage]
                            stage_text = "\n".join(p.read_text() for p in shaders if p.suffix == suffix)
                            declaration = r"uniform\s+(?:highp\s+)?sampler\w+\s+" + re.escape(pair["name"]) + r"\s*;"
                            if not re.search(declaration, stage_text):
                                row["errors"].append("Reflected sampler pair uniform is missing in " + stage + ": " + pair["name"])
                    gl_name = resource.get("glName")
                    if gl_name and not re.search(r"\b" + re.escape(gl_name) + r"\b", text):
                        row["errors"].append("Reflected glName is not declared: " + gl_name)
            # ES 3.00 links varyings by name, so every fragment input must be a
            # vertex output, even when the stages come from different emitters.
            def interface_names(path: Path, qualifier: str) -> set[str]:
                pattern = r"\b" + qualifier + r"\s+(?:\w+\s+)*?(v_\w+|varying\d+)\s*;"
                return set(re.findall(pattern, path.read_text())) if path.exists() else set()
            for shader in [p for p in shaders if p.suffix == ".frag"]:
                missing = interface_names(shader, "in") - interface_names(shader.with_suffix(".vert"), "out")
                if missing:
                    row["errors"].append("Fragment inputs not written by the vertex stage: " + ", ".join(sorted(missing)))
            if name == "gl_interface_names":
                expected_names = ["ub_render", "bwsl_ub_render", "ub_input", "t_texture",
                                  "v_output", "v_tint"]
                # Desktop GLSL defaults to storage-buffer vertex pulling.
                if mode != "-glsl":
                    expected_names += ["a_position", "a_sample"]
                for expected in expected_names:
                    if not re.search(r"\b" + expected + r"\b", text):
                        row["errors"].append("Missing GL interface name: " + expected)
            if name == "gl_interface_names_uniform_arrays":
                for shader in shaders:
                    for member in ("input", "scales", "bones", "entries"):
                        if not re.search(r"\bbwsl_u_" + member + r"\[3\]", shader.read_text()):
                            row["errors"].append("Uniform array length missing: " + member)
            if name == "texture_array":
                if not re.search(r"uniform highp sampler2D t_textures\[3\];", text):
                    row["errors"].append("GL texture array declaration missing")
                # ES 3.00 indexes sampler arrays with constant expressions only.
                if re.search(r"t_textures\[(?!\d+u?\])", text.replace("t_textures[3];", "")):
                    row["errors"].append("GL texture array indexed with a non-constant")
                for element in range(3):
                    if not re.search(r"t_textures\[" + str(element) + r"u?\]", text):
                        row["errors"].append(f"GL texture array element {element} is never sampled")
            # Issue #204: volumes and 2D arrays report a third size component.
            if name == "texture_size_dimensions":
                for texture in ("volume", "layers", "shadowLayers"):
                    if not re.search(r"ivec3 \w+ = textureSize\(t_" + texture + r",", text):
                        row["errors"].append("GL texture_size lost the third dimension of " + texture)
            if name == "texture3d_drops_z" and "sampler3D" not in text:
                row["errors"].append("GLES lost the 3D texture type")
            if name in {"texture_slot_32", "resource_slot_32_mixed"} and mode == "-gles-direct" and "t_tex32" not in text:
                row["errors"].append("Direct GLES selected the wrong compacted resource name")
            good = not row["errors"]
            passed += int(good)
            failed += int(not good)
            print(f"[{'PASS' if good else 'FAIL'}] resource_p1/{name}{mode}")
            if not good:
                for error in row["errors"]: print("  " + error)
                for step in row["steps"]:
                    if step["exit"]: print(step["output"])
            records.append(row)

    too_many = out / "too_many_resources.bwsl"
    resources = "\n".join(f"buf{i}: buffer<float>" for i in range(33))
    uses = ", ".join(f"buf{i}" for i in range(33))
    expression = " + ".join(f"resources.buf{i}[0]" for i in range(32))
    too_many.write_text(f'pipeline Limit {{ resources {{ {resources} }} pass "Main" {{ use resources {{ {uses} }} compute "Main" [1,1,1] {{ resources.buf32[0] = {expression}; }} }} }}')
    limit_result = command([compiler, too_many, "-check", "-validation", "strict"])
    limit_ok = limit_result["exit"] != 0 and "supported limit of 32 resources" in limit_result["output"]
    passed += int(limit_ok)
    failed += int(not limit_ok)
    print(f"[{'PASS' if limit_ok else 'FAIL'}] resource_p1/resource_capacity_diagnostic")
    records.append({"source": "too_many_resources", "steps": [limit_result]})

    if sys.platform == "darwin" and shutil.which("xcrun"):
        executable = out / "sampler_runtime"
        built = command(["xcrun", "clang++", "-std=c++20", "-fobjc-arc", ROOT / "tests/resource_p1/sampler_runtime.mm",
                         "-framework", "Foundation", "-framework", "Metal", "-o", executable])
        gpu = built if built["exit"] else command([executable, out / "sampler_gpu/sampler_gpu.vert.metal", out / "sampler_gpu/sampler_gpu.frag.metal"])
        if gpu["exit"] != 77:
            passed += int(gpu["exit"] == 0)
            failed += int(gpu["exit"] != 0)
        print(f"[{'PASS' if gpu['exit'] == 0 else 'SKIP' if gpu['exit'] == 77 else 'FAIL'}] resource_p1/metal_sampler_runtime: {gpu['output'].strip()}")
        records.append({"source": "metal_sampler_runtime", "steps": [built, gpu]})
    (out / "results.json").write_text(json.dumps(records, indent=2))
    return passed, failed


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, default=ROOT / "build/bwslc")
    parser.add_argument("--output", type=Path, default=ROOT / "build/resource_p1")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    passed, failed = run_resource_p1_suite(args.compiler, args.output, args.verbose)
    print(f"Resource P1: {passed} passed, {failed} failed")
    raise SystemExit(1 if failed else 0)

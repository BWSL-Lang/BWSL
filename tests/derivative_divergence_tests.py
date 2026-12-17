"""BWSL1302: derivatives in control flow a 2x2 quad may take differently.

Derivatives and implicit-LOD sampling are undefined in quads whose pixels
take different paths. The warning fires where a branch depends on a value
that can differ within a quad, and stays quiet for uniforms, constants and
flat inputs, which are the same for every pixel of a primitive.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

CODE = "BWSL1302"

PIPELINE = '''pipeline Divergence {
    attributes { position: float3 texcoord: float2 tint: float4 }
    resources { tex: texture2D params: Params }
    struct Params { float threshold; int count; }
    struct Frag { float2 uv; float4 tint; }
    fill :: (Frag^ f, float2 uv, float4 tint) -> void { f^.uv = uv; f^.tint = tint; }
    DECLARATIONS
    pass "Main" {
        use attributes { position, texcoord, tint }
        use resources { tex, params }
        vertex {
            output.position = float4(attributes.position, 1.0);
            output.uv = attributes.texcoord;
            @flat output.tint = attributes.tint;
        }
        fragment {
FRAGMENT
        }
    }
}
'''


def run_derivative_divergence_tests(compiler: Path) -> tuple[int, int]:
    compiler = Path(compiler).resolve()

    class DerivativeDivergenceTests(unittest.TestCase):
        def setUp(self):
            self.temp = tempfile.TemporaryDirectory(prefix="bwsl-divergence-")
            self.addCleanup(self.temp.cleanup)
            self.folder = Path(self.temp.name)

        def warnings(self, fragment, declarations="", module=None, extra_args=()):
            source = self.folder / "divergence.bwsl"
            text = PIPELINE.replace("DECLARATIONS", declarations).replace("FRAGMENT", fragment)
            arguments = [str(compiler), str(source), "-check", "-errors-json", *extra_args]
            if module is not None:
                (self.folder / "modules").mkdir(exist_ok=True)
                (self.folder / "modules" / "Shading.bwsl").write_text(module, encoding="utf-8")
                text = text.replace("pipeline Divergence {", "pipeline Divergence {\n    import Shading", 1)
                arguments += ["-modules", str(self.folder / "modules")]
            source.write_text(text, encoding="utf-8")
            result = subprocess.run(arguments, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            report = json.loads(result.stdout)
            return [d for d in report["diagnostics"] if d["code"] == CODE]

        def assert_warns(self, fragment, intrinsic="sample"):
            found = self.warnings(fragment)
            self.assertEqual(len(found), 1, found)
            self.assertEqual(found[0]["severity"], "warning")
            self.assertEqual(found[0]["stage"], "fragment")
            self.assertGreater(found[0].get("line", 0), 0, found[0])
            self.assertGreater(found[0].get("column", 0), 0, found[0])
            self.assertTrue(found[0]["message"].startswith(intrinsic + "() runs in control flow"),
                            found[0]["message"])
            self.assertIn("(the branch at line", found[0]["message"])

        def assert_quiet(self, fragment, extra_args=()):
            self.assertEqual(self.warnings(fragment, extra_args=extra_args), [])

        def test_branch_on_interpolated_input(self):
            self.assert_warns('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;''')

        def test_fwidth_in_branch_on_texture_value(self):
            self.assert_warns('''float h = sample_lod(resources.tex, input.uv, 0.0).r;
                float w = 0.0;
                if (h > 0.5) { w = fwidth(h); }
                output.color = float4(w);''', "fwidth")

        def test_early_return(self):
            self.assert_warns('''output.color = float4(0.0);
                if (input.uv.x > 0.5) { return; }
                output.color = sample(resources.tex, input.uv);''')

        def test_value_chosen_by_divergent_branch(self):
            self.assert_warns('''float k = 0.0;
                if (input.uv.y > 0.5) { k = 1.0; }
                float4 c = float4(0.0);
                if (k > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;''')

        def test_loop_count_from_interpolated_input(self):
            self.assert_warns('''float4 c = float4(0.0);
                for (int i = 0; i < int(input.uv.x * 8.0); i++) {
                    c += sample(resources.tex, input.uv + float2(float(i) * 0.01, 0.0));
                }
                output.color = c;''')

        def test_break_on_interpolated_input(self):
            self.assert_warns('''float4 c = float4(0.0);
                for (int i = 0; i < 4; i++) {
                    if (input.uv.x > float(i) * 0.25) { break; }
                    c += sample(resources.tex, input.uv);
                }
                output.color = c;''')

        def test_struct_field_written_through_pointer(self):
            self.assert_warns('''Frag f;
                fill(^f, input.uv, input.tint);
                float4 c = float4(0.0);
                if (f.uv.x > 0.5) { c = sample(resources.tex, f.uv); }
                output.color = c;''')

        def test_flat_input_branch_is_quiet(self):
            self.assert_quiet('''float4 c = float4(0.0);
                if (input.tint.a > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;''')

        def test_flat_struct_field_is_quiet(self):
            # The struct also holds a varying field; only the one branched on counts.
            self.assert_quiet('''Frag f;
                fill(^f, input.uv, input.tint);
                float4 c = float4(0.0);
                if (f.tint.a > 0.5) { c = sample(resources.tex, f.uv); }
                output.color = c;''')

        def test_uniform_branch_and_loop_are_quiet(self):
            self.assert_quiet('''float4 c = float4(0.0);
                if (resources.params.threshold > 0.5) { c = sample(resources.tex, input.uv); }
                for (int i = 0; i < resources.params.count; i++) {
                    c += sample(resources.tex, input.uv + float2(float(i) * 0.01, 0.0));
                }
                output.color = c;''')

        def test_sample_at_constant_coordinates_is_uniform(self):
            self.assert_quiet('''float4 c = float4(0.0);
                if (sample_lod(resources.tex, float2(0.5), 0.0).r > 0.5) {
                    c = sample(resources.tex, input.uv);
                }
                output.color = c;''')

        def test_discard_keeps_quads_together(self):
            # A discarded pixel stays a helper for its quad's derivatives.
            self.assert_quiet('''if (input.uv.x > 0.5) { discard; }
                output.color = sample(resources.tex, input.uv);''')

        def test_derivative_after_the_branch_is_quiet(self):
            self.assert_quiet('''float v = input.uv.x;
                if (input.uv.y > 0.5) { v = v * 2.0; }
                output.color = float4(ddx(v));''')

        def test_explicit_level_is_quiet(self):
            self.assert_quiet('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) { c = sample_lod(resources.tex, input.uv, 0.0); }
                output.color = c;''')

        def test_one_warning_per_source_location(self):
            # An inlined helper's sample is reported once, not per call.
            found = self.warnings('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) { c = look(input.uv) + look(input.uv * 0.5); }
                output.color = c;''', "look :: (float2 uv) -> float4 { return sample(resources.tex, uv); }")
            self.assertEqual(len(found), 1, found)

        def test_inlined_early_return_names_its_if(self):
            # Code after an inlined function's returns is guarded by flags;
            # the warning names the divergent `if` that returns, not the
            # first, uniform one the guards are written for.
            helper = """shade :: (float2 uv, float k) -> float4 {
        if (k < 0.0) {
            return float4(1.0);
        }
        if (uv.x > 0.5) {
            if (k > 2.0) {
                return float4(0.0);
            }
        }
        return sample(resources.tex, uv);
    }"""
            found = self.warnings("output.color = shade(input.uv, resources.params.threshold);", helper)
            self.assertEqual(len(found), 1, found)
            source = (self.folder / "divergence.bwsl").read_text().splitlines()
            line = next(i + 1 for i, text in enumerate(source) if "if (uv.x > 0.5)" in text)
            self.assertIn(f"(the branch at line {line})", found[0]["message"])

        def test_module_code_is_reported_in_its_file(self):
            module = """module Shading {
    clamped :: (texture2D tex, float2 uv) -> float4 {
        if (uv.x > 0.5) {
            return float4(0.0);
        }
        return sample(tex, uv);
    }
}
"""
            found = self.warnings("output.color = Shading::clamped(resources.tex, input.uv);",
                                  module=module)
            self.assertEqual(len(found), 1, found)
            self.assertTrue(found[0]["file"].endswith("Shading.bwsl"), found[0])
            self.assertEqual(found[0]["line"], 6)
            self.assertIn("(the branch at line 3)", found[0]["message"])

        def test_module_code_names_the_compiled_files_branch(self):
            # The derivative is in the module, the branch in the pipeline's
            # file: the message names that file, not just a line number.
            module = """module Shading {
    look :: (texture2D tex, float2 uv) -> float4 {
        return sample(tex, uv);
    }
}
"""
            found = self.warnings("""float4 c = float4(0.0);
                if (input.uv.x > 0.5) { c = Shading::look(resources.tex, input.uv); }
                output.color = c;""", module=module)
            self.assertEqual(len(found), 1, found)
            self.assertTrue(found[0]["file"].endswith("Shading.bwsl"), found[0])
            source = (self.folder / "divergence.bwsl").read_text().splitlines()
            line = next(i + 1 for i, text in enumerate(source) if "if (input.uv.x > 0.5)" in text)
            self.assertIn(f"(the branch at divergence.bwsl:{line})", found[0]["message"])

        def test_else_branch_of_discard_warns(self):
            # Discarded pixels take the `if` arm and never enter `else`.
            self.assert_warns('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) {
                    discard;
                } else {
                    c = sample(resources.tex, input.uv);
                }
                output.color = c;''')

        def test_derivative_after_discard_if_else_is_quiet(self):
            # After the if-else merges, discarded pixels rejoin as helpers.
            self.assert_quiet('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) {
                    discard;
                } else {
                    c = float4(1.0);
                }
                output.color = sample(resources.tex, input.uv) + c;''')

        def test_nested_discards_still_warn_in_outer_else(self):
            self.assert_warns('''float4 c = float4(0.0);
                if (input.uv.x > 0.5) {
                    if (input.uv.y > 0.5) { discard; } else { discard; }
                } else {
                    c = sample(resources.tex, input.uv);
                }
                output.color = c;''')

        def test_dead_constant_branch_is_quiet(self):
            # Constant-folded branches stay in the IR when selection removal is off;
            # dead code must neither warn nor taint live variables.
            fragment = '''float4 c = float4(0.0);
                Frag f;
                fill(^f, float2(0.5), input.tint);
                if (false) {
                    f.tint = input.uv.xyxy;
                    if (input.uv.x > 0.5) { c = sample(resources.tex, input.uv); }
                }
                if (f.tint.a > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;'''
            self.assert_quiet(fragment)
            self.assert_quiet(fragment, extra_args=("--optimizations", "no-single-iteration-loops"))

        def test_ambiguous_pointer_store_taints_direct_read(self):
            # A store through a pointer that may target either `a` or `b`
            # must taint direct reads of those address-taken variables.
            self.assert_warns('''float a = 0.0;
                float b = 0.0;
                float^ p = ^a;
                if (resources.params.threshold > 0.5) { p = ^b; }
                p^ = input.uv.x;
                float4 c = float4(0.0);
                if (a > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;''')

        def test_uniform_ternary_preserves_flat_struct_field(self):
            # A uniform condition choosing between structs with a varying field
            # keeps their flat field uniform.
            self.assert_quiet('''Frag a;
                Frag b;
                fill(^a, input.uv, input.tint);
                fill(^b, float2(0.5), input.tint);
                Frag f = resources.params.threshold > 0.5 ? a : b;
                float4 c = float4(0.0);
                if (f.tint.a > 0.5) { c = sample(resources.tex, input.uv); }
                output.color = c;''')

    result = unittest.TextTestRunner(verbosity=1).run(
        unittest.defaultTestLoader.loadTestsFromTestCase(DerivativeDivergenceTests))
    failures = len(result.failures) + len(result.errors)
    return result.testsRun - failures, failures


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path,
                        default=Path(__file__).resolve().parents[1] / "build" / "bwslc")
    args = parser.parse_args()
    _, failures = run_derivative_divergence_tests(args.compiler)
    raise SystemExit(bool(failures))

"""Validation-mode and numerical-comparison regressions from the P1 QA fixes."""
from pathlib import Path
import json
import struct
import subprocess
import tempfile
import unittest


def run_p1_regression_tests(compiler: Path, output: Path) -> tuple[int, int]:
    # Import lazily: the suite imports this module after defining its helpers.
    from run_tests import compare_bytes, missing_equivalence_backends

    class P1RegressionTests(unittest.TestCase):
        def test_finite_reference_rejects_nonfinite_actual(self):
            spec = {"output_type": "float", "tolerance": 0.01}
            for actual in (float("nan"), float("inf"), -float("inf")):
                with self.subTest(actual=actual):
                    ok, _ = compare_bytes(struct.pack("<f", 1.0), struct.pack("<f", actual), spec)
                    self.assertFalse(ok)

        def test_nonfinite_reference_does_not_hide_mismatch(self):
            spec = {"output_type": "float", "tolerance": 0.01}
            for reference, actual in ((float("nan"), 1.0), (float("nan"), float("nan")),
                                      (float("inf"), -float("inf"))):
                with self.subTest(reference=reference, actual=actual):
                    self.assertFalse(compare_bytes(struct.pack("<f", reference),
                                                   struct.pack("<f", actual), spec)[0])
            self.assertTrue(compare_bytes(struct.pack("<f", float("inf")),
                                          struct.pack("<f", float("inf")), spec)[0])

        def test_comparison_preserves_tolerance_and_size_checks(self):
            spec = {"output_type": "float", "tolerance": 0.01}
            ref = struct.pack("<f", 1.0)
            self.assertTrue(compare_bytes(ref, struct.pack("<f", 1.005), spec)[0])
            self.assertFalse(compare_bytes(ref, struct.pack("<f", 1.1), spec)[0])
            self.assertFalse(compare_bytes(ref, b"", spec)[0])

        def test_wgsl_comparison_requires_the_entire_result(self):
            from wgsl_equivalence_tests import compare
            self.assertEqual(compare([1, 2], [1, 2], "uint", 0), [])
            for actual, expected in (([], [1]), ([1, 2], [1]), ([1], [1, 2])):
                with self.subTest(actual=actual, expected=expected):
                    self.assertTrue(compare(actual, expected, "uint", 0))

        def test_wgsl_uses_declared_absolute_tolerance(self):
            from wgsl_equivalence_tests import compare, words
            for got, want, tolerance in ((1.000001, 1.0, 0), (10001.0, 10000.0, 0.001),
                                         (-0.0, 0.0, 0), (1.0, float("inf"), 0.1),
                                         (float("nan"), float("nan"), 0.1),
                                         (1.0, 1.0, float("nan")), (2.0, 1.0, -1.0)):
                with self.subTest(got=got, want=want, tolerance=tolerance):
                    self.assertTrue(compare(words([got], "float"), words([want], "float"),
                                            "float", tolerance))
            self.assertFalse(compare(words([1.005], "float"), words([1.0], "float"),
                                     "float", 0.01))

        def test_compute_order_is_explicit_and_unambiguous(self):
            from equivalence_common import ordered_compute_outputs
            spec = {"passes": [{"name": "Write"}, {"name": "Transform"}]}
            for suffix in (".comp.spv", ".comp.hlsl", ".glsl.comp", ".comp.wgsl", "_comp.wgsl"):
                paths = [Path(f"case_{name}{suffix}") for name in ("Transform", "Write")]
                self.assertEqual(ordered_compute_outputs(paths, "case", spec), paths[::-1])
            for names in (["Transform"], ["Write", "Write"], ["Write", "Missing"], ["", "Write"]):
                with self.subTest(names=names), self.assertRaises(ValueError):
                    ordered_compute_outputs(paths, "case", {"passes": [{"name": n} for n in names]})
            with self.assertRaises(ValueError):
                ordered_compute_outputs(paths, "case", {"passes": [{}, {}]})
            with self.assertRaises(ValueError):
                ordered_compute_outputs([], "case", {})

        def test_missing_backends_fail_by_default(self):
            self.assertEqual(missing_equivalence_backends({}, ["spirv"]), ["glsl", "hlsl"])
            self.assertEqual(missing_equivalence_backends({}, ["spirv", "hlsl", "glsl"]), [])
            self.assertEqual(missing_equivalence_backends({"required_backends": ["spirv"]},
                                                        ["spirv"]), [])

        def test_invalid_interface_precedes_every_backend(self):
            source = Path(__file__).parent / "error_cases" / "struct_as_varying.bwsl"
            output.mkdir(parents=True, exist_ok=True)
            for mode in ("-spv", "-metal", "-hlsl", "-glsl", "-gles", "-wgsl", "-all"):
                for validation in ("strict", "off"):
                    with self.subTest(mode=mode, validation=validation), tempfile.TemporaryDirectory(dir=output) as target:
                        result = subprocess.run(
                            [str(compiler), str(source), mode, "-validation", validation,
                             "-errors-json", "-o", target],
                            capture_output=True, text=True, timeout=30)
                        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                        errors = [d for d in json.loads(result.stdout)["diagnostics"] if d["severity"] == "error"]
                        self.assertEqual(len(errors), 1, result.stdout)
                        self.assertEqual(errors[0]["phase"], "lowering")
                        self.assertIn("varyings must be numeric scalars or vectors", errors[0]["message"])
                        self.assertFalse(any(Path(target).iterdir()))

    tests = unittest.defaultTestLoader.loadTestsFromTestCase(P1RegressionTests)
    result = unittest.TextTestRunner(verbosity=1).run(tests)
    failures = len(result.failures) + len(result.errors)
    return result.testsRun - failures, failures

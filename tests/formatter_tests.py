"""Read-only CLI formatting and source preservation tests."""
from pathlib import Path
import subprocess
import tempfile
import unittest


def run_formatter_tests(compiler: Path) -> tuple[int, int]:
    compiler = compiler.resolve()

    class FormatterTests(unittest.TestCase):
        def setUp(self):
            tmp = tempfile.TemporaryDirectory(prefix="bwsl-format-")
            self.addCleanup(tmp.cleanup)
            self.directory = Path(tmp.name)

        def invoke(self, *args, source=""):
            return subprocess.run([compiler, *args], input=source.encode(), cwd=self.directory,
                                  capture_output=True, timeout=30)

        def formatted(self, source):
            run = self.invoke("--format", "-", source=source)
            self.assertEqual(run.returncode, 0, run.stderr)
            actual = run.stdout.decode()
            again = self.invoke("--format", "--stdin", source=actual)
            self.assertEqual(again.returncode, 0, again.stderr)
            self.assertEqual(again.stdout, run.stdout)
            self.assertEqual(self.invoke("--format-check", "-", source=actual).returncode, 0)
            return actual

        def test_compact_pipeline(self):
            text = 'pipeline P{resources{x:buffer<int> y:float4}pass "main"{use resources{x,y}' \
                   'compute "C"[4,1,1]{int n=3;int^ p=^n;p^ =n- -n;resources.x[0]=p^;}}}'
            self.assertEqual(self.formatted(text), '''pipeline P {
    resources {
        x: buffer<int>
        y: float4
    }
    pass "main" {
        use resources { x, y }
        compute "C" [4, 1, 1] {
            int n = 3;
            int^ p = ^n;
            p^ = n - -n;
            resources.x[0] = p^;
        }
    }
}
''')

        def test_control_flow_and_operators(self):
            source = '''module Example{run::(int^ p,int b)->int{int v=p^ ^ b;int^ q=^v;q^ =- -b;
                     for(int i=0;i<2;++i){v<<=1;v^=i;v>>=1;v%=3;v|=2;v&=7;}
                     if(b!=0){v++;}else{v--;}return v>0?(v+b):(-v);}}'''
            result = self.formatted(source)
            for fragment in ("run :: (int^ p, int b) -> int", "int v = p^ ^ b;", "int^ q = ^v;",
                             "q^ = - -b;", "for (int i = 0; i < 2; ++i)", "v <<= 1;", "v >>= 1;",
                             "v ^= i;", "v %= 3;", "v |= 2;", "v &= 7;", "} else {",
                             "return v > 0 ? (v + b) : (-v);"):
                self.assertIn(fragment, result)

        def test_preserve_comments_strings_and_literal_spelling(self):
            source = r'''/// Héllo, world
module X{ /* outer /* nested */ end */
import Unknown as M
/** Look up a value. */
value::(int i)->uint{uint[2] x={0x12u,0b10u}; // keep /* and }
return M::get(x[i]);}}
pipeline Y{pass "\"//pass\""{}}
'''
            result = self.formatted(source)
            for fragment in ("/// Héllo, world", "/* outer /* nested */ end */", "/** Look up a value. */",
                             "import Unknown as M", "uint[2] x = {0x12u, 0b10u}; // keep /* and }",
                             "return M::get(x[i]);", r'pass "\"//pass\"" {}'):
                self.assertIn(fragment, result)

        def test_file_check_never_rewrites(self):
            original = b"module   M{\r\n}\r\n"
            path = self.directory / "source file.bwsl"
            path.write_bytes(original)
            check = self.invoke("--format-check", path)
            self.assertEqual(check.returncode, 1)
            self.assertEqual(check.stdout, b"")
            self.assertIn(b"needs formatting", check.stderr)
            run = self.invoke(path, "--format")
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, b"module M {\n}\n")
            self.assertEqual(path.read_bytes(), original)
            self.assertEqual(list(self.directory.iterdir()), [path])
            self.assertEqual(self.formatted("   \r\n"), "")

        def test_incomplete_input_and_invalid_arguments(self):
            for source in ('module M {', 'pipeline P { ) }', '"unfinished', '/* unclosed', '$'):
                with self.subTest(source=source):
                    result = self.invoke("--format", "-", source=source)
                    self.assertEqual(result.returncode, 2)
                    self.assertEqual(result.stdout, b"")
                    self.assertTrue(result.stderr)
            for args in (("--format", "missing.bwsl"), ("--format", "-spv", "-"),
                         ("--format-check",), ("--format", "--format")):
                with self.subTest(args=args):
                    result = self.invoke(*args)
                    self.assertEqual(result.returncode, 2)
                    self.assertFalse(result.stdout)

        def test_formatter_and_optimization_listing_are_exclusive(self):
            for flag in ("--format", "--format-check"):
                for args in ((flag, "--list-optimizations"), ("--list-optimizations", flag)):
                    with self.subTest(args=args):
                        result = self.invoke(*args)
                        self.assertEqual(result.returncode, 1)
                        self.assertFalse(result.stdout)
                        self.assertIn(b"BWSL0105", result.stderr)

        def test_preserve_line_sensitive_bounds_and_shader_binary(self):
            source = '''pipeline P{attributes{@bounds(>=0,<=1) position:float2
@bounds(>=0) amount:float
weight:float @bounds(<=1)}
pass "P"{use attributes{position,amount,weight}
vertex{output.position=float4(attributes.position,attributes.amount,attributes.weight);}}}'''
            result = self.formatted(source)
            self.assertIn("position: float2\n        @bounds(>= 0) amount: float", result)
            self.assertIn("weight: float @bounds(<= 1)", result)

            def compile_vertex(text):
                shader = self.directory / "shader.bwsl"
                shader.write_text(text, encoding="utf-8")
                run = self.invoke(shader, "-spv", "-o", self.directory)
                self.assertEqual(run.returncode, 0, run.stderr)
                binary = self.directory / "shader.vert.spv"
                data = binary.read_bytes()
                binary.unlink()
                return data

            self.assertEqual(compile_vertex(source), compile_vertex(result))

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(FormatterTests)
    result = unittest.TextTestRunner().run(suite)
    failed = len(result.errors) + len(result.failures)
    return result.testsRun - failed, failed


if __name__ == "__main__":
    import sys
    _, failures = run_formatter_tests(Path(sys.argv[1]))
    raise SystemExit(bool(failures))

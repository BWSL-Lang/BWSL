"""64-bit type coverage, binary ABI checks and optional Vulkan execution."""
from __future__ import annotations

import argparse
import math
from pathlib import Path
import struct
import subprocess
import tempfile

from local_debug_names_tests import instructions


def shader(target, body, declarations="", inputs=""):
    return f'''pipeline Wide {{
        {declarations}
        resources {{ result: buffer<{target}> {inputs} }}
        pass "Main" {{
            use resources {{ result {", source, param" if inputs else ""} }}
            compute "Main" [1,1,1] {{
                uint i = input.global_id.x;
                {body}
            }}
        }}
    }}'''


def shape(t, n):
    return t if n == 1 else t + ("x" if t.endswith("64") else "") + str(n)


def programs():
    for scalar, literal in (("int64", "-8589934593L"), ("uint64", "18446744073709551615UL"),
                            ("double", "1.0000000000000002D")):
        for n in range(1, 5):
            t = shape(scalar, n)
            yield t, shader(t, f"""
                {t} x = {t}({literal}) + {t}(i);
                {t} y = x / 2 + x % 3 - 3 * x;
                {t} z = clamp(min(y,x), {t}(1), {t}(20));
                resources.result[i] = select(z, x, x > y);""")
            if scalar != "double":
                yield "bits_" + t, shader(t, f"""
                    {t} x = {t}({literal}) + {t}(i);
                    x++; x -= 1; x = ~x & ((x << 35) | (x >> 33));
                    resources.result[i] = x ^ {t}(i);""")
            if n > 1:
                extra = ["", "", "", ", x.z", ", x.z, x.w"][n]
                yield "swizzle_" + t, shader(t, f"""
                    {t} x = {t}(i);
                    x.xy = x.yx; x[i % {n}u] = x.y + {literal};
                    resources.result[i] = {t}(x.yx{extra});""")
            yield "phi_" + t, shader(t, f"""
                {t} x = {t}(i);
                if (i%2u == 0u) {{ x = x + {literal}; }} else {{ x = x - 2; }}
                for (int j=0; j<4; j++) {{ x += {t}(j); }}
                resources.result[i] = x;""")
            yield "array_" + t, shader(t, f"""
                {t}[3] xs = {{ {t}(i), {t}(1), {t}(2) }};
                xs[1] = xs[i%3u] + {literal};
                resources.result[i] = xs[1];""")
            yield "call_" + t, shader(t, f"resources.result[i] = twice({t}(i));",
                                      f"twice :: ({t} x) -> {t} {{ return x+x; }}")
            yield "bool_" + t, shader(t, f"resources.result[i] = {t}({shape('bool', n)}({t}(i)));")

    for n in range(2, 5):
        m, v = f"dmat{n}", f"double{n}"
        yield m, shader(m, f"""
            {m} m = {m}(double(i)); m[0] = {v}(1.0);
            {m} k = {m}(mat{n}(1.0)); resources.result[i] = -m * k + m / 2;""")
        yield "product_" + m, shader(v, f"""
            {m} m = {m}(double(i)); {v} x = {v}(i);
            resources.result[i] = (m*x + x*m) * determinant(m) + transpose(m)[i%{n}u];""")
        yield "resize_" + m, shader(v, f"""
            {m} m = {m}(dmat{3 if n == 2 else 2}(2));
            mat{n} k = mat{n}(m); resources.result[i] = {v}(k[i % {n}u]);""")

    types = ("int64", "uint64", "double", "int", "uint", "float")
    for a in types:
        for b in types:
            if a in types[3:] and b in types[3:]:
                continue
            for n in (1, 3):
                x, y = shape(a, n), shape(b, n)
                yield x + "_to_" + y, shader(y, f"resources.result[i] = {y}({x}(i));")

    for arity, names in enumerate(("floor ceil round trunc fract sqrt rsqrt abs sign isnan isinf "
                                    "isfinite normalize length", "distance reflect cross dot min max",
                                    "faceforward fma clamp"), 1):
        for name in names.split():
            args = ", ".join(["x"] * arity)
            yield name, shader("double3", f"double3 x = double3(i); resources.result[i] = double3({name}({args}));")

    yield "shared", shader("uint64", "shared uint64[8] values; values[0] = 9007199254740993UL; "
                           "barrier(); resources.result[i] = values[0];")
    yield "signed", shader("int64x4", "int64x4 x = int64x4(i) - 64; resources.result[i] = abs(x)*sign(x);")
    yield "inverse", shader("dmat3", "dmat3 m = dmat3(i); resources.result[i] = inverse(m);")
    yield "zero_matrix", shader("dmat3", "dmat3 m; resources.result[i] = m;")
    yield "compound", shader("uint64x2", "uint64x2 x = uint64x2(i); x *= 3; x >>= 1; resources.result[i] = x;")
    yield "alias", shader("uint64", "Word x = Word(i); resources.result[i] = x;", "using Word = uint64")
    yield "pointer", shader("uint64", "uint64 x = 123ul; uint64^ p = ^x; p^ = x+2; resources.result[i] = x;")
    yield "ternary", shader("double3", "double3 x = double3(i); resources.result[i] = x < double3(0) ? x : -x;")
    yield "global", shader("uint64", "resources.result[i] = x;", "const uint64 x = 1UL << 40;")
    yield "zero", shader("double", "double x; resources.result[i] = x;")
    yield "min_signed", shader("int64", "resources.result[i] = -9223372036854775808L;")
    yield "many", shader("uint64", "uint64 x = 1ul;" + "".join(f"x += {j}UL;" for j in range(300))
                          + "resources.result[i] = x;")


INTEGER = shader("uint64x4", """
    uint64 x = 0xFEDCBA9876543210UL + (uint64(i) << 40u);
    int64 y = -9007199254740993L - int64(i);
    uint64 z = x;
    for (int k = 0; k < 4; k++) { z = (z << 7) ^ (z >> 5); }
    resources.result[i] = uint64x4(x, uint64(y / 7L), uint64(y >> 33), z);
""")
FLOAT = shader("double4", """
    double x = double(i) + 1.0000000000000002d;
    double3 v = double3(x, x * 2, 1.0);
    double3 w = dmat3(x) * v + v.zyx;
    resources.result[i] = double4(w, dot(v, w));
""")


BOUNDS = shader("uint64x4", """
    uint64 x = (uint64(i) * 0x9E3779B97F4A7C15UL) + 0xFFFFFFFFFFFFFFFEUL;
    int64 y = int64(x);
    uint64 a = uint64(int(i) - 128);
    uint64 b = uint64(uint(y));
    uint64 c = x >= 0x8000000000000000UL ? x / 11UL : x % 13UL;
    uint64 d = y < 0L ? uint64(y % 17L) : uint64(y / 19L);
    uint64x4 row = uint64x4(c, d, a, b);
    resources.result[i] = row.zwxy;
""")


def double_reference(i):
    x = i + 1.0000000000000002
    a, b, c = x*x + 1, x*(2*x) + 2*x, 2*x
    return a, b, c, x*a + 2*x*b + c


def bounds_reference(i):
    mask = (1 << 64) - 1
    x = (i * 0x9E3779B97F4A7C15 - 2) & mask
    y = x if x < 1 << 63 else x - (1 << 64)
    # Shader signed division truncates toward zero, including for remainder.
    return ((i - 128) & mask, x & 0xFFFFFFFF, x // 11 if y < 0 else x % 13,
            (-((-y) % 17)) & mask if y < 0 else y // 19)


def integer_reference(i):
    mask = (1 << 64) - 1
    x = z = (0xFEDCBA9876543210 + (i << 40)) & mask
    y = -9007199254740993 - i
    for _ in range(4):
        z = ((z << 7) ^ (z >> 5)) & mask
    return x, (-((-y)//7)) & mask, (y >> 33) & mask, z


EXECUTION_CASES = {
    "integer": (INTEGER, integer_reference, 257),
    "bounds": (BOUNDS, bounds_reference, 10001),
    "double": (FLOAT, double_reference, 257),
}


def run_wide_type_tests(compiler, runner=None, *, metal=False, glsl=False, dxc=None):
    compiler = Path(compiler).resolve()
    passed = failed = skipped = 0

    def check(label, test, *args):
        nonlocal passed, failed, skipped
        try:
            if test(*args) is False:
                skipped += 1
            else:
                passed += 1
        except (AssertionError, OSError, subprocess.SubprocessError) as e:
            failed += 1
            print(f"[FAIL] 64-bit {label} {e}")

    with tempfile.TemporaryDirectory(prefix="bwsl-wide-") as directory:
        root = Path(directory)
        src = root / "wide.bwsl"
        spv = root / "wide.comp.spv"

        def run(*cmd):
            return subprocess.run(cmd, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, timeout=30)

        def compile_shader(source, *flags, error=None):
            src.write_text(source)
            spv.unlink(missing_ok=True)
            result = run(compiler, src, "-spv", "-validation", "strict", *flags)
            if error:
                assert result.returncode > 0 and error in result.stdout, result.stdout[-800:]
                return
            assert result.returncode == 0 and spv.is_file(), result.stdout[-800:]
            return result.stdout

        def validate_target(source, flag, *cmd):
            compile_shader(source, flag)
            result = run(*cmd)
            assert result.returncode == 0, result.stdout[-800:]

        def abi(t, stride, caps):
            source = shader(t, "resources.result[i] = resources.source[i] + resources.param;",
                            inputs=f"source: buffer<{t}> param: {t}")
            compile_shader(source)
            ops = list(instructions(spv))
            # OpCapability Float64/Int64, OpDecorate ArrayStride and OpMemberDecorate MatrixStride.
            actual = sorted(a[0] for op, a in ops if op == 17 and a[0] in (10, 11))
            assert actual == caps, actual
            assert any(op == 71 and a[1:] == (6, stride) for op, a in ops), stride
            if t.startswith("dmat"):
                assert any(op == 72 and a[2:] == (7, stride // int(t[-1])) for op, a in ops)
            if t == "dmat2":
                compile_shader(source, "-hlsl", error="cannot preserve dmat2 uniform layout")

        def layout():
            compile_shader(shader("Record", "Record x = resources.source[i]; x.v.z = double(i); "
                                  "x.mat[1] = x.v; resources.result[i] = x;",
                                  "struct Record { uint a; double3 v; double w; dmat3 mat; int64[2] b; }",
                                  "source: buffer<Record> param: uint"))
            ops = list(instructions(spv))
            offsets = [a[3] for op, a in ops if op == 72 and a[2] == 35 and a[1] > 0]
            assert offsets == [32, 56, 64, 160], offsets
            assert any(op == 71 and a[1:] == (6, 192) for op, a in ops)
            assert sorted(a[0] for op, a in ops if op == 17 and a[0] in (10, 11)) == [10, 11]

        def literal(t, text, bits, declarations="", preamble=""):
            compile_shader(preamble + shader(t, f"resources.result[i] = {text};", declarations))
            values = [a[2] | a[3] << 32 for op, a in instructions(spv) if op == 43 and len(a) == 4]
            assert bits in values, values

        def targets():
            (root / "wide.comp.wgsl").unlink(missing_ok=True)
            log = compile_shader(FLOAT, "-all")
            assert "Metal target omitted" in log and "GLSL ES target omitted" in log, log
            assert "WGSL target omitted by -all" in log and not list(root.glob("wide.comp.wgsl*")), log
            assert (root / "wide.comp.hlsl").is_file() and (root / "wide.glsl.comp").is_file()
            for flags in (("-all", "-wgsl"), ("-wgsl", "-all")):
                compile_shader(FLOAT, *flags, error="WGSL does not support")
            compile_shader(INTEGER, "-metal", "-glsl", "-hlsl")

        def execute(name, flags, backend="spirv"):
            source, reference, count = EXECUTION_CASES[name]
            floating = name == "double"
            feature = "shaderFloat64" if floating else "shaderInt64"
            if backend == "glsl":
                validate_target(source, "-glsl", "glslangValidator", "-V", "wide.comp", "-o", spv)
            elif backend == "hlsl":
                validate_target(source, "-hlsl", dxc, "-spirv", "-T", "cs_6_2", "-E", "main",
                                "-Fo", spv, "wide.comp.hlsl")
            else:
                compile_shader(source, *flags)
            output = root / "values.bin"
            output.unlink(missing_ok=True)
            result = run(Path(runner).resolve(), "--spirv", spv, "--output", output,
                         "--output-size", str(count*32), "--groups", str(count), "1", "1",
                         "--output-binding", "0")
            if result.returncode and f"no suitable device with {feature}" in result.stdout:
                print(f"[SKIP] {backend} {name} {flags} requires Vulkan {feature}")
                return False
            assert result.returncode == 0, result.stdout
            data = output.read_bytes()
            assert len(data) == count*32
            for i, row in enumerate(struct.iter_unpack("<4d" if floating else "<4Q", data)):
                expected = reference(i)
                ok = all(math.isclose(a, b, rel_tol=1e-15) for a, b in zip(row, expected)) if floating else row == expected
                assert ok, (i, row, expected)

        for flags in ((), ("--optimizations", "off", "-debug-info")):
            for name, source in programs():
                check(f"{name} {flags}", compile_shader, source, *flags)
            if runner:
                for name in EXECUTION_CASES:
                    check(f"Vulkan {name} {flags}", execute, name, flags)

        for t in ("int64", "uint64", "double"):
            for n, stride in enumerate((8, 16, 32, 32), 1):
                check("ABI " + shape(t, n), abi, shape(t, n), stride, [10 if t == "double" else 11])
        for n, stride in enumerate((32, 96, 128), 2):
            check(f"ABI dmat{n}", abi, f"dmat{n}", stride, [10])
        check("32-bit only", abi, "float", 4, [])
        check("unused double", compile_shader, shader("uint", "double x = 1.0D; resources.result[i] = i;"), "-wgsl")
        check("struct", layout)
        for t, text, bits in (("uint64", "18446744073709551615UL", 2**64-1),
                              ("int64", "9007199254740993l", 2**53+1),
                              ("uint64", "0xFEDCBA9876543210ul", 0xFEDCBA9876543210),
                              ("uint64", "0b1" + "0"*63 + "uL", 2**63),
                              ("double", "1.0000000000000002D", 0x3ff0000000000001),
                              ("double", "1e100d", 0x54b249ad2594c37d)):
            check(text, literal, t, text, bits)
        check("module constant", literal, "uint64", "M::x", 1 << 40, "import M",
              "module M { const uint64 x = 1UL << 40; }\n")
        check("integer eval", literal, "uint64", "x", (1 << 62) + 2,
              "eval twice :: (uint64 a) -> uint64 { return a*2; } const uint64 x = twice((1ul << 61) + 1UL);")
        check("double eval", literal, "double", "x", 0x4000000000000001,
              "eval twice :: (double a) -> double { return a*2.0d; } const double x = twice(1.0000000000000002D);")
        check("clamp eval", literal, "uint64", "M::x", 2**53 + 1, "import M",
              "module M { const uint64 x = clamp(9007199254740993UL, 0, 0xffffffffffffffffUL); }\n")
        check("double sqrt eval", literal, "double", "M::x", 0x3ff6a09e667f3bcd, "import M",
              "module M { const double x = sqrt(2D); }\n")
        check("overflow eval", literal, "uint64", "M::x", 0, "import M",
              "module M { const uint64 x = 0xffffffffffffffffUL + 1; }\n")
        check("comparing integers", literal, "int64", "x", (1 << 64) - (1 << 53) - 1,
              "eval smaller :: (int64 a, int64 b) -> int64 { if (a < b) { return a; } return b; } "
              "const int64 x = smaller(-9007199254740993L, -9007199254740992L);")
        check("target selection", targets)
        for t, body, error in (
                ("uint64", "resources.result[i] = 18446744073709551616UL;", "out-of-range 64-bit"),
                ("int64", "resources.result[i] = 0x10000000000000000L;", "out-of-range 64-bit"),
                ("double", "resources.result[i] = 1e500D;", "out-of-range double"),
                ("float", "resources.result[i] = double(i);", "cannot implicitly convert"),
                ("uint", "resources.result[i] = uint64(i);", "cannot implicitly convert"),
                ("int64", "resources.result[i] = int64(i) + 0.1;", "mixed precision"),
                ("uint64", "resources.result[uint64(i)] = 1UL;", "index must be"),
                ("uint64", "switch(uint64(i)) {case 1: break;}", "switch selector must be"),
                ("uint64", "atomic_add(resources.result[i], 1ul);", "no matching 64-bit"),
                ("double", "resources.result[i] = sin(double(i));", "no matching 64-bit")):
            check(body, lambda: compile_shader(shader(t, body), error=error))
        for flag, error in (("-metal", "Metal does not support"), ("-wgsl", "WGSL does not support"),
                            ("-gles", "GLSL ES does not support"), ("-gles-direct", "does not support")):
            check(flag, lambda: compile_shader(FLOAT, flag, error=error))
        check("HLSL sqrt", lambda: compile_shader(shader("double", "resources.result[i] = sqrt(double(i));"),
                                                  "-hlsl", error="cannot preserve double precision"))
        check("enums", lambda: compile_shader(shader("uint64", "resources.result[i] = 0UL;",
                                                   "enum Item { Empty, Value(uint64 x) }"),
                                             error="payload slots do not support 64-bit"))
        check("varying", lambda: compile_shader(
            'pipeline V { attributes { position: float3 } pass "Main" { use attributes { position } '
            'vertex { output.position = float4(attributes.position, 1.0); output.v = int64(4); } } }',
            error="32-bit components"))
        if runner:
            for name in EXECUTION_CASES:
                if glsl:
                    check(f"GLSL round trip {name}", execute, name, (), "glsl")
                if dxc:
                    check(f"HLSL round trip {name}", execute, name, (), "hlsl")
        for name, (source, _, _) in EXECUTION_CASES.items():
            if glsl:
                check(name + " GLSL", validate_target, source, "-glsl", "glslangValidator",
                      "-V", "wide.comp", "-o", "glsl.spv")
            if dxc:
                check(name + " HLSL", validate_target, source, "-hlsl", dxc, "-T", "cs_6_2",
                      "-E", "main", "-Fo", "wide.dxil", "wide.comp.hlsl")
            if metal and name != "double":
                check(name + " Metal", validate_target, source, "-metal", "xcrun", "-sdk", "macosx", "metal",
                      "-std=macos-metal2.3", "-c", "wide.comp.metal", "-o", "wide.air")
    print(f"64-bit types {passed} passed, {failed} failed, {skipped} skipped")
    return passed, failed, skipped


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default="build/bwslc")
    parser.add_argument("--runner")
    parser.add_argument("--glsl", action="store_true")
    parser.add_argument("--metal", action="store_true")
    parser.add_argument("--dxc")
    raise SystemExit(bool(run_wide_type_tests(**vars(parser.parse_args()))[1]))

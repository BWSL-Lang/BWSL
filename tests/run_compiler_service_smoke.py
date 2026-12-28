#!/usr/bin/env python3
"""Build and exercise the public compiler-service API with real SPIR-V validation."""
import argparse
import os
from pathlib import Path
import shlex
import struct
import subprocess
import re
from register_namespace_tests import lowering_overflow_shader, overflow_shader

ROOT = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--output', type=Path, default=ROOT / 'build/compiler-service-smoke')
parser.add_argument('--runner', type=Path, help='Run vertex draws and compute dispatches with this equiv_runner')
parser.add_argument('--spirv-tools-library', type=Path, help='Validate in memory using libSPIRV-Tools.a')
args = parser.parse_args()
output = args.output.resolve()
output.mkdir(parents=True, exist_ok=True)
fixtures = output / 'fixtures'
fixtures.mkdir(exist_ok=True)
for name, source in [('LoweringOverflow', lowering_overflow_shader()),
                     ('SSAOverflow', overflow_shader())]:
    source = source.replace('compute "Main" [8,1,1]', 'vertex')
    source = source.replace('pass "Compute"', 'pass "Main"')
    source = source.replace('input.global_id.x', '0u')
    source = source.replace('resources.output[idx]=acc;}}}',
                            'resources.output[idx]=acc;output.position=float4(acc);}'
                            'fragment {output.color=float4(1.0);}}}')
    (fixtures / f'{name}.bwsl').write_text(source, encoding='utf-8')
includes = sorted({p.parent for p in (ROOT / 'src').rglob('*.h')})
binary = output / 'service-smoke'
tools_flags = []
if args.spirv_tools_library:
    tools_flags = ['-DUSE_SPIRV_TOOLS_LIB', f'-I{ROOT / "vendor/SPIRV-Tools/include"}',
                   f'-I{ROOT / "vendor/SPIRV-Headers/include"}', str(args.spirv_tools_library)]
subprocess.run([*shlex.split(os.environ.get('CXX', 'clang++')), '-std=c++20', '-O0',
                *[f'-I{p}' for p in includes], f'-I{ROOT / "vendor"}',
                str(ROOT / 'tests/compiler_service_smoke.cpp'), *tools_flags, '-o', str(binary)], check=True)
result = subprocess.run([str(binary), str(fixtures)], capture_output=True,
                        text=True, timeout=60)
print(result.stdout, end='')
print(result.stderr, end='')
result.check_returncode()
for message in ['Shader register limit exceeded', 'SSA register limit exceeded']:
    assert re.search(r'line [1-9]\d*:[1-9]\d*: ' + message, result.stderr), result.stderr
    assert result.stderr.count(message) == 1, result.stderr
assert 'cannot implicitly convert bool to float' not in result.stderr, result.stderr
assert 'an index must be an int or uint scalar' not in result.stderr, result.stderr

assert re.search(r'Shadowing.bwsl:1:\d+: note: Variable \'value\' shadows parameter declared at ', result.stderr), result.stderr
assert result.stderr.count("Variable 'value' shadows parameter") == 1, result.stderr


def check_vertex_draws(runner, fixtures):
    # Position is tightly packed in the unified data, padded to a std430
    # vec3 stride for separate buffers. Leave gaps and an unused location.
    points = [(-1., -1., 0.), (3., -1., 0.), (-1., 3., 0.)]
    streams = {
        0: b''.join(struct.pack('<3f', *point) for point in points),
        2: struct.pack('<6i', -7, 4, -3, 4, -7, 12),
        3: b''.join(struct.pack('<4I', 0x80000000, y, 5, 7) for y in (3, 11, 7)),
        4: struct.pack('<3f', 1., 3., 5.),
    }
    data = bytearray(256)
    offsets = (16, 0, 96, 144, 236)
    for location, stream in streams.items():
        start = offsets[location]
        data[start:start + len(stream)] = stream
    unified = [data, struct.pack('<5I', *offsets)]
    separate = [b''.join(struct.pack('<3f4x', *point) for point in points),
                streams[2], streams[3], streams[4]]
    for mode, buffers in [('unified', unified), ('separate', separate)]:
        args = []
        for binding, contents in enumerate(buffers, start=3):
            path = fixtures / f'{mode}-{binding}.bin'
            path.write_bytes(contents)
            args.extend(['--raster-ssbo', path, str(binding)])
        for opt in ('on', 'off'):
            name = f'{mode}-{opt}'
            output = fixtures / f'{name}.rgba'
            subprocess.run([runner, '--raster', '--width', '2', '--height', '2', '--set', '0',
                            '--vert-spirv', fixtures / f'{name}.vert.spv',
                            '--frag-spirv', fixtures / f'{name}.frag.spv',
                            '--output', output, '--output-size', '64', *args],
                           check=True, timeout=30)
            for i, pixel in enumerate(struct.iter_unpack('<4f', output.read_bytes())):
                # The triangle spans four pixels along each axis.
                u, v = (i % 2 + 0.5) / 4, (i // 2 + 0.5) / 4
                expected = (-11 + 4*u - 8*v, 42 + 8*u + 4*v, 1 + 2*u + 4*v, 1.)
                assert pixel == expected, (name, i, pixel, expected)
            assert output.stat().st_size == 64
            print(f'Compiler service {name} vertex draw: PASS')


def check_optional_draws(runner, fixtures):
    positions, weights = fixtures / 'positions.bin', fixtures / 'weights.bin'
    positions.write_bytes(struct.pack('<6f', -1, -1, 3, -1, -1, 3))
    weights.write_bytes(struct.pack('<3f', 2, 2, 2))
    for weighted in (False, True):
        inputs = ['--raster-ssbo', positions, '0']
        if weighted:
            inputs.extend(['--raster-ssbo', weights, '1'])
        expected = (6., 7., 3., 1.) if weighted else (11., 13., 3., 1.)
        for opt in ('on', 'off'):
            name = ('weighted-' if weighted else 'base-') + opt
            output = fixtures / f'{name}.rgba'
            subprocess.run([runner, '--raster', '--width', '2', '--height', '2', '--set', '0',
                            '--vert-spirv', fixtures / f'{name}.vert.spv',
                            '--frag-spirv', fixtures / f'{name}.frag.spv',
                            '--output', output, '--output-size', '64', *inputs],
                           check=True, timeout=30)
            assert struct.unpack('<16f', output.read_bytes()) == expected * 4, name
            print(f'Compiler service {name} optional draw: PASS')


def check_compute_dispatches(runner, fixtures):
    values = tuple(5 + i * 7 for i in range(32))
    inputs = fixtures / 'compute-in.bin'
    inputs.write_bytes(struct.pack('<32I', *values))
    for opt in ('on', 'off'):
        output = fixtures / f'compute-{opt}.bin'
        subprocess.run([runner, '--spirv', fixtures / f'compute-{opt}.spv', '--groups', '2', '1', '1',
                        '--set', '1', '--input', inputs, '--input-binding', '0',
                        '--output', output, '--output-binding', '1', '--output-size', '128'],
                       check=True, timeout=30)
        actual = struct.unpack('<32I', output.read_bytes())
        expected = tuple(3 * value + i for i, value in enumerate(values))
        assert actual == expected, (opt, actual, expected)
        print(f'Compiler service compute-{opt} dispatch: PASS')


if args.runner:
    check_vertex_draws(args.runner.resolve(), fixtures)
    check_optional_draws(args.runner.resolve(), fixtures)
    check_compute_dispatches(args.runner.resolve(), fixtures)

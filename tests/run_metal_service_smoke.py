#!/usr/bin/env python3
"""Test native Metal rendering, compute dispatch and hot reload through the service."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--compile-only', action='store_true', help='Build and link without a Metal device')
args = parser.parse_args()
compiler = ['clang++', '-std=c++20', '-O0', f'-I{ROOT / "vendor"}']
compiler.extend(f'-I{p}' for p in sorted({p.parent for p in (ROOT / 'src').rglob('*.h')}))
subprocess.run(['make', 'build/spirv_cross_wrapper.o'], cwd=ROOT, check=True)
with tempfile.TemporaryDirectory(prefix='bwsl-metal-service-') as name:
    temp = Path(name)
    unity = temp / 'compiler.o'
    binary = temp / 'metal-service'
    subprocess.run([*compiler, '-Dmain=bwsl_cli_main', '-c', ROOT / 'src/bwslc.cpp',
                    '-o', unity], check=True)
    subprocess.run([*compiler, '-DUSE_SPIRV_CROSS_LIB', '-fobjc-arc',
                    ROOT / 'tests/metal_service_smoke.mm',
                    ROOT / 'src/core/middleware/bwsl_metal_middleware.mm',
                    unity, ROOT / 'build/spirv_cross_wrapper.o', '-framework', 'Metal',
                    '-framework', 'Foundation', '-o', binary], check=True)
    if not args.compile_only:
        subprocess.run([binary, temp], timeout=60, check=True)

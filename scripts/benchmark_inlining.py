#!/usr/bin/env python3
"""Measure lowering as the number of inlined calls grows."""

import argparse
from pathlib import Path
import re
from statistics import median
import subprocess
from tempfile import TemporaryDirectory


def shader(count: int, distinct_locals: bool = False, conditional: bool = False) -> str:
    lines = []
    previous = "result"
    for n in range(count):
        result = f"result{n}" if distinct_locals else "result"
        decl = "uint " if distinct_locals else ""
        value = f"roundTrip({previous}, {n}u)"
        if conditional:
            value = f"(i & 1u) == 0u ? {value} : {previous}"
        lines.append(f"            {decl}{result} = {value};")
        previous = result
    calls = "\n".join(lines)
    return """pipeline ManyCalls {
    resources { output: buffer<uint> }
    advance :: (uint x, uint y) -> uint { return x * 3u + y; }
    roundTrip :: (uint x, uint y) -> uint { return advance(x, y); }
    pass "P" {
        use resources { output }
        compute "C" [1, 1, 1] {
            uint i = input.global_id.x;
            uint result = i;
""" + calls + """
            resources.output[i] = """ + previous + """;
        }
    }
}
"""


def measure(compiler: Path, source: Path, output: Path) -> tuple[float, bytes]:
    proc = subprocess.run(
        [str(compiler.resolve()), str(source), "-timing", "-validation", "strict", "-o", str(output)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
    )
    timing = re.search(r"IR lowering:\s*([\d.]+) ms", proc.stdout)
    if proc.returncode or not timing:
        raise RuntimeError(f"{compiler} failed for {source.name}\n{proc.stdout}")
    binary, = output.glob("*.spv")
    return float(timing[1]), binary.read_bytes()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, default=Path("build/bwslc"))
    parser.add_argument("--baseline", type=Path, help="Also check for byte-identical SPIR-V")
    parser.add_argument("--runs", type=int, default=9, help="Measured runs after one warm-up")
    parser.add_argument("--distinct-locals", action="store_true",
                        help="Declare a new result at every call to grow the caller's scope")
    parser.add_argument("--conditional", action="store_true",
                        help="Put each inlined call in one arm of a conditional expression")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")

    compilers = {"candidate": args.candidate}
    if args.baseline:
        compilers["baseline"] = args.baseline
    print("Median IR lowering time in milliseconds")
    print(f"{'calls':>8}" + "".join(f"{name:>12}" for name in compilers))
    with TemporaryDirectory() as tmp:
        for count in (32, 128, 384, 768):
            source = Path(tmp) / f"calls_{count}.bwsl"
            source.write_text(shader(count, args.distinct_locals, args.conditional), encoding="utf-8")
            timings = {name: [] for name in compilers}
            reference = None
            for n in range(args.runs + 1):
                order = list(compilers) if n % 2 == 0 else list(reversed(compilers))
                for name in order:
                    elapsed, binary = measure(compilers[name], source, Path(tmp) / f"{name}_{count}_{n}")
                    if reference is None:
                        reference = binary
                    elif binary != reference:
                        raise RuntimeError(f"Different SPIR-V for {count} calls on {name} run {n}")
                    if n:
                        timings[name].append(elapsed)
            print(f"{count:8}" + "".join(f"{median(times):12.3f}" for times in timings.values()))


if __name__ == "__main__":
    main()

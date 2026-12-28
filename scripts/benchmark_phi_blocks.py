#!/usr/bin/env python3
"""Measure CFG, SSA and SPIR-V time on chains of runtime branch merges."""

import argparse
from pathlib import Path
import re
from statistics import median
import subprocess
from tempfile import TemporaryDirectory


def shader(count: int) -> str:
    branches = "".join(f"""            if ((a & {n % 31 + 1}u) != 0u) {{
                a += b ^ {n}u;
                b ^= c;
                c += d;
                d += a;
            }}
""" for n in range(count))
    return """pipeline Branches {
    resources { output: buffer<uint> }
    pass "P" {
        use resources { output }
        compute "C" [1, 1, 1] {
            uint i = input.global_id.x;
            uint a = i;
            uint b = 23u;
            uint c = i + 1u;
            uint d = i + 2u;
""" + branches + """            resources.output[i] = a + b + c + d;
        }
    }
}
"""


def measure(compiler: Path, source: Path, output: Path):
    result = subprocess.run(
        [str(compiler.resolve()), str(source), "-timing", "-validation", "strict", "-o", str(output)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
    )
    times = re.findall(r"(?:CFG \+ SSA|SPIR-V gen|BWSL compile):\s*([\d.]+) ms", result.stdout)
    if result.returncode or len(times) != 3:
        raise RuntimeError(f"{compiler}: {result.stdout}")
    return tuple(map(float, times)), (output / (source.stem + ".comp.spv")).read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, default=Path("build/bwslc"))
    parser.add_argument("--runs", type=int, default=9)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")

    print("Median milliseconds, excluding validation. Every module is validated and byte-compared.")
    print("branches  compiler   CFG + SSA   SPIR-V gen   BWSL compile")
    with TemporaryDirectory() as tmp:
        for count in (64, 256, 512, 1024):
            source = Path(tmp) / f"branches_{count}.bwsl"
            source.write_text(shader(count), encoding="utf-8")
            timings = {"baseline": [], "candidate": []}
            reference = None
            for n in range(args.runs + 1):
                for name in (timings if n % 2 == 0 else reversed(timings)):
                    times, binary = measure(getattr(args, name), source, Path(tmp) / f"{name}_{count}_{n}")
                    if reference is None:
                        reference = binary
                    if binary != reference:
                        raise RuntimeError(f"Different SPIR-V at {count} branches on {name}, run {n}")
                    if n:
                        timings[name].append(times)
            for name, samples in timings.items():
                cfg, spirv, total = map(median, zip(*samples))
                print(f"{count:8} {name:>10} {cfg:11.3f} {spirv:12.3f} {total:14.3f}")


if __name__ == "__main__":
    main()

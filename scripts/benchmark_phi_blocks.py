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


def variable_shader(count: int, group_size: int) -> str:
    """Carry each variable across two branch merges that share a live range."""
    lines = [f"uint a{n} = i + {n + 1}u;" for n in range(count)]
    width = group_size or count
    for start in range(0, count, width):
        group = range(start, min(start + width, count))
        for bit in (0, 1):
            lines.append(f"@branch if ((i & {1 << bit}u) != 0u) {{")
            lines.extend(f"    a{n} += {n + bit + 2}u;" for n in group)
            lines.append("} else {")
            lines.extend(f"    a{n} ^= {n + bit + 5}u;" for n in group)
            lines.append("}")
        lines.extend(f"sum ^= a{n};" for n in group)
    body = "\n            ".join(lines)
    return f"""pipeline Variables {{
    resources {{ output: buffer<uint> }}
    pass "P" {{
        use resources {{ output }}
        compute "C" [8, 1, 1] {{
            uint i = input.global_id.x;
            uint sum = 0u;
            {body}
            resources.output[i] = sum;
        }}
    }}
}}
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
    parser.add_argument("--variables", choices=("wide", "grouped", "isolated"),
                        help="Measure two @branch merges per group, with all variables, four, or one per group")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")

    print("Median milliseconds, excluding validation. Every module is validated and byte-compared.")
    axis = "variables" if args.variables else "branches"
    print(f"{axis:>9}  compiler   CFG + SSA   SPIR-V gen   BWSL compile")
    with TemporaryDirectory() as tmp:
        for count in (64, 256, 512, 1024):
            source = Path(tmp) / f"{axis}_{count}.bwsl"
            group_sizes = {"wide": 0, "grouped": 4, "isolated": 1}
            text = variable_shader(count, group_sizes[args.variables]) if args.variables else shader(count)
            source.write_text(text, encoding="utf-8")
            timings = {"baseline": [], "candidate": []}
            reference = None
            for n in range(args.runs + 1):
                for name in (timings if n % 2 == 0 else reversed(timings)):
                    times, binary = measure(getattr(args, name), source, Path(tmp) / f"{name}_{count}_{n}")
                    if reference is None:
                        reference = binary
                    if binary != reference:
                        raise RuntimeError(f"Different SPIR-V at {count} {axis} on {name}, run {n}")
                    if n:
                        timings[name].append(times)
            for name, samples in timings.items():
                cfg, spirv, total = map(median, zip(*samples))
                print(f"{count:9} {name:>10} {cfg:11.3f} {spirv:12.3f} {total:14.3f}")


if __name__ == "__main__":
    main()

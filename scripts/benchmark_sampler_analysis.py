#!/usr/bin/env python3
"""Time repeated and shared texture/sampler pairs and verify the resulting descriptors."""

import argparse
from pathlib import Path
import re
from statistics import median
import subprocess
from tempfile import TemporaryDirectory


def shader(count: int, shared: bool) -> str:
    width = 8 if shared else 1
    names = {f"t{i}": "texture2D" for i in range(width)}
    names.update({f"s{i}": "sampler" for i in range(width)})
    samples = []
    for i in range(count):
        tex, sampler = i % width, (i // width) % width
        samples.append(f"x += sample(resources.t{tex}, resources.s{sampler}, float2({i % 127 + 1}.0));")
    body = "\n            ".join(samples)
    return f"""pipeline Samples {{
    resources {{ {' '.join(f'{name}: {kind}' for name, kind in names.items())} }}
    pass "Draw" {{
        use resources {{ {', '.join(names)} }}
        vertex {{ output.position = float4(0.0); }}
        fragment {{
            float4 x = float4(0.0);
            {body}
            output.color = x;
        }}
    }}
}}
"""


def measure(compiler: Path, source: Path, output: Path):
    result = subprocess.run(
        [compiler.resolve(), source, "-bindings", "-timing", "-validation", "strict", "-o", output],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
    )
    times = re.findall(r"(?:Lexer \+ Parser|BWSL compile):\s*([\d.]+) ms", result.stdout)
    if result.returncode or len(times) != 2:
        raise RuntimeError(f"{compiler}: {result.stdout}")
    files = ("vert.spv", "frag.spv", "bindings.json")
    return tuple(map(float, times)), tuple((output / f"{source.stem}.{ext}").read_bytes() for ext in files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, default=Path("build/bwslc"))
    parser.add_argument("--runs", type=int, default=9)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    print("   pairs   samples   compiler   lexer+parser(ms)  compile(ms)")
    with TemporaryDirectory(prefix="bwsl-samplers-") as directory:
        root = Path(directory)
        source = root / "Samples.bwsl"
        for shared in (False, True):
            kind = "shared" if shared else "single"
            for count in (64, 1024, 4096):
                source.write_text(shader(count, shared), encoding="utf-8")
                timings = {"baseline": [], "candidate": []}
                reference = None
                for i in range(args.runs + 1):
                    for name in (timings if i % 2 == 0 else reversed(timings)):
                        times, files = measure(getattr(args, name), source, root / name)
                        if reference is None:
                            reference = files
                        elif files != reference:
                            raise RuntimeError(f"SPIR-V or bindings changed for {kind} at {count} samples")
                        if i:
                            timings[name].append(times)
                for name, samples in timings.items():
                    frontend, total = map(median, zip(*samples))
                    print(f"{kind:>8} {count:9} {name:>10} {frontend:18.3f} {total:12.3f}")


if __name__ == "__main__":
    main()

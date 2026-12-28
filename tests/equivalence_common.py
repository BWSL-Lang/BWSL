"""Shared test inputs and numerical checks for Vulkan and WebGPU."""
from __future__ import annotations

import math
from pathlib import Path
import struct


def raster_textures(spec: dict) -> list[dict]:
    """Order array elements for Vulkan and check the consecutive WGSL slots."""
    items = sorted(spec.get("textures", []), key=lambda t: (t["binding"], t.get("array_index", 0)))
    counts = {}
    slots = set()
    for item in items:
        binding = item["binding"]
        index = item.get("array_index", 0)
        if index != counts.get(binding, 0):
            raise ValueError(f"texture binding {binding} needs consecutive array indices starting at zero")
        slot = binding + index
        if slot in slots or not 0 <= slot < 32:
            raise ValueError(f"overlapping or invalid texture slot {slot}")
        slots.add(slot)
        counts[binding] = index + 1
    return items


def ordered_compute_outputs(files: list[Path], name: str, spec: dict) -> list[Path]:
    """Pair generated files with dispatches by pass name, never filename order."""
    passes = spec.get("passes", [{}])
    if not passes or len(files) != len(passes):
        raise ValueError(f"{len(passes)} dispatches but {len(files)} compute shaders")
    if len(files) == 1 and "name" not in passes[0]:
        return files
    names = [entry.get("name") for entry in passes]
    if not all(names) or len(set(names)) != len(names):
        raise ValueError("multi-pass dispatches require unique pass names")
    # Modern outputs end in .comp.spv / .comp.hlsl / .glsl.comp / .comp.wgsl.
    # Older builds used _comp.<suffix>.
    ordered = []
    remaining = list(files)
    for pass_name in names:
        stem = f"{name}_{pass_name}"
        matches = [f for f in remaining
                   if f.name.partition(".")[0] in (stem, stem + "_comp")]
        if len(matches) != 1:
            raise ValueError(f"expected exactly one compute shader for pass {pass_name!r}")
        ordered.append(matches[0])
        remaining.remove(matches[0])
    return ordered


def compare_bytes(reference: bytes, actual: bytes, spec: dict) -> tuple[bool, str]:
    if len(reference) != len(actual):
        return False, f"size mismatch: ref={len(reference)} actual={len(actual)}"

    tolerance = float(spec.get("tolerance", 0.0))
    output_type = spec.get("output_type", "bytes")

    if not math.isfinite(tolerance) or tolerance < 0:
        return False, f"invalid tolerance: {tolerance}"

    if tolerance == 0.0 or output_type == "bytes":
        if reference != actual:
            for i, (r, a) in enumerate(zip(reference, actual)):
                if r != a:
                    return False, f"byte {i}: ref=0x{r:02x} actual=0x{a:02x}"
        return True, ""

    if output_type == "float":
        if len(reference) % 4:
            return False, "float output size must be a multiple of 4"
        count = len(reference) // 4
        ref_vals = struct.unpack(f"<{count}f", reference)
        act_vals = struct.unpack(f"<{count}f", actual)
    else:
        return False, f"unsupported output_type for tolerance: {output_type}"

    for i, (r, a) in enumerate(zip(ref_vals, act_vals)):
        if r == a:
            continue  # Includes matching signed infinities.
        if not math.isfinite(r) or not math.isfinite(a):
            return False, f"element {i}: non-finite mismatch ref={r} actual={a}"
        if abs(r - a) > tolerance:
            return False, f"element {i}: ref={r:.6f} actual={a:.6f} diff={abs(r-a):.6g}"
    return True, ""

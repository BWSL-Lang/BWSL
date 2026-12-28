"""Numerical references for the triangle fixtures, independent of the compiler."""
from __future__ import annotations

import math
import struct

from equivalence_common import compare_bytes


def _texture_color(kind: str, spec: dict, u: float, v: float, scale: float) -> tuple:
    # Each texture covers the viewport exactly, with one sample per texel.
    def sample(index):
        tex = spec["textures"][index]
        x, y = int(u * tex["width"]), int(v * tex["height"])
        # Round the sample to binary32 before any shader arithmetic.
        pixel = tex["pixels"][y * tex["width"] + x]
        return struct.unpack("<4f", struct.pack("<4f", *(channel * scale for channel in pixel)))

    r, g, b, a = color = sample(0)
    if kind in ("tex_read", "tex_param"):
        return color
    if kind == "tex_multi":
        return tuple((3 * x + y) / 4 for x, y in zip(color, sample(1)))
    if kind == "tex_invert":
        return 1 - r, 1 - g, 1 - b, a
    if kind == "tex_swizzle":
        return b, g, r, a
    if kind == "tex_scale_ubo":
        gain = spec["resources"][0]["values"][0]
        return r * gain, g * gain, b * gain, a
    raise ValueError(f"unknown texture reference {kind!r}")


def _color(kind: str, spec: dict, x: int, y: int, u: float, v: float, target: int) -> tuple:
    if kind == "uv_gradient" or (kind == "mrt" and target == 0):
        return u, v, 0.25, 1
    if kind == "mrt":
        return max(u, v), min(u, v), 0, 1
    if kind == "checkerboard":
        return (0.80, 0.85, 0.90, 1) if (x // 4 + y // 4) % 2 else (0.15, 0.20, 0.30, 1)
    if kind == "fragcoord":
        return (x + 0.5) / 16, (y + 0.5) / 16, 0.5, 1
    if kind == "depth_constant":
        return 0.1, 0.2, 0.3, 1
    if kind == "depth_interp":
        return 2 * u - 1, 2 * v - 1, 0, 1
    if kind == "depth_write":
        return u, v, 0.25 + 0.5 * u, 1
    if kind == "discard":
        r2 = (u - 0.5) ** 2 + (v - 0.5) ** 2
        f = 1 - 5 * r2
        return (f, f / 2, f / 4, 1) if r2 <= 0.2 else (0, 0, 0, 0)
    if kind == "loop_sum":
        total = u * 36 / 100
        product = math.prod(1 + v * i / 50 for i in range(1, 9))
        return total / 2, product - 1, total + product - 1, 1
    if kind == "matrix_mul":
        c, s = math.cos(2 * u), math.sin(2 * u)
        a, b = u - 0.5, v - 0.5
        return c * a + s * b + 0.5, c * b - s * a + 0.5, 0.5, 1
    if kind == "smoothstep_clamp":
        t = min(1, max(0, 2 * v - 0.5))
        return int(u >= 0.5), t * t * (3 - 2 * t), min(1, max(0, 1.5 * u - 0.25)), t
    if kind == "struct_ctor":
        factor, bias = 0.8 - u / 2, v / 5
        return u * factor + bias, v * factor + bias, factor / 2 + bias, 1
    if kind == "struct_varying":
        intensity = u + v / 2
        return u * intensity, v * intensity, (1 - u) * u * intensity, 1
    if kind == "swizzle":
        return (1 - v + u) / 2, u * v, (1 - u) * (1 - v) ** 2, 1
    if kind == "trig":
        return ((math.sin(3 * u) + math.cos(2 * v)) / 4 + 0.5, math.expm1(u / 2) / 2,
                0.75 * math.log1p(v), (u + 0.1) ** 1.5)
    if kind == "vec_ops":
        a, b = (u + 0.2, v + 0.2, 1), (v + 0.1, 0.3 - u, 0.5)
        scale = math.hypot(*a) * math.hypot(*b)
        dot = sum(p * q for p, q in zip(a, b)) / scale
        cross_z = (a[0] * b[1] - a[1] * b[0]) / scale
        return (dot + 1) / 2, math.sqrt(max(0, 1 - dot * dot)), (cross_z + 1) / 2, 1
    if kind == "ubo_matrix":
        # Invert the diagonal scale. The fixture's original triangle in UV
        # space is (0,0), (2,0), (0,2). The far edge is excluded by rasterization.
        matrix = spec["resources"][0]["values"]
        u = 0.5 + (u - 0.5) / matrix[0]
        v = 0.5 + (v - 0.5) / matrix[5]
        return (u, v, 0.5, 1) if u >= 0 and v >= 0 and u + v < 2 else (0, 0, 0, 0)
    if kind in ("multi_ubo", "ubo_tint"):
        r, g, b, a = spec["resources"][-1]["values"]
        return u * r, v * g, b, a
    if kind in ("ssbo_read", "ubo_plus_ssbo"):
        index = y if kind == "ssbo_read" else x
        return spec["resources"][-1]["values"][min(index, 15)], u, v, 1
    if kind == "vertex_ssbo":
        return u, v, u * v, 1
    raise ValueError(f"unknown raster reference {kind!r}")


def compare_raster_colors(images: list[list], actual: bytes, spec: dict) -> tuple[bool, str]:
    """Require one conversion rule to match every RGBA32Float pixel."""
    if not images:
        return False, "no reference image"
    for colors in images:
        expected = struct.pack(f"<{len(colors)}f", *colors)
        ok, detail = compare_bytes(expected, actual, spec)
        if ok:
            return True, ""
    return False, detail


def raster_reference(spec: dict, *, webgpu: bool = False) -> tuple[list[list], list | None]:
    """Return complete candidate color images and, for depth fixtures, a depth image."""
    kind = spec.get("raster_reference")
    if not kind:
        images = [spec["expected_values"]] if "expected_values" in spec else []
        return images, spec.get("expected_depth")
    width, height = spec["width"], spec["height"]
    # Metal and Lavapipe round UNORM8 samples differently. One divides
    # directly by 255, the other multiplies by a binary32 reciprocal.
    # Model both with exact image comparisons, keeping the original tolerance.
    scales = ()
    if kind.startswith("tex_"):
        scales = (1 / 255, struct.unpack("<f", struct.pack("<f", 1 / 255))[0])
    images = [[], []] if scales else [[]]
    depths = []
    for target in range(spec.get("mrt", 1)):
        for y in range(height):
            # Both readbacks start at framebuffer row zero. Vulkan uses a
            # positive viewport height here. WebGPU maps NDC +1 to the top.
            v = (y + 0.5) / height
            if webgpu:
                v = 1 - v
            for x in range(width):
                u = (x + 0.5) / width
                if scales:
                    for image, scale in zip(images, scales):
                        image.extend(_texture_color(kind, spec, u, v, scale))
                else:
                    images[0].extend(_color(kind, spec, x, y, u, v, target))
                if kind == "depth_constant":
                    depths.append(0.75)
                elif kind == "depth_interp":
                    # Barycentric weights are (1 - u/2 - v/2, u/2, v/2).
                    depths.append(0.1 + 0.4 * u + 0.2 * v)
                elif kind == "depth_write":
                    depths.append(0.25 + 0.5 * u)
    return images, depths or None

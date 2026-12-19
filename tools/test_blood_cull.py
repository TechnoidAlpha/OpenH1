#!/usr/bin/env python3
"""Unit tests for CPU blood decal frustum culling & tight screen-space tile-rect dispatch.

Compiles the exact production C implementation of xgpu_vulkan_lt2_blood_screen_rect()
from port/linux/vulkan/xgpu_vulkan_lt2_visibility.c with -std=gnu89 -Wall -Wextra -Werror
and validates every edge case against an exact per-pixel 3D ray-sphere intersection oracle:
  1. Empty / invalid / NaN decals -> culled (returns 0)
  2. Behind-camera decals (z + R <= 0) -> culled (returns 0)
  3. Off-screen left / right / top / bottom decals -> culled (returns 0)
  4. Camera inside sphere / grazing near plane -> conservative full_rect fallback
  5. Tight single on-screen decal (center, corner, small bootprint, stretched aspect smear)
  6. Multi-decal union mixed with off-screen & behind-camera decals
  7. Skewed non-orthogonal camera basis, off-center jitter, asymmetric FOV, ultrawide/4:3,
     and split-screen sub-viewport clipping (corners != full_rect)
  8. Degenerate camera basis fallback
  9. Shader & host wiring contract check (lt2_pbr_blood.comp + pt_dlss_rr.c)

Runnable both with pytest (`python3 -m pytest -q tools/test_blood_cull.py`)
and standalone (`python3 tools/test_blood_cull.py`).
"""

from __future__ import annotations

import ctypes
import math
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VIS_C = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2_visibility.c"
BLOOD_COMP = ROOT / "port/linux/vulkan/lt/lt2_pbr_blood.comp"
DLSS_RR_C = ROOT / "port/linux/vulkan/pt/pt_dlss_rr.c"

Mat4 = (ctypes.c_float * 4) * 4
Rect4 = ctypes.c_int32 * 4


class BloodDecal(ctypes.Structure):
    _fields_ = [
        ("pos", ctypes.c_float * 3),
        ("radius", ctypes.c_float),
        ("normal", ctypes.c_float * 3),
        ("age_sec", ctypes.c_float),
        ("tangent", ctypes.c_float * 3),
        ("aspect", ctypes.c_float),
        ("species_flags", ctypes.c_uint32),
        ("seed", ctypes.c_uint32),
        ("intensity", ctypes.c_float),
        ("slab_depth", ctypes.c_float),
    ]


_LIB_CACHE: tuple[tempfile.TemporaryDirectory[str], ctypes.CDLL] | None = None


def _extract_blood_c_snippet() -> str:
    text = VIS_C.read_text(encoding="utf-8")
    start_marker = "/* BLOOD_SCREEN_RECT_BEGIN */"
    end_marker = "/* BLOOD_SCREEN_RECT_END */"
    i0 = text.index(start_marker)
    i1 = text.index(end_marker) + len(end_marker)
    return text[i0:i1]


def _load_lib() -> ctypes.CDLL:
    global _LIB_CACHE
    if _LIB_CACHE is not None:
        return _LIB_CACHE[1]

    cc = shutil.which("clang") or shutil.which("gcc")
    assert cc is not None, "clang or gcc is required to compile blood cull test"

    tmpdir = tempfile.TemporaryDirectory(prefix="blood_cull_test_")
    src_path = Path(tmpdir.name) / "blood_cull_harness.c"
    so_path = Path(tmpdir.name) / "libblood_cull.so"

    snippet = _extract_blood_c_snippet()
    harness = f"""
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct xgpu_world_rt_blood_decal
{{
    float pos[3];
    float radius;
    float normal[3];
    float age_sec;
    float tangent[3];
    float aspect;
    uint32_t species_flags;
    uint32_t seed;
    float intensity;
    float slab_depth;
}};

{snippet}
"""
    src_path.write_text(harness, encoding="utf-8")

    cmd = [
        cc,
        "-std=gnu89",
        "-ffp-contract=off",
        "-shared",
        "-fPIC",
        "-Wall",
        "-Wextra",
        "-Werror",
        str(src_path),
        "-lm",
        "-o",
        str(so_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Failed to compile blood_cull_harness.c:\n{res.stderr}")

    lib = ctypes.CDLL(str(so_path))
    lib.xgpu_vulkan_lt2_blood_screen_rect.argtypes = [
        ctypes.POINTER(ctypes.c_float * 4),
        ctypes.POINTER(ctypes.c_int32),
        ctypes.POINTER(ctypes.c_int32),
        ctypes.POINTER(BloodDecal),
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_int32),
    ]
    lib.xgpu_vulkan_lt2_blood_screen_rect.restype = ctypes.c_int
    _LIB_CACHE = (tmpdir, lib)
    return lib


def make_camera(
    eye=(0.0, 0.0, 0.0),
    forward=(0.0, 0.0, 1.0),
    right=(1.0, 0.0, 0.0),
    down=(0.0, 1.0, 0.0),
    fov_y_deg=70.0,
    aspect=16.0 / 9.0,
    off_ndc=(0.0, 0.0),
) -> tuple[Mat4, tuple[tuple[float, float, float], ...]]:
    tan_y = math.tan(math.radians(fov_y_deg) * 0.5)
    tan_x = tan_y * aspect
    r = (right[0] * tan_x, right[1] * tan_x, right[2] * tan_x)
    d = (down[0] * tan_y, down[1] * tan_y, down[2] * tan_y)
    m = (
        forward[0] + r[0] * off_ndc[0] + d[0] * off_ndc[1],
        forward[1] + r[1] * off_ndc[0] + d[1] * off_ndc[1],
        forward[2] + r[2] * off_ndc[0] + d[2] * off_ndc[1],
    )
    return make_camera_raw(eye, m, r, d)


def make_camera_raw(
    eye: tuple[float, float, float],
    middle: tuple[float, float, float],
    right: tuple[float, float, float],
    down: tuple[float, float, float],
) -> tuple[Mat4, tuple[tuple[float, float, float], ...]]:
    cam = Mat4()
    rows = [
        (eye[0], eye[1], eye[2], 0.0),
        (middle[0], middle[1], middle[2], 0.0),
        (right[0], right[1], right[2], 0.0),
        (down[0], down[1], down[2], 0.0),
    ]
    for i, row in enumerate(rows):
        for j, v in enumerate(row):
            cam[i][j] = v
    return cam, (eye, middle, right, down)


def make_decal(pos, radius=0.35, aspect=1.0, slab_depth=0.25) -> BloodDecal:
    d = BloodDecal()
    d.pos[0], d.pos[1], d.pos[2] = pos
    d.radius = radius
    d.normal[0], d.normal[1], d.normal[2] = (0.0, 0.0, 1.0)
    d.age_sec = 1.0
    d.tangent[0], d.tangent[1], d.tangent[2] = (1.0, 0.0, 0.0)
    d.aspect = aspect
    d.species_flags = 0
    d.seed = 12345
    d.intensity = 1.0
    d.slab_depth = slab_depth
    return d


def call_cull(cam: Mat4, corners: tuple[int, int, int, int], full_rect: tuple[int, int, int, int], decals: list[BloodDecal]):
    lib = _load_lib()
    c_corners = Rect4(*corners)
    c_full = Rect4(*full_rect)
    c_out = Rect4(-1, -1, -1, -1)
    n = len(decals)
    arr = (BloodDecal * max(n, 1))()
    for i, d in enumerate(decals):
        arr[i] = d
    vis = lib.xgpu_vulkan_lt2_blood_screen_rect(cam, c_corners, c_full, arr, n, c_out)
    return int(vis), (int(c_out[0]), int(c_out[1]), int(c_out[2]), int(c_out[3]))


def exact_ray_sphere_hit_bounds(
    cam_vecs: tuple[tuple[float, float, float], ...],
    corners: tuple[int, int, int, int],
    full_rect: tuple[int, int, int, int],
    decals: list[BloodDecal],
    stride: int = 2,
) -> tuple[int, int, int, int] | None:
    """Brute-force exact ray-sphere intersection oracle matching lt2_pbr_blood.comp."""
    eye, middle, right, down = cam_vecs
    vp_w = float(corners[2] - corners[0])
    vp_h = float(corners[3] - corners[1])
    spheres = []
    for d in decals:
        if not (d.radius > 1e-4 and d.slab_depth > 1e-4):
            continue
        if any(math.isnan(d.pos[k]) for k in range(3)):
            continue
        asp = d.aspect if (not math.isnan(d.aspect) and d.aspect > 1.0) else 1.0
        # Stage 1 exact bounding sphere radius: sqrt((r * asp * 1.35)^2 + slab^2),
        # and also test Stage 0 r_bound = r * asp * 1.35 + slab + 0.05!
        r_bound = d.radius * asp * 1.35 + d.slab_depth + 0.05
        spheres.append((d.pos[0] - eye[0], d.pos[1] - eye[1], d.pos[2] - eye[2], r_bound * r_bound))
    if not spheres:
        return None

    hx0, hy0, hx1, hy1 = full_rect[2], full_rect[3], full_rect[0], full_rect[1]
    any_hit = False
    for py in range(full_rect[1], full_rect[3], stride):
        sy = (py + 0.5 - corners[1]) * 2.0 / vp_h - 1.0
        for px in range(full_rect[0], full_rect[2], stride):
            sx = (px + 0.5 - corners[0]) * 2.0 / vp_w - 1.0
            rx = middle[0] + right[0] * sx + down[0] * sy
            ry = middle[1] + right[1] * sx + down[1] * sy
            rz = middle[2] + right[2] * sx + down[2] * sy
            r2 = rx * rx + ry * ry + rz * rz
            for wx, wy, wz, rad2 in spheres:
                # Ray t * R intersects sphere (W, rad) for t > 0 iff
                # either |W|^2 <= rad^2 or (dot(W, R) > 0 and |W|^2 - dot(W,R)^2/|R|^2 <= rad^2)
                w2 = wx * wx + wy * wy + wz * wz
                dot_wr = wx * rx + wy * ry + wz * rz
                if w2 <= rad2 or (dot_wr > 0.0 and (w2 - (dot_wr * dot_wr) / r2) <= rad2):
                    any_hit = True
                    if px < hx0:
                        hx0 = px
                    if py < hy0:
                        hy0 = py
                    if px + 1 > hx1:
                        hx1 = px + 1
                    if py + 1 > hy1:
                        hy1 = py + 1
                    break
    return (hx0, hy0, hx1, hy1) if any_hit else None


def assert_tile_aligned_and_covers(out_rect, full_rect, oracle_rect, max_pad_px=24):
    x0, y0, x1, y1 = out_rect
    fx0, fy0, fx1, fy1 = full_rect
    assert fx0 <= x0 < x1 <= fx1, f"out_rect {out_rect} outside full_rect {full_rect}"
    assert fy0 <= y0 < y1 <= fy1, f"out_rect {out_rect} outside full_rect {full_rect}"
    assert (x0 - fx0) % 8 == 0, f"x0={x0} not 8px-aligned to {fx0}"
    assert (y0 - fy0) % 8 == 0, f"y0={y0} not 8px-aligned to {fy0}"
    assert (x1 == fx1) or ((x1 - fx0) % 8 == 0), f"x1={x1} not 8px-aligned to {fx0} or clamped to {fx1}"
    assert (y1 == fy1) or ((y1 - fy0) % 8 == 0), f"y1={y1} not 8px-aligned to {fy0} or clamped to {fy1}"
    if oracle_rect is not None:
        ox0, oy0, ox1, oy1 = oracle_rect
        assert x0 <= ox0, f"CLIPPED LEFT: out_rect={out_rect}, oracle={oracle_rect}"
        assert y0 <= oy0, f"CLIPPED TOP: out_rect={out_rect}, oracle={oracle_rect}"
        assert x1 >= ox1, f"CLIPPED RIGHT: out_rect={out_rect}, oracle={oracle_rect}"
        assert y1 >= oy1, f"CLIPPED BOTTOM: out_rect={out_rect}, oracle={oracle_rect}"
        # Also verify tightness (no excessive waste!)
        assert (ox0 - x0) <= max_pad_px, f"LEFT too loose: out={out_rect}, oracle={oracle_rect}"
        assert (oy0 - y0) <= max_pad_px, f"TOP too loose: out={out_rect}, oracle={oracle_rect}"
        assert (x1 - ox1) <= max_pad_px, f"RIGHT too loose: out={out_rect}, oracle={oracle_rect}"
        assert (y1 - oy1) <= max_pad_px, f"BOTTOM too loose: out={out_rect}, oracle={oracle_rect}"


def test_empty_and_invalid_decals():
    cam, _ = make_camera()
    rect = (0, 0, 1920, 1080)
    vis, _ = call_cull(cam, rect, rect, [])
    assert vis == 0

    invalid = [
        make_decal((0.0, 0.0, 5.0), radius=0.0, slab_depth=0.25),
        make_decal((0.0, 0.0, 5.0), radius=0.5, slab_depth=0.0),
        make_decal((float("nan"), 0.0, 5.0), radius=0.5, slab_depth=0.25),
    ]
    vis, _ = call_cull(cam, rect, rect, invalid)
    assert vis == 0


def test_behind_camera_culled():
    cam, _ = make_camera(eye=(10.0, 20.0, 30.0))
    rect = (0, 0, 1920, 1080)
    decals = [
        make_decal((10.0, 20.0, 25.0), radius=0.5, slab_depth=0.25),
        make_decal((12.0, 18.0, 20.0), radius=1.2, aspect=2.0, slab_depth=0.4),
    ]
    vis, _ = call_cull(cam, rect, rect, decals)
    assert vis == 0


def test_offscreen_four_sides_culled():
    cam, _ = make_camera(fov_y_deg=70.0, aspect=16.0 / 9.0)
    rect = (0, 0, 1920, 1080)
    # At z = 10, half-height = 10 * tan(35) = 7.002, half-width = 12.448
    for pos in [
        (-16.0, 0.0, 10.0),  # far left
        (16.0, 0.0, 10.0),   # far right
        (0.0, -10.0, 10.0),  # far top
        (0.0, 10.0, 10.0),   # far bottom
    ]:
        vis, _ = call_cull(cam, rect, rect, [make_decal(pos, radius=0.5, slab_depth=0.25)])
        assert vis == 0, f"Expected offscreen cull for pos={pos}"


def test_camera_inside_and_near_plane_fallback():
    cam, _ = make_camera(eye=(5.0, 5.0, 5.0))
    rect = (0, 0, 1920, 1080)
    # Camera strictly inside sphere
    vis, out = call_cull(cam, rect, rect, [make_decal((5.0, 5.0, 5.2), radius=0.5, slab_depth=0.25)])
    assert vis == 1 and out == rect
    # Sphere grazing near plane (r_bound = 0.5*1.35 + 0.25 + 0.05 = 0.975, z = 0.98 <= 0.975*1.01 + 0.02 = 1.00475)
    vis, out = call_cull(cam, rect, rect, [make_decal((5.0, 5.0, 5.98), radius=0.5, slab_depth=0.25)])
    assert vis == 1 and out == rect


def test_tight_single_decal_and_ray_oracle():
    cam, cam_vecs = make_camera(fov_y_deg=70.0, aspect=16.0 / 9.0)
    rect = (0, 0, 640, 360)

    cases = [
        # Center small splatter
        make_decal((0.0, 0.0, 12.0), radius=0.30, aspect=1.0, slab_depth=0.20),
        # Stretched directional smear near bottom-right corner
        make_decal((5.5, 2.8, 10.0), radius=0.45, aspect=2.4, slab_depth=0.25),
        # Partially clipped at left edge
        make_decal((-12.2, -1.5, 10.0), radius=0.60, aspect=1.5, slab_depth=0.30),
        # Tiny distant bootprint
        make_decal((2.0, 1.0, 25.0), radius=0.14, aspect=1.0, slab_depth=0.10),
    ]
    for d in cases:
        vis, out = call_cull(cam, rect, rect, [d])
        oracle = exact_ray_sphere_hit_bounds(cam_vecs, rect, rect, [d], stride=1)
        assert vis == 1
        assert oracle is not None
        assert_tile_aligned_and_covers(out, rect, oracle, max_pad_px=20)
        area_frac = ((out[2] - out[0]) * (out[3] - out[1])) / float(640 * 360)
        assert area_frac < 0.15, f"Expected tight rect (<15% area), got {area_frac:.2%}: {out}"


def test_multi_decal_union_with_culled_siblings():
    cam, cam_vecs = make_camera(fov_y_deg=70.0, aspect=16.0 / 9.0)
    rect = (0, 0, 640, 360)
    decals = [
        make_decal((-3.0, -1.5, 15.0), radius=0.35, slab_depth=0.20),  # visible upper-left
        make_decal((2.5, 1.0, 14.0), radius=0.40, aspect=1.8, slab_depth=0.20),  # visible lower-right
        make_decal((0.0, 0.0, -8.0), radius=1.0, slab_depth=0.30),    # behind camera (must not expand)
        make_decal((30.0, 0.0, 10.0), radius=0.5, slab_depth=0.25),   # offscreen right (must not expand)
        make_decal((0.0, -25.0, 10.0), radius=0.5, slab_depth=0.25),  # offscreen top (must not expand)
    ]
    vis, out = call_cull(cam, rect, rect, decals)
    oracle = exact_ray_sphere_hit_bounds(cam_vecs, rect, rect, decals, stride=1)
    assert vis == 1 and oracle is not None
    assert_tile_aligned_and_covers(out, rect, oracle, max_pad_px=20)
    # Union should still be much smaller than full screen
    area_frac = ((out[2] - out[0]) * (out[3] - out[1])) / float(640 * 360)
    assert area_frac < 0.35


def test_skewed_fov_jitter_and_splitscreen_subviewport():
    # 1. Off-center jittered + ultrawide 21:9 + asymmetric/skewed non-orthogonal camera basis
    cam, cam_vecs = make_camera_raw(
        eye=(3.0, -2.0, 1.5),
        middle=(0.18, 0.95, -0.25),
        right=(1.15, -0.10, 0.08),
        down=(-0.06, 0.22, 0.58),
    )
    rect = (0, 0, 688, 288)
    decals = [
        make_decal((3.0 + 0.18 * 10.0 + 1.15 * 0.3, -2.0 + 0.95 * 10.0, 1.5 - 0.25 * 10.0 + 0.58 * 0.2),
                   radius=0.35, aspect=1.6, slab_depth=0.20),
        make_decal((3.0 + 0.18 * 14.0 - 1.15 * 0.5, -2.0 + 0.95 * 14.0, 1.5 - 0.25 * 14.0 - 0.58 * 0.4),
                   radius=0.25, aspect=1.0, slab_depth=0.15),
    ]
    vis, out = call_cull(cam, rect, rect, decals)
    oracle = exact_ray_sphere_hit_bounds(cam_vecs, rect, rect, decals, stride=1)
    assert vis == 1 and oracle is not None
    assert_tile_aligned_and_covers(out, rect, oracle, max_pad_px=24)

    # 2. Split-screen sub-viewport where full_rect is clipped inside corners
    cam2, cam2_vecs = make_camera(fov_y_deg=90.0, aspect=4.0 / 3.0, off_ndc=(0.04, -0.03))
    corners = (100, 50, 740, 530)
    full_rect = (160, 90, 640, 450)
    d_sub = make_decal((0.5, -0.4, 8.0), radius=0.40, aspect=1.3, slab_depth=0.20)
    vis2, out2 = call_cull(cam2, corners, full_rect, [d_sub])
    oracle2 = exact_ray_sphere_hit_bounds(cam2_vecs, corners, full_rect, [d_sub], stride=1)
    assert vis2 == 1 and oracle2 is not None
    assert_tile_aligned_and_covers(out2, full_rect, oracle2, max_pad_px=24)


def test_degenerate_camera_fallback():
    cam, _ = make_camera_raw((0.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, 0.0, 1.0), (0.0, 1.0, 0.0))
    rect = (0, 0, 1920, 1080)
    vis, out = call_cull(cam, rect, rect, [make_decal((0.0, 0.0, 5.0))])
    assert vis == 1 and out == rect
    vis0, _ = call_cull(cam, rect, rect, [make_decal((0.0, 0.0, 5.0), radius=0.0)])
    assert vis0 == 0


def test_shader_and_host_wiring_contract():
    shader = BLOOD_COMP.read_text(encoding="utf-8")
    assert "ivec2 pixel = ivec2(gl_GlobalInvocationID.xy) + own.rect.xy;" in shader
    assert "bool px_valid = all(lessThan(pixel, own.rect.zw));" in shader
    assert "ivec2 vp_origin = own.corners.xy;" in shader

    rr_src = DLSS_RR_C.read_text(encoding="utf-8")
    assert "xgpu_vulkan_lt2_blood_decals_screen_rect(" in rr_src
    assert "memcpy(blood_own.rect, blood_rect, sizeof(blood_own.rect));" in rr_src
    assert "blood_rect[2] - blood_rect[0] + 7" in rr_src


def main() -> int:
    tests = [
        test_empty_and_invalid_decals,
        test_behind_camera_culled,
        test_offscreen_four_sides_culled,
        test_camera_inside_and_near_plane_fallback,
        test_tight_single_decal_and_ray_oracle,
        test_multi_decal_union_with_culled_siblings,
        test_skewed_fov_jitter_and_splitscreen_subviewport,
        test_degenerate_camera_fallback,
        test_shader_and_host_wiring_contract,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"All {len(tests)} blood cull tests passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

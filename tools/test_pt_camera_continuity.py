#!/usr/bin/env python3
"""Unit tests for canonical per-frame camera continuity (port/linux/vulkan/pt/pt_camera.{h,c}).

Compiles port/linux/vulkan/pt/pt_camera.c directly with clang into a temporary shared library
and exercises all continuity & cut-classification cases via ctypes:
  1. First frame -> is_cut=1 (PT_CAM_CUT_FIRST)
  2. Stationary frame -> is_still=1, is_cut=0
  3. Normal walking (0.15 wu/frame) -> is_still=0, is_cut=0, is_smooth_high_speed=0
  4. Smooth Pelican fly-in (2.8..3.4 wu/frame, accelerating/turning gently) -> is_cut=0, is_smooth_high_speed=1
  5. Instant teleport (4.0 wu jump from rest, > 5.0 wu jump, or 90 deg velocity reversal) -> is_cut=1 (JUMP)
  6. Instant 180 deg / 90 deg camera snap -> is_cut=1 (ROTATION), while fast smooth mouse turn stays continuous
  7. BSP switch / projection change (FOV, near/far, corners, resolution) / Photo Mode toggle -> is_cut=1

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_camera_continuity.py`)
and standalone (`python3 tools/test_pt_camera_continuity.py`).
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
PT_DIR = ROOT / "port/linux/vulkan/pt"
PT_CAMERA_C = PT_DIR / "pt_camera.c"

PT_CAM_CUT_NONE = 0
PT_CAM_CUT_FIRST = 1 << 0
PT_CAM_CUT_BSP = 1 << 1
PT_CAM_CUT_JUMP = 1 << 2
PT_CAM_CUT_ROTATION = 1 << 3
PT_CAM_CUT_PROJECTION = 1 << 4
PT_CAM_CUT_MODE = 1 << 5


class PtCameraContinuity(ctypes.Structure):
    _fields_ = [
        ("is_cut", ctypes.c_int),
        ("is_still", ctypes.c_int),
        ("is_smooth_high_speed", ctypes.c_int),
        ("cut_reason", ctypes.c_uint32),
        ("speed", ctypes.c_float),
        ("prev_speed", ctypes.c_float),
        ("eye", ctypes.c_float * 3),
        ("prev_eye", ctypes.c_float * 3),
        ("velocity", ctypes.c_float * 3),
        ("pan_factor", ctypes.c_float),
        ("rot_sin", ctypes.c_float),
        ("fov_delta", ctypes.c_float),
        ("depth_range_delta", ctypes.c_float),
        ("initialized", ctypes.c_int),
        ("has_prev_velocity", ctypes.c_int),
        ("prev_velocity", ctypes.c_float * 3),
        ("last_eye", ctypes.c_float * 3),
        ("last_bsp_generation", ctypes.c_uint64),
    ]


Mat4 = (ctypes.c_float * 4) * 4
Corners4 = ctypes.c_int32 * 4


_LIB_CACHE: tuple[tempfile.TemporaryDirectory[str], ctypes.CDLL] | None = None


def _load_lib() -> ctypes.CDLL:
    global _LIB_CACHE
    if _LIB_CACHE is not None:
        return _LIB_CACHE[1]

    cc = shutil.which("clang") or shutil.which("gcc")
    assert cc is not None, "clang or gcc is required to compile pt_camera.c"

    tmpdir = tempfile.TemporaryDirectory(prefix="pt_camera_test_")
    so_path = Path(tmpdir.name) / "libpt_camera.so"
    cmd = [
        cc,
        "-std=gnu11",
        "-ffp-contract=off",
        "-shared",
        "-fPIC",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{PT_DIR}",
        str(PT_CAMERA_C),
        "-lm",
        "-o",
        str(so_path),
    ]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    assert proc.returncode == 0, f"Failed to compile pt_camera.c:\n{proc.stdout}"

    lib = ctypes.CDLL(str(so_path))
    lib.pt_camera_continuity_init.argtypes = [ctypes.POINTER(PtCameraContinuity)]
    lib.pt_camera_continuity_init.restype = None

    lib.pt_camera_continuity_update.argtypes = [
        ctypes.POINTER(PtCameraContinuity),
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_uint64,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    lib.pt_camera_continuity_update.restype = None

    lib.pt_camera_continuity_note_bsp_switch.argtypes = [
        ctypes.POINTER(PtCameraContinuity),
        ctypes.c_uint64,
    ]
    lib.pt_camera_continuity_note_bsp_switch.restype = None

    _LIB_CACHE = (tmpdir, lib)
    return lib


def make_camera(
    eye: tuple[float, float, float] = (0.0, 0.0, 0.0),
    yaw_deg: float = 0.0,
    pitch_deg: float = 0.0,
    fov_tan_h: float = 0.9,
    fov_tan_v: float = 0.50625,
    near: float = 0.0625,
    far: float = 1024.0,
) -> Mat4:
    """Build Halo LT2 camera basis: [0]=eye+near, [1]=forward+far, [2]=right, [3]=down."""
    yaw = math.radians(yaw_deg)
    pitch = math.radians(pitch_deg)
    cp = math.cos(pitch)
    sp = math.sin(pitch)
    cy = math.cos(yaw)
    sy = math.sin(yaw)

    fwd = (cy * cp, sy * cp, sp)
    right = (-sy, cy, 0.0)
    # down = fwd x right (screen y points down)
    down = (
        fwd[1] * right[2] - fwd[2] * right[1],
        fwd[2] * right[0] - fwd[0] * right[2],
        fwd[0] * right[1] - fwd[1] * right[0],
    )

    m = Mat4()
    m[0][0], m[0][1], m[0][2], m[0][3] = eye[0], eye[1], eye[2], near
    m[1][0], m[1][1], m[1][2], m[1][3] = fwd[0], fwd[1], fwd[2], far
    m[2][0], m[2][1], m[2][2], m[2][3] = right[0] * fov_tan_h, right[1] * fov_tan_h, right[2] * fov_tan_h, 0.0
    m[3][0], m[3][1], m[3][2], m[3][3] = down[0] * fov_tan_v, down[1] * fov_tan_v, down[2] * fov_tan_v, 0.0
    return m


def make_corners(w: int = 1920, h: int = 1080) -> Corners4:
    return Corners4(0, 0, w, h)


def update(
    lib: ctypes.CDLL,
    state: PtCameraContinuity,
    cam: Mat4,
    prev: Mat4 | None,
    corners: Corners4,
    prev_corners: Corners4 | None,
    *,
    bsp_gen: int = 1,
    scene_reset: int = 0,
    photo_changed: int = 0,
    res_changed: int = 0,
    has_prev: int = 1,
) -> None:
    lib.pt_camera_continuity_update(
        ctypes.byref(state),
        ctypes.byref(cam),
        ctypes.byref(prev) if prev is not None else None,
        ctypes.byref(corners),
        ctypes.byref(prev_corners) if prev_corners is not None else None,
        bsp_gen,
        scene_reset,
        photo_changed,
        res_changed,
        has_prev,
    )


def test_1_first_frame_is_cut() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))

    c0 = make_camera((10.0, 20.0, 3.0))
    vp = make_corners()
    update(lib, st, c0, None, vp, None, has_prev=0)

    assert st.is_cut == 1
    assert st.cut_reason == PT_CAM_CUT_FIRST
    assert st.is_still == 0
    assert st.is_smooth_high_speed == 0
    assert math.isclose(st.eye[0], 10.0, abs_tol=1e-5)


def test_2_stationary_frame_is_still() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))

    c0 = make_camera((10.0, 20.0, 3.0), yaw_deg=30.0)
    vp = make_corners()
    update(lib, st, c0, None, vp, None, has_prev=0)
    update(lib, st, c0, c0, vp, vp, has_prev=1)

    assert st.is_cut == 0
    assert st.cut_reason == PT_CAM_CUT_NONE
    assert st.is_still == 1
    assert st.is_smooth_high_speed == 0
    assert st.speed == 0.0
    assert st.pan_factor == 0.0


def test_3_normal_walking_continuous() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))

    vp = make_corners()
    prev = make_camera((0.0, 0.0, 1.5))
    update(lib, st, prev, None, vp, None, has_prev=0)

    for step in range(1, 10):
        cur = make_camera((step * 0.15, 0.0, 1.5), yaw_deg=step * 0.5)
        update(lib, st, cur, prev, vp, vp, has_prev=1)
        assert st.is_cut == 0
        assert st.cut_reason == PT_CAM_CUT_NONE
        assert st.is_still == 0
        assert st.is_smooth_high_speed == 0
        assert math.isclose(st.speed, 0.15, abs_tol=1e-4)
        prev = cur


def test_4_smooth_pelican_high_speed_flight() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))

    vp = make_corners()
    # Start from gentle ramp-up into 2.8 -> 3.4 wu/frame Pelican fly-in turning gently.
    speeds = [0.35, 0.80, 1.25, 1.75, 2.30, 2.80, 2.95, 3.10, 3.25, 3.40, 3.30, 3.00]
    x, y, z = 0.0, 0.0, 12.0
    heading_deg = 0.0
    prev = make_camera((x, y, z), yaw_deg=heading_deg)
    update(lib, st, prev, None, vp, None, has_prev=0)

    for i, spd in enumerate(speeds):
        heading_deg += 1.5
        rad = math.radians(heading_deg)
        x += spd * math.cos(rad)
        y += spd * math.sin(rad)
        z -= 0.05
        cur = make_camera((x, y, z), yaw_deg=heading_deg)
        update(lib, st, cur, prev, vp, vp, has_prev=1)
        assert st.is_cut == 0, f"step {i} (spd={spd}) falsely cut with reason={st.cut_reason:#x}"
        assert st.cut_reason == PT_CAM_CUT_NONE
        assert st.is_still == 0
        if spd > 0.50:
            assert st.is_smooth_high_speed == 1, f"step {i} (spd={spd}) should set is_smooth_high_speed"
        prev = cur

    # Also verify cutscene cut directly into 2.8 wu/frame cruise locks in immediately on frame 3.
    lib.pt_camera_continuity_init(ctypes.byref(st))
    f0 = make_camera((0.0, 0.0, 20.0))
    f1 = make_camera((2.8, 0.0, 20.0))
    f2 = make_camera((5.6, 0.1, 20.0), yaw_deg=1.0)
    f3 = make_camera((8.5, 0.3, 20.0), yaw_deg=2.0)
    update(lib, st, f0, None, vp, None, has_prev=0)
    assert st.cut_reason == PT_CAM_CUT_FIRST
    update(lib, st, f1, f0, vp, vp, has_prev=1)
    assert st.is_cut == 1 and (st.cut_reason & PT_CAM_CUT_JUMP) != 0
    update(lib, st, f2, f1, vp, vp, has_prev=1)
    assert st.is_cut == 0 and st.is_smooth_high_speed == 1
    update(lib, st, f3, f2, vp, vp, has_prev=1)
    assert st.is_cut == 0 and st.is_smooth_high_speed == 1


def test_5_instant_teleport_and_velocity_reversal() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))
    vp = make_corners()

    # 5a. 4.0 wu teleport from rest -> PT_CAM_CUT_JUMP
    c0 = make_camera((0.0, 0.0, 0.0))
    update(lib, st, c0, None, vp, None, has_prev=0)
    update(lib, st, c0, c0, vp, vp, has_prev=1)
    assert st.is_still == 1

    c_tp = make_camera((4.0, 0.0, 0.0))
    update(lib, st, c_tp, c0, vp, vp, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_JUMP) != 0
    assert st.is_smooth_high_speed == 0

    # 5b. 90-degree instant velocity reversal during high-speed flight -> PT_CAM_CUT_JUMP
    lib.pt_camera_continuity_init(ctypes.byref(st))
    f0 = make_camera((0.0, 0.0, 0.0))
    f1 = make_camera((2.8, 0.0, 0.0))
    f2 = make_camera((5.6, 0.0, 0.0))
    f3 = make_camera((5.6, 2.8, 0.0))  # 90 deg reversal at 2.8 wu/frame
    update(lib, st, f0, None, vp, None, has_prev=0)
    update(lib, st, f1, f0, vp, vp, has_prev=1)
    update(lib, st, f2, f1, vp, vp, has_prev=1)
    assert st.is_cut == 0 and st.is_smooth_high_speed == 1

    update(lib, st, f3, f2, vp, vp, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_JUMP) != 0
    assert st.is_smooth_high_speed == 0

    # 5c. > 5.0 wu/frame jump even along same direction -> PT_CAM_CUT_JUMP
    lib.pt_camera_continuity_init(ctypes.byref(st))
    g0 = make_camera((0.0, 0.0, 0.0))
    g1 = make_camera((4.5, 0.0, 0.0))
    g2 = make_camera((9.0, 0.0, 0.0))
    g3 = make_camera((15.0, 0.0, 0.0))  # 6.0 wu > 5.0 wu cap
    update(lib, st, g0, None, vp, None, has_prev=0)
    update(lib, st, g1, g0, vp, vp, has_prev=1)
    update(lib, st, g2, g1, vp, vp, has_prev=1)
    assert st.is_cut == 0 and st.is_smooth_high_speed == 1
    update(lib, st, g3, g2, vp, vp, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_JUMP) != 0


def test_6_rotation_snap_vs_smooth_turn() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))
    vp = make_corners()

    c0 = make_camera((0.0, 0.0, 0.0), yaw_deg=0.0)
    update(lib, st, c0, None, vp, None, has_prev=0)

    # Smooth 10 deg mouse flick -> NOT a cut
    c_turn = make_camera((0.0, 0.0, 0.0), yaw_deg=10.0)
    update(lib, st, c_turn, c0, vp, vp, has_prev=1)
    assert st.is_cut == 0

    # Instant 180 deg snap -> PT_CAM_CUT_ROTATION
    c_flip = make_camera((0.0, 0.0, 0.0), yaw_deg=190.0)
    update(lib, st, c_flip, c_turn, vp, vp, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_ROTATION) != 0

    # Instant 90 deg snap -> PT_CAM_CUT_ROTATION
    c_90 = make_camera((0.0, 0.0, 0.0), yaw_deg=280.0)
    update(lib, st, c_90, c_flip, vp, vp, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_ROTATION) != 0


def test_7_bsp_projection_and_mode_cuts() -> None:
    lib = _load_lib()
    st = PtCameraContinuity()
    lib.pt_camera_continuity_init(ctypes.byref(st))
    vp = make_corners(1920, 1080)
    c0 = make_camera((1.0, 2.0, 3.0))

    update(lib, st, c0, None, vp, None, bsp_gen=10, has_prev=0)
    update(lib, st, c0, c0, vp, vp, bsp_gen=10, has_prev=1)
    assert st.is_cut == 0 and st.is_still == 1

    # 7a. BSP generation switch
    update(lib, st, c0, c0, vp, vp, bsp_gen=11, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_BSP) != 0
    assert st.is_still == 0

    # Settle back to still on bsp_gen=11
    update(lib, st, c0, c0, vp, vp, bsp_gen=11, has_prev=1)
    assert st.is_cut == 0 and st.is_still == 1

    # 7b. Mid-frame BSP switch notification helper
    lib.pt_camera_continuity_note_bsp_switch(ctypes.byref(st), 12)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_BSP) != 0
    assert st.is_still == 0

    # Next frame on bsp_gen=12 should NOT double-fire BSP cut
    update(lib, st, c0, c0, vp, vp, bsp_gen=12, has_prev=1)
    assert st.is_cut == 0 and st.is_still == 1

    # 7c. Projection change: scope zoom FOV snap
    c_zoom = make_camera((1.0, 2.0, 3.0), fov_tan_h=0.30, fov_tan_v=0.16875)
    update(lib, st, c_zoom, c0, vp, vp, bsp_gen=12, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_PROJECTION) != 0

    # 7d. Projection change: viewport corners / resolution change
    vp_4k = make_corners(3840, 2160)
    update(lib, st, c_zoom, c_zoom, vp_4k, vp, bsp_gen=12, res_changed=1, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_PROJECTION) != 0

    # 7e. Photo Mode toggle
    update(lib, st, c_zoom, c_zoom, vp_4k, vp_4k, bsp_gen=12, photo_changed=1, has_prev=1)
    assert st.is_cut == 1
    assert (st.cut_reason & PT_CAM_CUT_MODE) != 0


def main() -> int:
    tests = [
        test_1_first_frame_is_cut,
        test_2_stationary_frame_is_still,
        test_3_normal_walking_continuous,
        test_4_smooth_pelican_high_speed_flight,
        test_5_instant_teleport_and_velocity_reversal,
        test_6_rotation_snap_vs_smooth_turn,
        test_7_bsp_projection_and_mode_cuts,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())

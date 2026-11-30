"""The ray-traced light pass's camera is the raster's (port/linux/vulkan/xgpu_vulkan_lt.c's xgpu_vulkan_lt_drawn and
xgpu_vulkan_lt_drawn_camera, lt/camera.glsl): world points projected by the raster (the game's projection, the screen
conversion with its half pixel and the jitter, the viewport in the target's pixels) and found by the light pass's
camera land on the same pixel to within float precision, in a whole 4K window, jittered, a split screen's lower
window, a rounded render scale and a split screen's off-centre frustum (render.c's
render_light_pass_view). Each with a negative control: the camera as render.c gives it (the conversion's
half pixel and the jitter left out) misses by over two pixels at 4K."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["whole", "jittered", "offset", "rounded", "split"]
BACKEND = "port/linux/vulkan/xgpu_vulkan_lt.c"
CONTROLS = [
    # the camera as render.c gives it: the draws' conversion not taken
    ("\t\tcamera[1][k] = middle[k];\n\t\tcamera[2][k] /= drawn[0];\n\t\tcamera[3][k] /= drawn[1];",
     "\t\t(void)middle;", "whole"),
    # the jitter left out (the draws' viewport offset taken as the conversion's c[-37])
    ("double offset = sign * ((double)conversion[1][axis] + shift - (double)viewport_offset[axis]) / scale;",
     "double offset = sign * (shift + 0.0 * (double)viewport_offset[axis]) / scale;", "jittered"),
    # render.c's middle ray by render_camera_screen_to_view's signs (the projection's offsets the other way)
    ("(frustum->projection_matrix[2][1] - screen_point->n[1])", "(-frustum->projection_matrix[2][1] - screen_point->n[1])",
     "split"),
    # the conversion's half pixel left out (the game's units' half pixel: 2.25 of 4K's)
    ("double shift = axis ? 0.5 : 0.5 + (double)screen_offset;",
     "double shift = axis ? 0.0 : 0.0 * (double)screen_offset;", "rounded"),
]


def generated(fault=None):
    backend = function(read(BACKEND), "xgpu_vulkan_lt_drawn") + "\n" + \
        function(read(BACKEND), "xgpu_vulkan_lt_drawn_camera") + "\n" + \
        function(read("source/render/render.c"), "render_light_pass_view") + "\n"
    if fault:
        backend = mutated(backend, *fault)
    cameras = read("source/render/render_cameras.c")
    game = function(cameras, "render_camera_build_frustum_bounds") + "\n" + \
        function(read("port/linux/src/d3d8_device.c"), "scaled_pixel") + "\n"
    return (("under_test.inc", game + backend),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("lt_camera", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("before,after,case", CONTROLS)
def test_negative_control(before, after, case):
    status, output = run(build("lt_camera", generated((before, after))), case)
    assert status == CHECK_FAILED, output

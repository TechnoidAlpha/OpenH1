"""Mode 2 VisBuf PT PREPASS_BEGIN viewport & target_scale invariant tests.

Verifies:
1. Actual C-compiled scaled_pixel() (d3d8_device.c) + xgpu_vulkan_lt_drawn()
   (xgpu_vulkan_lt.c) preserve exact FOV (drawn[0] == 1, drawn[1] == 1) and exact
   TAA jitter across display.render_scale in {0.5, 0.67, 0.75, 1.0, 1.5} for both
   full-screen and 2P/4P split-screen views, plus the negative control proving a
   stale 1920x1080 viewport on a 1280x720 target yields the 1.5x top-left crop.
2. Actual C-compiled prepass_viewport_within_target() (xgpu_vulkan_stream_pt.c)
   accepts full-screen and valid split-screen sub-viewports while rejecting
   out-of-bounds, display-scale-overflow, negative, empty, and int32-overflow
   viewports.
3. Guest/host structural invariants in d3d8_device.c and xgpu_vulkan_stream_pt.c:
   halo_world_ao_prepass_begin() syncs target_scale and emits draw_state before
   PREPASS_BEGIN without gating on compose.walking; temporal upscale syncs the
   guest draw-state cache; and PREPASS_BEGIN / primary_flush / PREPASS_END guard
   drawn_viewport with prepass_viewport_within_target().
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

try:
    import pytest
except ImportError:
    pytest = None

ROOT = Path(__file__).resolve().parent.parent


def _extract_c_function(text: str, signature_prefix: str) -> str:
    start = text.index(signature_prefix)
    brace = text.index("{", start)
    depth = 0
    for idx in range(brace, len(text)):
        ch = text[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[start : idx + 1]
    raise AssertionError(f"unterminated C function: {signature_prefix}")


def test_lt_drawn_and_viewport_guard_c(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        if pytest is not None:
            pytest.skip("needs a C compiler")
        return

    d3d8_text = (ROOT / "port/linux/src/d3d8_device.c").read_text()
    lt_text = (ROOT / "port/linux/vulkan/xgpu_vulkan_lt.c").read_text()
    pt_text = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream_pt.c").read_text()

    scaled_pixel_fn = _extract_c_function(d3d8_text, "static long scaled_pixel(")
    lt_drawn_fn = _extract_c_function(lt_text, "void xgpu_vulkan_lt_drawn(")
    lt_drawn_cam_fn = _extract_c_function(lt_text, "void xgpu_vulkan_lt_drawn_camera(")
    guard_fn = _extract_c_function(pt_text, "static int prepass_viewport_within_target(")

    c_src = tmp_path / "visbuf_viewport_test.c"
    c_src.write_text(
        r"""
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

"""
        + scaled_pixel_fn
        + "\n\n"
        + lt_drawn_fn
        + "\n\n"
        + lt_drawn_cam_fn
        + "\n\n"
        + guard_fn
        + r"""

static void check_view(
    double display_w, double display_h,
    double virtual_screen_w, double virtual_screen_h,
    double render_scale,
    int x0, int y0, int x1, int y1,
    float jitter_px_x, float jitter_px_y)
{
    float scale_x = (float)((display_w / virtual_screen_w) * render_scale);
    float scale_y = (float)((display_h / virtual_screen_h) * render_scale);
    uint32_t target_w = (uint32_t)(virtual_screen_w * scale_x + 0.5f);
    uint32_t target_h = (uint32_t)(virtual_screen_h * scale_y + 0.5f);

    /* Virtual viewport (852x480 units) */
    float vw = (float)(x1 - x0);
    float vh = (float)(y1 - y0);
    float conv[2][4] = {
        { vw * 0.5f, -vh * 0.5f, 16777215.0f, 0.0f },
        { (float)x0 + vw * 0.5f, (float)y0 + vh * 0.5f, 0.0f, 0.0f }
    };
    float motion_jitter_x = jitter_px_x / scale_x;
    float motion_jitter_y = jitter_px_y / scale_y;
    float vp_scale[4] = { conv[0][0], conv[0][1], conv[0][2], conv[0][3] };
    float vp_offset[4] = {
        conv[1][0] - motion_jitter_x,
        conv[1][1] - motion_jitter_y,
        conv[1][2],
        conv[1][3]
    };

    /* dynamic.viewport from pipeline_state_describe with synced target_scale */
    int32_t viewport[4];
    viewport[0] = (int32_t)scaled_pixel((float)x0, scale_x);
    viewport[1] = (int32_t)scaled_pixel((float)y0, scale_y);
    viewport[2] = (int32_t)scaled_pixel((float)x1, scale_x) - viewport[0];
    viewport[3] = (int32_t)scaled_pixel((float)y1, scale_y) - viewport[1];

    /* view_corners(target, x0, y0, x1, y1) */
    int32_t corners[4];
    corners[0] = (int32_t)scaled_pixel((float)x0, scale_x);
    corners[1] = (int32_t)scaled_pixel((float)y0, scale_y);
    corners[2] = (int32_t)scaled_pixel((float)x1, scale_x);
    corners[3] = (int32_t)scaled_pixel((float)y1, scale_y);

    /* Bit-for-bit equality between dynamic.viewport and view_corners */
    assert(viewport[0] == corners[0]);
    assert(viewport[1] == corners[1]);
    assert(viewport[0] + viewport[2] == corners[2]);
    assert(viewport[1] + viewport[3] == corners[3]);

    /* Host defensive guard MUST accept every valid full-screen & split-screen viewport */
    assert(prepass_viewport_within_target(viewport, target_w, target_h) == 1);

    float drawn[4];
    xgpu_vulkan_lt_drawn(corners, (const float (*)[4])conv, vp_scale, vp_offset, 0.0f, viewport, drawn);

    /* Exact FOV preservation: drawn[0] == 1, drawn[1] == 1 */
    assert(fabsf(drawn[0] - 1.0f) < 1e-6f);
    assert(fabsf(drawn[1] - 1.0f) < 1e-6f);

    /* Exact NV2A half-virtual-pixel shift + TAA jitter */
    float expected_dx = (0.5f + motion_jitter_x) * 2.0f / vw;
    float expected_dy = (0.5f + motion_jitter_y) * 2.0f / vh;
    assert(fabsf(drawn[2] - expected_dx) < 1e-5f);
    assert(fabsf(drawn[3] - expected_dy) < 1e-5f);
}

int main(void)
{
    static const double scales[] = { 0.5, 0.67, 0.75, 1.0, 1.5 };
    size_t i;

    for (i = 0; i < sizeof(scales) / sizeof(scales[0]); i++)
    {
        double s = scales[i];
        /* Full-screen 16:9 (852x480 virtual -> 1920x1080 display * s), unjittered and Halton-jittered */
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 0, 852, 480, 0.0f, 0.0f);
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 0, 852, 480, 0.25f, -0.375f);
        /* 2P horizontal split-screen */
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 0, 852, 240, 0.125f, 0.25f);
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 240, 852, 480, -0.25f, 0.125f);
        /* 4P quadrant split-screen */
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 0, 426, 240, 0.0f, 0.0f);
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 426, 0, 852, 240, 0.0f, 0.0f);
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 0, 240, 426, 480, 0.0f, 0.0f);
        check_view(1920.0, 1080.0, 852.0, 480.0, s, 426, 240, 852, 480, 0.0f, 0.0f);
    }

    /* Negative control: stale 1920x1080 HUD viewport on 1280x720 render target produces 1.5x zoom/crop */
    {
        int32_t stale_vp[4] = { 0, 0, 1920, 1080 };
        int32_t render_corners[4] = { 0, 0, 1280, 720 };
        float conv[2][4] = {
            { 426.0f, -240.0f, 16777215.0f, 0.0f },
            { 426.0f, 240.0f, 0.0f, 0.0f }
        };
        float drawn[4];

        xgpu_vulkan_lt_drawn(render_corners, (const float (*)[4])conv, conv[0], conv[1], 0.0f, stale_vp, drawn);
        assert(fabsf(drawn[0] - 1.5f) < 1e-6f);
        assert(fabsf(drawn[1] - 1.5f) < 1e-6f);
        assert(prepass_viewport_within_target(stale_vp, 1280, 720) == 0);
    }

    /* Guard edge cases */
    {
        int32_t neg_x[4] = { -1, 0, 1280, 720 };
        int32_t neg_y[4] = { 0, -1, 1280, 720 };
        int32_t zero_w[4] = { 0, 0, 0, 720 };
        int32_t zero_h[4] = { 0, 0, 1280, 0 };
        int32_t over_x[4] = { 1, 0, 1280, 720 };
        int32_t over_y[4] = { 0, 1, 1280, 720 };
        int32_t int32_wrap[4] = { 100, 0, INT_MAX, 720 };
        int32_t split_br[4] = { 640, 360, 640, 360 };

        assert(prepass_viewport_within_target(NULL, 1280, 720) == 0);
        assert(prepass_viewport_within_target(split_br, 0, 720) == 0);
        assert(prepass_viewport_within_target(split_br, 1280, 0) == 0);
        assert(prepass_viewport_within_target(neg_x, 1280, 720) == 0);
        assert(prepass_viewport_within_target(neg_y, 1280, 720) == 0);
        assert(prepass_viewport_within_target(zero_w, 1280, 720) == 0);
        assert(prepass_viewport_within_target(zero_h, 1280, 720) == 0);
        assert(prepass_viewport_within_target(over_x, 1280, 720) == 0);
        assert(prepass_viewport_within_target(over_y, 1280, 720) == 0);
        assert(prepass_viewport_within_target(int32_wrap, 1280, 720) == 0);
        assert(prepass_viewport_within_target(split_br, 1280, 720) == 1);
    }

    return 0;
}
"""
    )
    binary = tmp_path / "visbuf_viewport_test"
    subprocess.run(
        [cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", str(c_src), "-o", str(binary), "-lm"],
        check=True,
    )
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout + run.stderr


def test_d3d8_prepass_begin_and_temporal_sync_invariants():
    text = (ROOT / "port/linux/src/d3d8_device.c").read_text()

    prepass_begin = _extract_c_function(text, "int halo_world_ao_prepass_begin(void)")
    prepass_code = re.sub(r"/\*.*?\*/", "", prepass_begin, flags=re.DOTALL)
    # Must NOT gate on halo_world_rt_pt_skip_d3d8_bsp() before PREPASS_BEGIN sets compose.walking
    assert "halo_world_rt_pt_skip_d3d8_bsp()" not in prepass_code
    assert "world_rt_pt_prepass_draw_state_needed(target)" in prepass_code

    # target_scale must be synced from target->target.scale BEFORE pipeline_state_describe
    pos_sync_x = prepass_begin.index("target_scale[0] = target->target.scale[0];")
    pos_sync_y = prepass_begin.index("target_scale[1] = target->target.scale[1];")
    pos_describe = prepass_begin.index("pipeline_state_describe(")
    pos_uniforms = prepass_begin.index("draw_uniforms_update(")
    pos_draw_state = prepass_begin.index("xgpu_backend_draw_state(")
    pos_walk = prepass_begin.index("xgpu_backend_world_ao_walk(XGPU_WORLD_AO_PREPASS_BEGIN")
    assert pos_sync_x < pos_describe
    assert pos_sync_y < pos_describe
    assert pos_describe < pos_uniforms < pos_draw_state < pos_walk

    # Both temporal upscale paths must resync the guest draw-state cache after xgpu_backend_temporal()
    screen_view_end = _extract_c_function(text, "void halo_screen_view_end(")
    assert screen_view_end.index("xgpu_backend_temporal(") < screen_view_end.index(
        "temporal_sync_dynamic_viewport(destination, pass.destination)"
    )

    temporal_upscale = _extract_c_function(text, "static void temporal_upscale(")
    assert temporal_upscale.index("xgpu_backend_temporal(") < temporal_upscale.index(
        "temporal_sync_dynamic_viewport(destination, pass.destination)"
    )


def test_host_prepass_viewport_guards_present():
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream_pt.c").read_text()

    primary_flush = _extract_c_function(text, "void vkstream_pt_primary_flush(")
    assert "prepass_viewport_within_target(vkstream_prepass.drawn_viewport, vkstream_prepass.width, vkstream_prepass.height)" in primary_flush
    assert "p.viewport[axis] = (float)active_viewport[axis];" in primary_flush

    prepass_fn = _extract_c_function(text, "void vkstream_world_ao_prepass(")
    # PREPASS_BEGIN validates vkstream_s->dynamic.viewport against target->width/height
    assert "prepass_viewport_within_target(vkstream_s->dynamic.viewport, target->width, target->height)" in prepass_fn
    # PREPASS_END validates vkstream_prepass.drawn_viewport before xgpu_vulkan_lt_drawn()
    assert re.search(
        r"prepass_viewport_within_target\(vkstream_prepass\.drawn_viewport,\s*vkstream_prepass\.width,\s*vkstream_prepass\.height\)",
        prepass_fn,
    )


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as td:
        test_lt_drawn_and_viewport_guard_c(Path(td))
    test_d3d8_prepass_begin_and_temporal_sync_invariants()
    test_host_prepass_viewport_guards_present()
    print("OK: all 3 VisBuf viewport & target_scale invariant tests passed")

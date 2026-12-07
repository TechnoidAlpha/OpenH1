"""A kept checkpoint's picture as the host's thread samples it (host_screenshot.c's READ_THUMBNAIL) is the
picture the game made of the whole frame read back (checkpoint_history.c's checkpoint_shot_sample): a 4K
frame of BGRA8 and one of display.hdr's half floats, tone mapped, sampled both ways."""
from pathlib import Path
import re
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]


def function(text, head):
    """a C function's text, from its head to its closing brace"""
    start = text.index(head)
    end = text.index("{", start)
    depth = 1
    while depth:
        end += 1
        depth += {"{": 1, "}": -1}.get(text[end], 0)
    return text[start:end + 1] + "\n"


def test_host_thumbnail_is_the_games_picture(tmp_path):
    compiler = shutil.which("clang") or shutil.which("cc")
    if not compiler:
        pytest.skip("a C compiler is required")
    host = (ROOT / "port/android/host/host_screenshot.c").read_text()
    game = (ROOT / "port/linux/game/checkpoint_history.c").read_text()
    header = (ROOT / "port/linux/game/checkpoint_history.h").read_text()
    sizes = "".join("#define %s %s\n" % (name, re.search(r"#define %s (\d+)" % name, header).group(1))
                    for name in ("CHECKPOINT_SHOT_WIDTH", "CHECKPOINT_SHOT_HEIGHT"))
    samples = re.search(r"#define CHECKPOINT_SHOT_SAMPLES (\d+)", game).group(1)
    source = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define XGPU_HDR_REFERENCE
#include "xgpu_hdr.h"
enum { HOST_RENDER_LATER_BGRA8, HOST_RENDER_LATER_HALVES, HOST_RENDER_LATER_DEEP };
''' + sizes + f"#define CHECKPOINT_SHOT_SAMPLES {samples}\n" + \
        function(host, "static float half_value(uint16_t half)") + \
        function(host, "static void thumbnail_point(") + \
        function(host, "static void thumbnail_sample(") + \
        function(game, "static void checkpoint_shot_sample(") + r'''
#define W 3840
#define H 2160
#define SIZE (CHECKPOINT_SHOT_WIDTH * CHECKPOINT_SHOT_HEIGHT * 3)
static unsigned char bgra[W * H * 4];
static uint16_t halves[W * H * 4];
static unsigned char game_rgb[SIZE], host_rgb[SIZE];
static uint32_t state = 12345;
static uint32_t next(void) { state = state * 1664525u + 1013904223u; return state >> 8; }
int main(void)
{
    size_t pixel;
    int differ;

    for (pixel = 0; pixel < (size_t)W * H * 4; pixel++)
        bgra[pixel] = (unsigned char)next();
    checkpoint_shot_sample(bgra, W, H, game_rgb);
    thumbnail_sample(bgra, HOST_RENDER_LATER_BGRA8, W, H, host_rgb, CHECKPOINT_SHOT_WIDTH, CHECKPOINT_SHOT_HEIGHT,
        CHECKPOINT_SHOT_SAMPLES);
    differ = memcmp(game_rgb, host_rgb, SIZE) != 0;
    printf("BGRA8: %s\n", differ ? "differs" : "the same");
    if (differ)
        return 1;
    /* (display.hdr's: values to 4, half past white, tone mapped whole as read_target's tone_map) */
    for (pixel = 0; pixel < (size_t)W * H * 4; pixel++)
        halves[pixel] = (uint16_t)(next() % 0x4400u);
    for (pixel = 0; pixel < (size_t)W * H; pixel++)
    {
        float rgba[4] = { half_value(halves[pixel * 4]), half_value(halves[pixel * 4 + 1]),
            half_value(halves[pixel * 4 + 2]), half_value(halves[pixel * 4 + 3]) };

        xgpu_hdr_sdr_pixel(rgba, bgra + pixel * 4);
    }
    checkpoint_shot_sample(bgra, W, H, game_rgb);
    thumbnail_sample(halves, HOST_RENDER_LATER_HALVES, W, H, host_rgb, CHECKPOINT_SHOT_WIDTH, CHECKPOINT_SHOT_HEIGHT,
        CHECKPOINT_SHOT_SAMPLES);
    differ = memcmp(game_rgb, host_rgb, SIZE) != 0;
    printf("halves: %s\n", differ ? "differ" : "the same");
    return differ;
}
'''
    path = tmp_path / "thumbnail.c"
    path.write_text(source)
    executable = tmp_path / "thumbnail"
    subprocess.run([compiler, "-O2", "-I", str(ROOT / "port/linux/src"), str(path), "-lm", "-o", str(executable)],
                   check=True)
    result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=120)
    assert result.returncode == 0 and result.stdout == "BGRA8: the same\nhalves: the same\n", result.stdout + result.stderr

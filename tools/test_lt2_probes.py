"""lt2's probe grid (lane G): its filling's order on the CPU (port/linux/vulkan/xgpu_vulkan_lt2_movers_grid.c), run
alone with a small driver, and its layout's numbers as lt/lt2_probes.glsl has them.

    python -m pytest -q tools/test_lt2_probes.py
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import pytest

ROOT = Path(__file__).resolve().parents[1]
VULKAN = ROOT / "port/linux/vulkan"
GRID = VULKAN / "xgpu_vulkan_lt2_movers_grid.c"
HEADER = VULKAN / "xgpu_vulkan_lt2_movers_grid.h"
GLSL = VULKAN / "lt/lt2_probes.glsl"

DRIVER = r"""
#include "xgpu_vulkan_lt2_movers_grid.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct lt2_probes_grid grid;
static uint32_t list[LT2_PROBES_FILL_MOST];
static unsigned char seen[LT2_PROBES_CASCADES][LT2_PROBES_PER_CASCADE];

/* every probe of both boxes scheduled once, over frames; how many frames */
static int drain(int *total, int check_once)
{
	int frames = 0;

	*total = 0;
	for (;;)
	{
		uint32_t count = lt2_probes_grid_schedule(&grid, list, LT2_PROBES_FILL_MOST, LT2_PROBES_FILL_FIRST_MOST), k;

		frames++;
		if (frames > 100000)
			return -1;
		if (!count)
		{
			/* (a walk capped a frame may find nothing yet: done once both cursors are at the end) */
			if (grid.cursor[0] >= LT2_PROBES_PER_CASCADE && grid.cursor[1] >= LT2_PROBES_PER_CASCADE)
				return frames;
			continue;
		}
		for (k = 0; k < count; k++)
		{
			uint32_t c = list[k] >> LT2_PROBES_ENTRY_CASCADE_SHIFT, slot = list[k] & 0xfffff;

			if (check_once && seen[c][slot]++)
			{
				printf("twice %u %u\n", c, slot);
				exit(1);
			}
		}
		*total += (int)count;
	}
}

int main(void)
{
	float camera[3] = { -37.3f, 12.6f, -3.2f };
	int32_t cell[3], back[3];
	uint32_t slot, first[LT2_PROBES_FILL_MOST], count;
	int total, frames, c;

	lt2_probes_grid_reset(&grid);
	lt2_probes_grid_place(&grid, camera);
	/* the torus: every cell of the box a slot of its own, and back */
	for (c = 0; c < LT2_PROBES_CASCADES; c++)
	{
		static unsigned char used[LT2_PROBES_PER_CASCADE];

		memset(used, 0, sizeof(used));
		for (cell[2] = grid.origin[c][2]; cell[2] < grid.origin[c][2] + LT2_PROBES_SIDE_Z; cell[2]++)
			for (cell[1] = grid.origin[c][1]; cell[1] < grid.origin[c][1] + LT2_PROBES_SIDE_Y; cell[1]++)
				for (cell[0] = grid.origin[c][0]; cell[0] < grid.origin[c][0] + LT2_PROBES_SIDE_X; cell[0]++)
				{
					slot = lt2_probes_slot(cell);
					if (slot >= LT2_PROBES_PER_CASCADE || used[slot]++)
						return printf("slot %u\n", slot), 1;
					lt2_probes_grid_cell(&grid, c, slot, back);
					if (memcmp(cell, back, sizeof(cell)))
						return printf("cell back\n"), 1;
				}
	}
	/* the first scheduled is the camera's own cell's, the first box's */
	count = lt2_probes_grid_schedule(&grid, first, LT2_PROBES_FILL_MOST, LT2_PROBES_FILL_FIRST_MOST);
	lt2_probes_grid_cell(&grid, 0, first[0] & 0xfffff, cell);
	printf("first %u %d %d %d %d %d %d\n", count, cell[0], cell[1], cell[2], (int)(camera[0] / 0.5f - (camera[0] < 0)),
		(int)(camera[1] / 0.5f), (int)(camera[2] / 0.5f - (camera[2] < 0)));
	lt2_probes_grid_unschedule(&grid, first, count);
	frames = drain(&total, 1);
	printf("whole %d %d\n", total, frames);
	/* again: nothing */
	frames = drain(&total, 0);
	printf("again %d\n", total);
	/* a cell along x: one slab of the first box (and none or one of the second's) */
	camera[0] += 0.5f;
	lt2_probes_grid_place(&grid, camera);
	frames = drain(&total, 0);
	printf("moved %d\n", total);
	/* a change: the cells in its box and margin, in each box */
	{
		float box[2][3] = { { camera[0] - 0.2f, camera[1] - 0.2f, camera[2] - 0.2f },
			{ camera[0] + 0.2f, camera[1] + 0.2f, camera[2] + 0.2f } };

		lt2_probes_grid_changed(&grid, box, 0.0f);
		frames = drain(&total, 0);
		printf("changed %d\n", total);
	}
	lt2_probes_grid_invalidate(&grid);
	memset(seen, 0, sizeof(seen));
	frames = drain(&total, 1);
	printf("invalidated %d %u\n", total, grid.generation);
	return 0;
}
"""


def compiler() -> str | None:
    for name in (os.environ.get("CC"), "cc", "clang", "gcc"):
        if name and shutil.which(name):
            return name
    return None


@pytest.fixture(scope="module")
def run() -> dict[str, list[int]]:
    cc = compiler()
    if not cc:
        pytest.skip("no C compiler")
    with tempfile.TemporaryDirectory() as folder:
        driver = Path(folder) / "driver.c"
        driver.write_text(DRIVER)
        program = Path(folder) / "driver"
        subprocess.run([cc, "-std=c99", "-O1", "-Wall", "-Werror", "-I", str(VULKAN), str(driver), str(GRID), "-o",
                        str(program)], check=True)
        output = subprocess.run([str(program)], check=True, capture_output=True, text=True).stdout
    lines = {}
    for line in output.splitlines():
        words = line.split()
        lines[words[0]] = [int(word) for word in words[1:]]
    return lines


PER = 64 * 64 * 32


def test_first_is_the_cameras_cell(run):
    count, x, y, z, cx, cy, cz = run["first"]
    assert count == 2048
    assert (x, y, z) == (cx, cy, cz)


def test_whole_once(run):
    total, frames = run["whole"]
    assert total == 2 * PER
    # (2048 a frame, give or take the capped walks)
    assert frames <= 2 * PER // 2048 + 16


def test_nothing_again(run):
    assert run["again"] == [0]


def test_moved_one_slab(run):
    # one cell along x: the first box's new slab (64 x 32 probes); the second box (2 units a cell) moves only where
    # the step crosses its cell, here not
    assert run["moved"] == [64 * 32]


def test_changed(run):
    # the box (0.4 a side about the camera) touches 2 cells a side of the first box (spacing 0.5), widened by one on
    # its high side (the trilinear's), and 2 of the second's
    (total,) = run["changed"]
    assert 2 * 2 * 2 <= total <= 4 * 4 * 4 + 3 * 3 * 3


def test_invalidated(run):
    total, generation = run["invalidated"]
    assert total == 2 * PER
    assert generation == 2


def test_glsl_numbers_agree():
    header = HEADER.read_text()
    glsl = GLSL.read_text()

    def c(name: str) -> str:
        return re.search(rf"#define {name} (\S+)", header).group(1)

    side = re.search(r"#define LT2_PROBES_SIDE ivec3\((\d+), (\d+), (\d+)\)", glsl).groups()
    assert side == (c("LT2_PROBES_SIDE_X"), c("LT2_PROBES_SIDE_Y"), c("LT2_PROBES_SIDE_Z"))
    assert re.search(r"#define LT2_PROBES_CASCADES (\d+)", glsl).group(1) == c("LT2_PROBES_CASCADES")
    assert re.search(r"#define LT2_PROBES_PER_CASCADE (\d+)u", glsl).group(1) == str(PER)
    assert re.search(r"#define LT2_PROBES_TEXELS (\d+)", glsl).group(1) == c("LT2_PROBES_TEXELS")
    assert re.search(r"#define LT2_PROBES_HEADER_WORDS (\d+)u", glsl).group(1) == c("LT2_PROBES_HEADER_WORDS")
    assert re.search(r"#define LT2_PROBES_LIGHT_COUNT_WORD (\d+)u", glsl).group(1) == c("LT2_PROBES_LIGHT_COUNT_WORD")
    assert re.search(r"#define LT2_PROBES_FILL_MOST (\d+)u", glsl).group(1) == c("LT2_PROBES_FILL_MOST")
    assert re.search(r"#define LT2_PROBES_ENTRY_CASCADE_SHIFT (\d+)", glsl).group(1) == \
        c("LT2_PROBES_ENTRY_CASCADE_SHIFT")
    # (the shader's slot arithmetic is written for these sides)
    assert side == ("64", "64", "32")

"""Tests for debug.kernel_times' sums (port/linux/vulkan/xgpu_vulkan_kernel_times.c)
and tools/kernel_times.py, which reads their log lines.

The C file is compiled with a stand-in for the host's log and given made-up
timed frames (their timestamps in the order they were recorded, not the order
they ran, one clock wrapping); its log is then read by the tool. A made-up log
checks the tool's p50s, means, --from, --group and its runs side by side.
"""
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import kernel_times  # noqa: E402

SUMS = ROOT / "port/linux/vulkan/xgpu_vulkan_kernel_times.c"

LOG = """\
[0.1] vulkan: each kernel timed every 1 frames (debug.kernel_times)
[1.0] vulkan: kernel times: frames 0 to 29 (30 timed), timed 9.000 ms a frame, span 9.500 ms, between submissions 0.500 ms, measured none, 300 timestamps a frame
[1.0] vulkan: kernel time: 6.000 ms, 1.00 a frame, LIGHT TRANSPORT e1_di_shade.rgen
[1.0] vulkan: kernel time: 3.000 ms, 12.00 a frame, game MODELS
[2.0] some other line
[2.0] vulkan: kernel times: frames 30 to 59 (30 timed), timed 10.000 ms a frame, span 10.200 ms, between submissions 0.200 ms, measured 10.300 ms (97.1% timed), 310 timestamps a frame
[2.0] vulkan: kernel time: 4.000 ms, 2.00 a frame, LIGHT TRANSPORT e1_di_shade.rgen
[2.0] vulkan: kernel time: 2.000 ms, 10.00 a frame, game MODELS
[2.0] vulkan: kernel time: 1.000 ms, 3.00 a frame, LIGHT TRANSPORT draw fa M
[2.0] vulkan: kernel time: 3.000 ms, 1.00 a frame, AS scene
[3.0] vulkan: kernel times: frames 60 to 89 (30 timed), timed 8.000 ms a frame, span 8.100 ms, between submissions 0.100 ms, measured 8.200 ms (97.6% timed), 290 timestamps a frame
[3.0] vulkan: kernel time: 5.000 ms, 1.00 a frame, LIGHT TRANSPORT e1_di_shade.rgen
[3.0] vulkan: kernel time: 3.000 ms, 11.00 a frame, game MODELS
"""


@pytest.fixture
def log(tmp_path):
    path = tmp_path / "halo.log"
    path.write_text(LOG)
    return path


def test_read_log(log):
    summaries = kernel_times.read_log(log)
    assert [summary.first for summary in summaries] == [0, 30, 60]
    assert summaries[1].kernels["AS scene"] == (3.0, 1.0)
    assert summaries[1].totals["measured"] == pytest.approx(10.3)
    assert "measured" not in summaries[0].totals


def test_one_run(log):
    run = kernel_times.Run(log, kernel_times.read_log(log))
    assert run.p50["LIGHT TRANSPORT e1_di_shade.rgen"] == pytest.approx(5.0)
    assert run.mean["LIGHT TRANSPORT e1_di_shade.rgen"] == pytest.approx(5.0)
    # (missing from two summaries: 0 ms in them)
    assert run.p50["AS scene"] == pytest.approx(0.0)
    assert run.mean["AS scene"] == pytest.approx(1.0)
    assert run.pieces["game MODELS"] == pytest.approx(11.0)
    assert run.totals_p50["timed"] == pytest.approx(9.0)
    assert run.totals_mean["measured"] == pytest.approx(9.25)
    lines = kernel_times.single_table(run, 0)
    assert lines[2].split()[0:2] == ["LIGHT", "TRANSPORT"]


def test_from(log, capsys):
    assert kernel_times.main(["--from", "30", str(log)]) == 0
    out = capsys.readouterr().out
    assert "2 summaries, frames 30 to 89, 60 timed" in out
    assert kernel_times.main(["--from", "1000", str(log)]) == 1


def test_owner_of():
    assert kernel_times.owner_of("LIGHT TRANSPORT draw fa M") == "LIGHT TRANSPORT"
    assert kernel_times.owner_of("DLSS RR") == "DLSS RR"
    assert kernel_times.owner_of("AO pre-pass") == "AO"
    assert kernel_times.owner_of("AS scene") == "AS"
    assert kernel_times.owner_of("game MODELS") == "game"
    assert kernel_times.owner_of("lt2_vis.comp") == "lt2_vis.comp"
    assert kernel_times.owner_of("early commands") == "early commands"


def test_group(log):
    run = kernel_times.Run(log, kernel_times.grouped(kernel_times.read_log(log)))
    assert run.mean["LIGHT TRANSPORT"] == pytest.approx((6.0 + 5.0 + 5.0) / 3)
    assert run.p50["game"] == pytest.approx(3.0)


def test_side_by_side(log, tmp_path, capsys):
    other = tmp_path / "other.log"
    other.write_text(LOG.replace("kernel time: 5.000 ms, 1.00 a frame, LIGHT", "kernel time: 7.000 ms, 1.00 a frame, LIGHT"))
    assert kernel_times.main([str(log), str(other)]) == 0
    out = capsys.readouterr().out
    row = next(line for line in out.splitlines() if line.strip().startswith("LIGHT TRANSPORT e1_di_shade.rgen"))
    assert row.split()[-3:] == ["5.000", "6.000", "+1.000"]
    with pytest.raises(SystemExit):
        kernel_times.main([str(log)] * 5)


HOST_H = """\
#include <stdio.h>
#define HOST_LOG_INFO 4
#define HOST_LOG_WARN 5
void host_logf(int priority, const char *format, ...);
"""

DRIVER = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include "xgpu_vulkan_kernel_times.h"

void host_logf(int priority, const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	(void)priority;
}

int main(void)
{
	/* a 32-bit clock of 1 us ticks, wrapping in the frames */
	const uint64_t mask = 0xffffffffu;
	uint16_t gap = xgpu_vulkan_kernel_label("ignored, the gap is 0");
	uint16_t early = xgpu_vulkan_kernel_label("early commands");
	uint16_t a = xgpu_vulkan_kernel_label("LIGHT TRANSPORT e1_di_shade.rgen");
	uint16_t b = xgpu_vulkan_kernel_label("game MODELS");
	int frame;

	(void)gap;
	if (xgpu_vulkan_kernel_label("game MODELS") != b)
		return 1;
	for (frame = 0; frame < 31; frame++)
	{
		/* (recorded: the main commands' start, a raygen kernel's end, then
		the early commands' start and end, which ran first, then the pass's
		draws, its stores' timestamp counting no more piece) */
		uint64_t base = mask - 500 + (uint64_t)frame * 7;
		struct xgpu_vulkan_kernel_mark marks[6] = {
			{ base + 100, XGPU_VULKAN_KERNEL_GAP, 0, 1 },
			{ base + 300, 0, 1, 1 },
			{ base, XGPU_VULKAN_KERNEL_GAP, 0, 1 },
			{ base + 80, 0, 1, 1 },
			{ base + 1000, 0, 1, 1 },
			{ base + 1100, 0, 0, 1 },
		};

		marks[1].label = a;
		marks[3].label = early;
		marks[4].label = b;
		marks[5].label = b;
		for (int k = 0; k < 6; k++)
			marks[k].ticks &= mask;
		/* (the frame before the last: one timestamp never written, left out) */
		if (frame == 29)
			marks[4].available = 0;
		else
			xgpu_vulkan_kernel_measured(1.25);
		xgpu_vulkan_kernel_frame((uint64_t)frame, marks, 6, 0.001, mask);
	}
	return 0;
}
"""


def compiler():
    for name in ("cc", "clang", "gcc"):
        if shutil.which(name):
            return name
    pytest.skip("no C compiler")


def test_sums(tmp_path):
    (tmp_path / "host.h").write_text(HOST_H)
    (tmp_path / "driver.c").write_text(DRIVER)
    program = tmp_path / "driver"
    subprocess.run([compiler(), "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(tmp_path), "-I",
                    str(SUMS.parent), str(tmp_path / "driver.c"), str(SUMS), "-o", str(program)], check=True)
    out = subprocess.run([str(program)], check=True, capture_output=True, text=True).stdout
    assert "a timed frame left out: a timestamp never written" in out
    log = tmp_path / "halo.log"
    log.write_text(out)
    summaries = kernel_times.read_log(log)
    assert len(summaries) == 1
    summary = summaries[0]
    # (frames 0 to 30 but 29: 30 timed)
    assert (summary.first, summary.last, summary.frames) == (0, 30, 30)
    assert summary.kernels["LIGHT TRANSPORT e1_di_shade.rgen"] == (pytest.approx(0.2), pytest.approx(1.0))
    assert summary.kernels["game MODELS"] == (pytest.approx(0.8), pytest.approx(1.0))
    assert summary.kernels["early commands"] == (pytest.approx(0.08), pytest.approx(1.0))
    assert summary.totals["timed"] == pytest.approx(1.08)
    assert summary.totals["between submissions"] == pytest.approx(0.02)
    assert summary.totals["span"] == pytest.approx(1.1)
    assert summary.totals["measured"] == pytest.approx(1.25)
    assert summary.timestamps == pytest.approx(6.0)
    # (the largest first)
    labels = [line.rsplit(", ", 1)[1] for line in out.splitlines() if "kernel time:" in line]
    assert labels == ["game MODELS", "LIGHT TRANSPORT e1_di_shade.rgen", "early commands"]

"""Exercise the wavefront allocator's real queue limits without a Vulkan device."""
from pathlib import Path
import subprocess


def test_wavefront_queue_bounds(tmp_path):
    host = Path(__file__).resolve().parents[1] / "port/linux/vulkan/xgpu_vulkan_lt2.c"
    source = host.read_text()
    start = source.index("enum\n{\n\tPT_WF_RAY_BYTES")
    end = source.index("/* Ensure and bind all persistent", start)
    program = """#include <stdint.h>
#include <assert.h>
""" + source[start:end] + """
int main(void)
{
    const uint32_t unlimited = UINT32_MAX;
    const uint32_t minimum = 128u << 20;
    const uint64_t vram = 24ull << 30;
    uint32_t rows;

    assert(pt_wf_queue_bytes(1, 3, 0) == 4 + 3 * 68);
    assert(pt_wf_queue_bytes(1, 3, 1) == 4 + 3 * 72);
    assert(pt_wf_stripe_height(0, 1080, 3, 0, 0, minimum, vram) == 0);
    assert(pt_wf_stripe_height(1919, 0, 3, 0, 0, minimum, vram) == 0);
    assert(pt_wf_stripe_height(1919, 17, 3, 0, 0, minimum, vram) == 24);
    assert(pt_wf_stripe_height(1920, 1080, 3, 0, 128, minimum, vram) == 128);
    assert(pt_wf_stripe_height(1920, 1080, 3, 0, 0, 1024, vram) == 0);

    /* An explicit stripe may exceed the automatic budget but never the
       device's descriptor range or the pixel map's 24-bit ray offset. */
    rows = pt_wf_stripe_height(3840, 2160, 3, 0, 2160, minimum, vram);
    assert(rows == (minimum / (3840 * 3 * 32) & ~7u));
    rows = pt_wf_stripe_height(3840, 2160, 3, 1, 2160, unlimited, vram);
    assert(rows == (0xffffffu / (3840 * 3) & ~7u));
    rows = pt_wf_stripe_height(1920, 1080, 3, 0, 0, unlimited, vram);
    assert(rows == 1080);
    /* Native 4K playable (2-spp cap) fits in a single unstriped pass on >=16 GiB GPUs. */
    assert(pt_wf_stripe_height(3840, 2160, 2, 0, 0, unlimited, vram) == 2160);
    assert(pt_wf_stripe_height(3840, 2160, 2, 0, 0, unlimited, 16ull << 30) == 2160);
    rows = pt_wf_stripe_height(3840, 2160, 2, 0, 0, unlimited, 8ull << 30);
    assert(rows > 0 && rows < 2160 && rows * 3840 * 140 <= (8ull << 30) / 12);
    rows = pt_wf_stripe_height(3840, 2160, 3, 0, 0, unlimited, vram);
    assert(rows > 0 && rows % 8 == 0 && rows * 3840 * 208 <= (1280ull << 20));
    assert(pt_wf_stripe_height(3840, 2160, 3, 1, 0, unlimited, vram) <= rows);
    rows = pt_wf_stripe_height(3840, 2160, 3, 1, 0, unlimited, 1ull << 30);
    assert(rows > 0 && rows * 3840 * 220 <= (1ull << 30) / 12);
}
"""
    binary = tmp_path / "check"
    subprocess.run(["cc", "-std=c99", "-Wall", "-Werror", "-x", "c", "-", "-o", binary],
                   input=program, text=True, check=True)
    subprocess.run([binary], check=True)

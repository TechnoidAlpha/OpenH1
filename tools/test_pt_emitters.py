"""PT emitter uploads and the compact changing-light grid dispatch."""
import os
from pathlib import Path
import shutil
from struct import pack
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]
VULKAN = ROOT / "port/linux/vulkan"


def test_emitter_updates(tmp_path):
    compiler = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not compiler:
        pytest.skip("requires a C compiler")
    source = tmp_path / "emitters.c"
    source.write_text(r"""
#include "xgpu_vulkan_lt2_lights_upload.h"
#include <assert.h>

static lt2_emitter_row rows[522], resident[522];
static uint32_t work[LT2_BRICKS];

int main(void)
{
    struct lt2_brick_map empty = { { -65, -63, -31 }, { 0 } }, a = empty, b = empty;
    int first, end;
    const int outside[2][3] = { { 63, -12, -9 }, { 100, 12, 9 } };
    const int first_light[2][3] = { { -5, -3, -3 }, { 2, 4, 4 } };
    const int second_light[2][3] = { { 62, 64, 32 }, { 64, 65, 33 } };
    const int all[2][3] = { { -1023, -1023, -511 }, { 1022, 1022, 510 } };
    const uint32_t flag = 1;

    lt2_emitter_span(rows, 521, resident, 0, &first, &end);
    assert(first == 0 && end == 521);
    lt2_emitter_span(rows, 521, resident, 521, &first, &end);
    assert(first == end);
    memcpy(&rows[520][4][3], &flag, sizeof(flag));
    lt2_emitter_span(rows, 521, resident, 521, &first, &end);
    assert(first == 520 && end == 521);
    memcpy(resident, rows, sizeof(rows));
    rows[7][1][0] = 1.25f;
    rows[511][0][3] = 14.0f;
    lt2_emitter_span(rows, 521, resident, 521, &first, &end);
    assert(first == 7 && end == 512);
    memcpy(resident + first, rows + first, (end - first) * sizeof(rows[0]));
    assert(!memcmp(rows, resident, sizeof(rows)));
    lt2_emitter_span(rows, 522, resident, 521, &first, &end);
    assert(first == 521 && end == 522);

    assert(lt2_brick_work(&empty, NULL, work) == LT2_BRICKS);
    lt2_brick_cover(&a, outside);
    assert(lt2_brick_work(&a, &empty, work) == 0);
    lt2_brick_cover(&a, first_light);
    lt2_brick_cover(&a, first_light);
    assert(lt2_brick_work(&a, &empty, work) == 8);
    assert(work[0] == 15 + 15 * 32 + 7 * 1024);
    assert(work[7] == 16 + 16 * 32 + 8 * 1024);
    lt2_brick_cover(&b, second_light);
    assert(lt2_brick_work(&b, &a, work) == 9);
    assert(work[8] == LT2_BRICKS - 1);
    assert(lt2_brick_work(&empty, &b, work) == 1);
    assert(lt2_brick_work(&b, &b, work) == 1);
    b.origin[1]++;
    assert(lt2_brick_work(&b, &a, work) == LT2_BRICKS);
    lt2_brick_cover(&a, all);
    assert(lt2_brick_work(&a, &empty, work) == LT2_BRICKS);
    for (uint32_t i = 0; i < LT2_BRICKS; ++i)
        assert(work[i] == i);
    return 0;
}
""")
    binary = tmp_path / "emitters"
    subprocess.run([compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{VULKAN}",
                    f"-I{ROOT / 'port/linux/src'}", str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


def test_sparse_grid_matches_dense():
    """Run the actual grid shader with two overlapping lamps, then retire both."""
    np = pytest.importorskip("numpy")
    moderngl = pytest.importorskip("moderngl")
    try:
        ctx = moderngl.create_standalone_context(backend="egl", require=450)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.5 context: {error}")
    grid = (VULKAN / "lt/lt2_lights_grid.comp").read_text()
    source = """#version 450
        #define LT2_BUFFER_OWN_LIGHTS 0
        #define LT2_LISTS_BUFFER 1
        #define LT2_IMAGE_OWN_LIGHTS 0
        #define LT2_IMAGE_LIGHTS 0
        #define LT2_LIGHT_ROW_CHANGING 8u
        #define LT2_CELL 4.0
        #define LT2_LIGHT_SPOT 1
        #define LT2_LIGHT_PANEL 2
        #define LT2_LIGHT_LINE 4
        #define packed packed_value  // "packed" is reserved in OpenGL GLSL
        uniform struct Params { ivec4 origin_count; uvec4 flags_cap; } own;
        layout(std430, binding = 0) buffer Data { uint words[]; } lt2_buffers[2];
        layout(rgba32ui, binding = 0) uniform writeonly uimage2D lt2_uint_out[1];
        layout(binding = 0) uniform sampler2D lt2_float[1];
    """ + grid[grid.index("layout(local_size_x"):]
    try:
        kernel = ctx.compute_shader(source)
        meta = ctx.buffer(reserve=256)
        lists = ctx.buffer(reserve=65536)
        meta.bind_to_storage_buffer(0)
        lists.bind_to_storage_buffer(1)
        image = ctx.texture((128, 8192), 4, dtype="u4")
        image.bind_to_image(0, read=False)
        ctx.texture((8, 10), 4, dtype="f4").use(0)
        origin = (-7, -7, -7)
        # Only brick (1,1,1) holds these lights. Negative cell coordinates wrap.
        bounds = (0xFFFD,) * 3  # min=-3, max=0
        def dispatch(slots, sparse):
            packed = b"".join(pack("=7fI5f3I", -4., -4., -4., 5., 0., 0., 1., slot,
                                   1.0 + slot, .01, .04, .0, .0, *bounds) for slot in range(slots))
            meta.write(packed + pack("=I", 1 + 32 + 1024))
            lists.write(pack("=I", 1))
            kernel["own.origin_count"].value = (*origin, slots)
            kernel["own.flags_cap"].value = (1, 16384, 1, int(sparse))
            kernel.run(*((1, 1, 1) if sparse else (2, 2, 2)))
            ctx.memory_barrier()
            heads = np.frombuffer(image.read(), dtype="=u4").reshape(64, 128, 128, 4)
            words = np.frombuffer(lists.read(), dtype="=u4")
            result = {}
            for z in range(-3, 1):
                for y in range(-3, 1):
                    for x in range(-3, 1):
                        key, count, first, alias = map(int, heads[z, y, x])
                        if key:
                            assert count == slots and alias == 0x80000000
                            result[key] = tuple(words[first:first + 3 * count + 1])
            return result

        reference = dispatch(2, False)
        assert reference and all(tuple(words[:2]) == (1, 0) for words in reference.values())
        assert not dispatch(0, True)
        assert dispatch(2, True) == reference
    finally:
        ctx.release()

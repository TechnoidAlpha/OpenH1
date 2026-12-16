"""Check the path tracer's quantized nearby-emitter CDF on the GPU."""
from pathlib import Path

import pytest

from harness import function


def test_all_quantized_draws():
    np = pytest.importorskip("numpy")
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.3 context: {error}")

    # The whole mass at each of the 32 slots, a nearly uniform distribution,
    # and a skewed row with leading, interior and trailing zero-width intervals.
    rows = np.tri(32, dtype=np.uint32).T * 65535
    rows = np.vstack((rows, np.arange(1, 33) * 65535 // 32,
                      np.repeat([0, 1, 15, 60000, 65535], [3, 2, 13, 7, 7]))).astype(np.uint32)
    ids = 317 + np.arange(32, dtype=np.uint32) * 19
    shader = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt/lt2_bake.glsl"
    source = """#version 430
        layout(local_size_x = 64) in;
        layout(std430, binding = 0) readonly buffer Rows { uint words[]; };
        layout(std430, binding = 1) writeonly buffer Output { uvec2 results[]; };
        #define LT2_BAKE_PT_LAMPS
        #define LT2_BAKE_NEAR 32u
        uint lt2_bake_word(uint at) { return words[at]; }
    """ + function(shader.read_text(), "lt2_bake_near_draw") + """
        void main() {
            uint k = gl_GlobalInvocationID.x, row = gl_GlobalInvocationID.y;
            float u = k == 65535u ? 1.0 : (float(k) + 0.5) / 65535.0;
            float chance;
            uint id = lt2_bake_near_draw(row * LT2_BAKE_NEAR, u, chance);
            results[row * 65536u + k] = uvec2(id, floatBitsToUint(chance));
        }
    """
    try:
        kernel = context.compute_shader(source)
        table = context.buffer(((rows << 16) | ids).tobytes())
        result = context.buffer(reserve=len(rows) * 65536 * 8)
        table.bind_to_storage_buffer(0)
        result.bind_to_storage_buffer(1)
        kernel.run(1024, len(rows), 1)
        context.memory_barrier()
        draws = np.frombuffer(result.read(), dtype=np.uint32).reshape(len(rows), 65536, 2)
    finally:
        context.release()

    uniform = np.minimum(np.arange(65536, dtype=np.uint32), 65534)
    for cdf, draw in zip(rows, draws):
        slots = np.searchsorted(cdf, uniform, side="right")
        width = np.diff(cdf, prepend=np.uint32(0))
        chance = width[slots].astype(np.float32) * np.float32(1 / 65535)
        np.testing.assert_array_equal(draw[:, 0], ids[slots])
        np.testing.assert_array_equal(draw[:, 1], chance.view(np.uint32))

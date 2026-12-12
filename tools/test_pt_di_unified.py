"""Check the source target carried between the two unified DI passes."""
from pathlib import Path
from struct import iter_unpack, pack

import pytest

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"


def test_di_source_target():
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires EGL OpenGL 4.3 ({error})")
    # Include midpoints between representable values, the split high bit,
    # and enough dynamic range to catch unintended half-float conversion.
    targets = [2.0 ** exponent * (1 + step / 512)
               for exponent in range(-35, 27) for step in range(512)]
    targets.extend([0.0, 1e-30, 1e30])
    try:
        common = (LT / "lt2_pt_wf_common.glsl").read_text()
        flags = "\n".join(line for line in common.splitlines() if line.startswith("#define WF_DI_RES_FLAG_"))
        kernel = context.compute_shader("""#version 430
            layout(local_size_x = 1) in;
            layout(std430, binding = 0) readonly buffer Input { float targets[]; };
            layout(std430, binding = 1) writeonly buffer Output { uvec4 results[]; };
        """ + flags + "\n" + (LT / "lt2_pt_wf_di_helpers.glsl").read_text() + """
            void main() {
                uint i = gl_GlobalInvocationID.x;
                uint original = i % 17u;
                if ((i & 1u) != 0u) original |= WF_DI_RES_FLAG_TRANSIENT;
                if ((i & 2u) != 0u) original |= WF_DI_RES_FLAG_VERIFIED;
                uint stored = original | wf_di_pack_target(targets[i]);
                results[i] = uvec4(original, stored, floatBitsToUint(wf_di_source_target(original)),
                                   floatBitsToUint(wf_di_source_target(stored)));
            }
        """)
        inputs = context.buffer(pack(f"={len(targets)}f", *targets))
        results = context.buffer(reserve=16 * len(targets))
        inputs.bind_to_storage_buffer(0)
        results.bind_to_storage_buffer(1)
        kernel.run(len(targets))
        context.memory_barrier()
        rows = list(iter_unpack("=IIff", results.read()))
    finally:
        context.release()
    for original, stored, fallback, decoded in rows:
        assert stored & 0x6000ffff == original
        assert fallback == 0
    values = [row[3] for row in rows]
    assert values[:-3] == pytest.approx(targets[:-3], abs=0, rel=0.002)
    assert values[-3] == 0
    assert 0 < values[-2] < values[0]
    assert values[-4] < values[-1] < 2 ** 28

"""Exercise the wavefront hit queues at full capacity, including the glass-only payload."""
from pathlib import Path
from struct import pack, unpack

import pytest

from harness import function

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"
CAPACITY = 257


@pytest.fixture(scope="module")
def queues():
    moderngl = pytest.importorskip("moderngl")
    try:
        ctx = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.3 context: {error}")

    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    mesh_count = next(line for line in (LT / "lt2_common.glsl").read_text().splitlines()
                      if line.startswith("#define HIT_MESHES "))
    flags = [line for line in common.splitlines() if line.startswith("#define WF_HIT_")]
    functions = ("wf_hit_write", "wf_hit_read", "wf_hit_bsp_write", "wf_hit_model_write", "wf_hit_model_read")
    helpers = "\n".join(flags + [function(common, name) for name in functions])
    shader = """#version 430
        layout(local_size_x = 32) in;
        layout(std430, binding = 0) buffer Queue { uint words[]; } lt2_buffers[2];
        layout(std430, binding = 2) writeonly buffer Output { uint errors[]; };
        #define WF_BUF_HITS 0
        #define WF_BUF_MODEL_META 1
        uniform uint capacity, bsp_count, writing;
        struct Params { uvec4 wf; };
        Params own;
    """ + mesh_count + "\n" + helpers + """
        void main() {
            own.wf = uvec4(0, 0, capacity, capacity);
            uint i = gl_GlobalInvocationID.x;
            if (i >= capacity)
                return;
            bool model = i >= bsp_count;
            uint at = model ? i - bsp_count : i;
            uint ray = 0x00fffffeu - i;
            uint primitive = 0xffffffffu - i;
            uint instance = (i % 4u == 0u) ? 4095u : i;
            uint mesh = (HIT_MESHES - 1u) - ((i * 127u) & (HIT_MESHES - 1u));
            uint owner = 0xffffffu - i * 65535u;
            uint geom = i & 1u;
            vec2 uv = vec2(float(i), float(256u - i)) / 256.0;
            vec3 transmission = i % 3u == 0u ? vec3(0.125, 0.375, 0.9375) : vec3(1.0);
            float distance = 0.1234567 + float(i);
            if (writing != 0u) {
                if (model)
                    wf_hit_model_write(at, ray, distance, primitive, instance, mesh, owner, geom, uv, transmission);
                else
                    wf_hit_bsp_write(at, ray, distance, primitive, uv, transmission, instance);
                return;
            }
            uint r, p, inst, m, o, g;
            float t;
            vec2 bary;
            vec3 through;
            bool valid = true;
            if (model) {
                wf_hit_model_read(at, r, t, p, inst, m, o, g, bary, through);
                valid = m == mesh && o == owner && g == geom;
            } else {
                wf_hit_read(at, r, t, p, bary, through, inst);
            }
            valid = valid && r == ray && p == primitive && inst == instance && t == distance &&
                bary == unpackUnorm2x16(packUnorm2x16(uv)) && through == transmission;
            errors[i] = valid ? 0u : 1u;
        }
    """
    try:
        kernel = ctx.compute_shader(shader)
        shared, model, errors = [ctx.buffer(reserve=CAPACITY * stride) for stride in (24, 4, 4)]
        for slot, buf in enumerate((shared, model, errors)):
            buf.bind_to_storage_buffer(slot)
        kernel["capacity"].value = CAPACITY
        yield ctx, kernel, shared, model, errors
    finally:
        ctx.release()


@pytest.mark.parametrize("bsp_count", (0, 1, 63, 128, CAPACITY - 1, CAPACITY))
def test_hit_roundtrip(queues, bsp_count):
    ctx, kernel, shared, model, errors = queues
    sentinel = 0xdeadbeef
    for buf in (shared, model, errors):
        buf.clear(chunk=pack("=I", sentinel))
    kernel["bsp_count"].value = bsp_count
    for writing in (1, 0):
        kernel["writing"].value = writing
        kernel.run((CAPACITY + 31) // 32)
        ctx.memory_barrier()
    failed = unpack(f"={CAPACITY}I", errors.read())
    assert not any(failed), [i for i, error in enumerate(failed) if error]

    # Opaque rays skip the RG transmission plane. A BSP hit with a small
    # instance ID also skips the blue/instance plane and the model payload.
    rg = unpack(f"={CAPACITY}I", shared.read(CAPACITY * 4, CAPACITY * 16))
    tail = unpack(f"={CAPACITY}I", shared.read(CAPACITY * 4, CAPACITY * 20))
    extra = unpack(f"={CAPACITY}I", model.read())
    for i in range(CAPACITY):
        bsp = i < bsp_count
        slot = i if bsp else CAPACITY - 1 - (i - bsp_count)
        glass = i % 3 == 0
        assert (rg[slot] != sentinel) == glass
        assert (tail[slot] != sentinel) == (glass or not bsp or i >= 64 or i % 4 == 0)
        assert (extra[i] != sentinel) == (i < CAPACITY - bsp_count)

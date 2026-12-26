"""Exercise the path tracer's cache resolve and adaptive lookup with synthetic lighting."""
from pathlib import Path
from struct import unpack

import pytest

from harness import function

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"
COLOUR = (0.25, 0.5, 0.75)


@pytest.fixture
def cell():
    moderngl = pytest.importorskip("moderngl")
    try:
        ctx = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.3 context: {error}")
    common = """#version 430
        layout(std430, binding = 0) buffer Cache { uint words[]; } lt2_buffers[1];
        #define LT2_BUFFER_OWN_STILL 0
    """ + function((LT / "hash.glsl").read_text(), "pcg4d") + "\n" + (LT / "lt2_pt_sharc.glsl").read_text()
    resolve = (LT / "lt2_pt_sharc_resolve.comp").read_text()
    trace = (LT / "lt2_pt_wf_trace.comp").read_text()
    try:
        resolve_shader = ctx.compute_shader(common + """
            uniform struct Params { uvec4 params; } own;
        """ + resolve[resolve.index("layout(local_size_x"):])
        lookup = ctx.compute_shader(common + """
            layout(local_size_x = 1) in;
            layout(std430, binding = 1) writeonly buffer Result { vec4 result; };
            uniform uint changing, samples;
            uniform bool refresh, diffuse, opposite;
            uniform vec3 colour;
            uniform float offset_x;
            struct Camera { vec4 camera[1]; };
            Camera pass;
            uvec2 lt2_lights_at(vec3 p) { return uvec2(0u, changing); }
        """ + function(trace, "wf_sharc_bounce") + """
            void main() {
                pass.camera[0] = vec4(0.0);
                vec3 p = vec3(0.28, 0.10, 0.0);
                vec3 face = vec3(0, 0, opposite ? -1 : 1);
                for (uint i = 0u; i < samples; ++i)
                    sharc_accumulate(p, face, pass.camera[0].xyz, colour);
                vec3 rad;
                bool hit = wf_sharc_bounce(p, p + vec3(offset_x, 0, 0), face, refresh, diffuse, true, rad);
                result = vec4(rad, hit ? 1.0 : 0.0);
            }
        """)
        cache = ctx.buffer(reserve=262144 * 32)
        cache.clear()
        cache.bind_to_storage_buffer(0)
        result = ctx.buffer(reserve=16)
        result.bind_to_storage_buffer(1)

        def run(samples=0, colour=COLOUR, *, refresh=False, changing=0, offset=0., diffuse=True,
                resolve=False, history=64, age=180, clear=0, opposite=False):
            for name, value in (("samples", samples), ("colour", colour), ("refresh", refresh),
                                ("changing", changing), ("offset_x", offset), ("diffuse", diffuse),
                                ("opposite", opposite)):
                lookup[name].value = value
            lookup.run()
            ctx.memory_barrier()
            if resolve or samples or clear:
                resolve_shader["own.params"].value = (clear, history, age, 0)
                resolve_shader.run(4096)
                ctx.memory_barrier()
            r, g, b, hit = unpack("=4f", result.read())
            return (r, g, b) if hit else None

        yield run
    finally:
        ctx.release()


def test_refresh_requires_recent_consensus(cell):
    assert cell(64) is None
    assert cell(8, refresh=True) is None
    assert cell(8, refresh=True) is None
    assert cell(refresh=True) == COLOUR
    assert cell(refresh=True, changing=1) is None
    assert cell(resolve=True) == COLOUR
    assert cell(resolve=True) == COLOUR
    assert cell(refresh=True) is None
    assert cell() == COLOUR


def test_jitter_fallback(cell):
    cell(64)
    assert cell(offset=0.04) == COLOUR
    assert cell(offset=0.04, changing=1) is None
    assert cell(offset=0.04, refresh=True) is None
    assert cell(offset=0.04, diffuse=False) is None
    for _ in range(5):
        cell(resolve=True)
    assert cell(offset=0.04) is None


def test_sustained_change_outweighs_single_outlier(cell):
    cell(64)
    cell(8)
    cell(8)
    dark = (0., 0., 0.)
    cell(8, dark)
    assert cell(refresh=True) is None
    assert cell()[1] == pytest.approx(0.5 * 64 / 68, abs=0.001)
    cell(8, dark)
    assert cell()[1] == pytest.approx(0.5 * 64 / 68 * 8 / 12, abs=0.001)


def test_transition_and_eviction(cell):
    cell(64)
    cell(8)
    cell(8)
    cell(resolve=True, history=8)
    assert cell(refresh=True) is None
    cell(8, (0., 0., 0.))
    assert cell()[1] == pytest.approx(0.5 * 8 / 12, abs=0.001)
    for _ in range(3):
        cell(resolve=True, age=2)
    assert cell() is None
    cell(64)
    assert cell(clear=1) == COLOUR
    assert cell() is None


def test_cold_sparse_and_opposite_faces(cell):
    cell(5)
    assert cell(1) is None
    assert cell() == COLOUR
    assert cell(opposite=True) is None
    cell(64)
    for _ in range(4):
        cell(1)
    assert cell(refresh=True) is None
    assert cell() == COLOUR


def test_hue_change_resumes_refresh(cell):
    cell(64)
    cell(8)
    cell(8)
    assert cell(refresh=True) == COLOUR
    # Same luminance to within 0.1%, different red and green channels.
    cell(8, (0.75, 0.3515625, 0.75))
    assert cell(refresh=True) is None

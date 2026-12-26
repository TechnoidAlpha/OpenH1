"""Exercise the actual path-tracer packing and HDR transfer functions on EGL."""
from pathlib import Path
from struct import unpack

import pytest

from harness import function

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"


@pytest.fixture(scope="module")
def egl():
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires EGL OpenGL 4.3 ({error})")
    yield context
    context.release()


def test_glossy_source_normal(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    functions = ["wf_oct_encode", "wf_pack_bump16", "wf_unpack_bump16", "wf_res_pack_pos",
                 "wf_spec_pack_pos", "wf_spec_source_normal"]
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
    """ + function((LT / "lt2_common.glsl").read_text(), "lt2_unfold") + "\n" +
        "\n".join(line for line in common.splitlines() if line.startswith("#define WF_RES_")) + "\n" +
        "\n".join(function(common, name) for name in functions) + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            vec3 n = lt2_unfold(vec2(i % 64u, i / 64u) / 31.5 - 1.);
            uvec4 surf = uvec4(0u, 0u, 0u, wf_pack_bump16(n) << 16u);
            vec3 ns = normalize(vec3(-0.6, 0.2, -0.3));
            uvec4 p = wf_spec_pack_pos(vec4(1.), ns, 12u, surf, n);
            vec3 fine = wf_spec_source_normal(surf, p.w);
            values[i] = vec4(distance(n, fine), distance(n, wf_unpack_bump16(surf.w >> 16u)),
                             p.w & 255u, (p.w >> 16u) == wf_pack_bump16(ns) ? 1. : 0.);
        }
    """)
    result = egl.buffer(reserve=4096 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(4096)
    egl.memory_barrier()
    values = unpack("=16384f", result.read())
    assert max(values[::4]) < 0.0025
    assert sum(values[::4]) < sum(values[1::4]) / 10
    assert set(values[2::4]) == {1 + 4 + 12 * 8}
    assert set(values[3::4]) == {1}


def test_intermediate_hdr_round_trip(egl):
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
    """ + (LT / "pt_display.glsl").read_text() + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            vec3 src = vec3(1., .25, .05) * exp2(float(i) / 16. - 4.);
            vec3 encoded = pt_shoulder(src, true);
            vec3 decoded = pt_unshoulder(encoded, true);
            float step_size = max(0.001, encoded.r * 0.001);
            float slope = (pt_unshoulder(encoded + vec3(step_size), true).r - decoded.r) / step_size;
            values[i] = vec4((decoded - src) / src, slope);
        }
    """)
    result = egl.buffer(reserve=256 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(256)
    egl.memory_barrier()
    values = unpack("=1024f", result.read())
    assert all(abs(x) < 2e-5 for i, x in enumerate(values) if i % 4 != 3)
    assert all(0.9 < x < 8.1 for x in values[3::4])


def test_flash_metrics():
    np = pytest.importorskip("numpy")
    pytest.importorskip("PIL")
    from pt_stability import stability

    frames = np.asarray([[[10, 210]], [[50, 210]], [[10, 210]]], dtype=np.uint8)
    result = stability(frames)
    assert result["peak"] == 40
    assert result["flashes_32_per_million"] == pytest.approx(1e6 / 6)
    assert stability(frames * 0)["peak"] == 0
    with pytest.raises(ValueError):
        stability(frames[:2])
    # Ignore monotone changes. Subtraction must stay signed on dark pixels.
    ramp = np.asarray([[[0, 225]], [[100, 40]], [[200, 0]]], dtype=np.uint8)
    assert stability(ramp, 1)["flashes_8_per_million"] == 0
    assert stability(frames, 1)["peak"] == 40


def test_lobe_refresh_and_sequence_wrap(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
        struct Params { uvec4 seed; };
        Params own;
    """ + function((LT / "hash.glsl").read_text(), "pcg4d") + "\n" +
        function(common, "wf_sample_pair") + "\n" + function(common, "wf_lobe_sample") + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            own.seed = uvec4(i - 512u);
            ivec2 pixel = ivec2(20, 34);
            values[i] = vec4(wf_sample_pair(pixel, 0u), wf_sample_pair(pixel, 1u).x, wf_lobe_sample(pixel));
        }
    """)
    result = egl.buffer(reserve=1024 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(1024)
    egl.memory_barrier()
    values = unpack("=4096f", result.read())
    assert all(0 <= value < 1 for value in values)
    assert values[::4] != values[2::4]
    for threshold in (0.15, 0.85):
        indices = [i for i, sample in enumerate(values[3::4]) if sample < threshold]
        assert len(indices) == pytest.approx(1024 * threshold, abs=2)
        assert max(b - a for a, b in zip(indices, indices[1:])) <= 8


def test_rr_lobe_schedule_and_carry(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    names = ("wf_interleave", "wf_glossy_phase", "wf_oct_encode", "wf_pack_bump16",
             "wf_unpack_bump16", "wf_res_pack_pos", "wf_res_unpack_pos", "wf_spec_unpack_pos")
    defines = ("#define WF_FLAG_RR ", "#define WF_RES_", "#define WF_SPEC_CARRIED ")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { uvec4 values[]; };
        struct Params { uvec4 seed; };
        Params own;
    """ + function((LT / "lt2_common.glsl").read_text(), "lt2_unfold") + "\n" +
        "\n".join(line for line in common.splitlines() if line.startswith(defines)) + "\n" +
        "\n".join(function(common, name) for name in names) + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            own.seed = uvec4(i - 8u, 0u, 0u, (i & 8u) != 0u ? WF_FLAG_RR : 0u);
            bool paired = wf_interleave((i & 1u) != 0u, (i & 2u) != 0u, (i & 4u) != 0u);
            bool a = wf_glossy_phase(ivec2(34, 20));
            bool b = wf_glossy_phase(ivec2(35, 20));
            vec4 p;
            vec3 ns;
            uint M;
            bool eligible;
            uvec4 raw = wf_res_pack_pos(vec4(1.), vec3(0., 0., 1.), i, 0., true);
            raw.w |= WF_SPEC_CARRIED;
            wf_spec_unpack_pos(raw, p, ns, M, eligible);
            values[i] = uvec4(paired, a, b, eligible ? M : 99u);
        }
    """)
    result = egl.buffer(reserve=16 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(16)
    egl.memory_barrier()
    values = unpack("=64I", result.read())
    for i in range(16):
        assert values[i * 4:i * 4 + 4] == (int(i == 15), i % 2, 1 - i % 2, i)

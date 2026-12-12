"""Check unified DI reservoir precision and static lamp sampling on EGL."""
from pathlib import Path
from struct import iter_unpack, pack

import pytest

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


def helpers():
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    flags = "\n".join(line for line in common.splitlines() if line.startswith("#define WF_DI_RES_FLAG_"))
    return flags + "\n" + (LT / "lt2_pt_wf_di_helpers.glsl").read_text()


def test_di_source_target(egl):
    # Include midpoints between representable values, the split high bit,
    # and enough dynamic range to catch unintended half-float conversion.
    targets = [2.0 ** exponent * (1 + step / 512)
               for exponent in range(-35, 27) for step in range(512)]
    targets.extend([0.0, 1e-30, 1e30])
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) readonly buffer Input { float targets[]; };
        layout(std430, binding = 1) writeonly buffer Output { uvec4 results[]; };
    """ + helpers() + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            uint original = i % 17u;
            if ((i & 1u) != 0u) original |= 1u << 29u;  // reserved
            if ((i & 2u) != 0u) original |= WF_DI_RES_FLAG_VERIFIED;
            uint stored = original | wf_di_pack_target(targets[i]);
            results[i] = uvec4(original, stored, floatBitsToUint(wf_di_source_target(original)),
                               floatBitsToUint(wf_di_source_target(stored)));
        }
    """)
    inputs = egl.buffer(pack(f"={len(targets)}f", *targets))
    results = egl.buffer(reserve=16 * len(targets))
    inputs.bind_to_storage_buffer(0)
    results.bind_to_storage_buffer(1)
    kernel.run(len(targets))
    egl.memory_barrier()
    rows = list(iter_unpack("=IIff", results.read()))
    for original, stored, fallback, decoded in rows:
        assert stored & 0x6000ffff == original
        assert fallback == 0
    values = [row[3] for row in rows]
    assert values[:-3] == pytest.approx(targets[:-3], abs=0, rel=0.002)
    assert values[-3] == 0
    assert 0 < values[-2] < values[0]
    assert values[-4] < values[-1] < 2 ** 28


def test_static_draws(egl):
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Output { int draws[]; };
    """ + helpers() + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            uint history = i == 1u ? 0u : i == 2u ? 5u : 6u;
            history |= wf_di_pack_target(1.0);
            if (i == 3u) history = 0xffff0000u;
            draws[i] = wf_di_static_draws(i != 4u, uint(i == 5u), i == 6u ? 0.1 : 0.5,
                                         i == 6u ? 0.1 : i == 7u ? 0.75 : 0.5, history);
        }
    """)
    results = egl.buffer(reserve=8 * 4)
    results.bind_to_storage_buffer(0)
    kernel.run(8)
    egl.memory_barrier()
    assert [value for value, in iter_unpack("=i", results.read())] == [2, 4, 4, 4, 4, 4, 4, 4]


def test_static_draw_weights(egl):
    # Enumerate selection probabilities for a lamp in both lists, a lamp
    # absent from the near list, and a receiver with no near list at all.
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Output { vec4 estimates[]; };
    """ + helpers() + """
        void main() {
            int i = int(gl_GlobalInvocationID.x);
            int draws = 2 + i % 3;
            bool near = i < 6;
            float listed = i < 3 ? 0.25 : 0.0;
            float powered = 0.001;
            float pdf = wf_di_static_pdf(near, listed, powered);
            float expected = 0.0, capped = 0.0, total = 0.0;
            for (int m = 0; m < draws; ++m) {
                float share = wf_di_static_share(near, draws, m);
                float mass = near && m < draws - 1 ? listed : powered;
                expected += mass * share / pdf;
                capped += mass * share * min(1.0 / pdf, 32.0);
                total += share;
            }
            estimates[i] = vec4(expected, capped, total, wf_di_static_share(near, draws, draws - 1));
        }
    """)
    results = egl.buffer(reserve=9 * 16)
    results.bind_to_storage_buffer(0)
    kernel.run(9)
    egl.memory_barrier()
    for i, (expected, capped, total, global_share) in enumerate(iter_unpack("=4f", results.read())):
        assert expected == pytest.approx(1)
        assert capped == pytest.approx([1.0, 0.008, 0.032][i // 3])
        assert total == pytest.approx(1)
        assert global_share == pytest.approx(0.25 if i < 6 else 1 / (2 + i % 3))


def test_changing_light_selection(egl):
    # Two emitters at the receiver with different colors, split lobes and
    # colored visibility. Integrate over all strata of the selection draw.
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Output { vec4 values[]; };
    """ + helpers() + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            float sum = 0.;
            bool first = wf_di_offer(.25, .999, sum);
            bool second = wf_di_offer(.75, (float(i) + .5) / 256., sum);
            vec3 d = second ? vec3(.5, 0., 0.) : vec3(0., .25, 0.);
            vec3 s = second ? vec3(0., 0., .25) : vec3(0.);
            vec3 vis = second ? vec3(.5, 1., .25) : vec3(0., .75, 0.);
            float t = second ? .75 : .25;
            vec3 lit = wf_di_resolve(d, t, sum, vis) + wf_di_resolve(s, t, sum, vis);
            // An unrepresentable total / target must still resolve to a finite value.
            float large = wf_di_resolve(vec3(1.e-24), 1.e-24, 1.e18, vec3(1.)).x;
            values[i] = vec4(lit, first ? large : 0.);
        }
    """)
    results = egl.buffer(reserve=256 * 16)
    results.bind_to_storage_buffer(0)
    kernel.run(256)
    egl.memory_barrier()
    rows = list(iter_unpack("=4f", results.read()))
    assert all(row[3] == pytest.approx(1.e18) for row in rows)
    assert [sum(c) / 256 for c in zip(*rows)][:3] == pytest.approx([.25, .1875, .0625])


def test_persistent_visibility_shader(tmp_path):
    """The persistent pass must only compile the ordinary scene traversal."""
    import shutil
    import subprocess

    if not all(shutil.which(tool) for tool in ("glslangValidator", "spirv-dis")):
        pytest.skip("requires glslangValidator and spirv-dis")

    def disassemble(kernel, *defines):
        shader = LT / f"lt2_pt_wf_{kernel}.comp"
        out = tmp_path / (shader.name + ".spv")
        subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.2",
                        *defines, str(shader), "-o", str(out)], check=True)
        return subprocess.check_output(["spirv-dis", str(out)], text=True)

    producer = disassemble("di_unified")
    consumer = disassemble("di_shade_unified", "-DWF_DI_RETRACE=1")
    assert '"wf_persistent_visible(' in producer and '"wf_persistent_visible(' in consumer
    for function in ("wf_changing_visible", "wf_path_visible", "lt2_lights_at"):
        assert f'"{function}(' not in producer
        assert f'"{function}(' in consumer

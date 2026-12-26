"""Run the secondary lamp reservoir against a two-light scene on EGL."""
from pathlib import Path
from struct import iter_unpack

import pytest

from harness import function

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"


@pytest.fixture(scope="module")
def sampler():
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires EGL OpenGL 4.3 ({error})")
    # Equal global power. Only the first lamp appears in the near list and
    # its shadow ray crosses a sheet of glass with 50% transmittance.
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    functions = ["wf_next", "wf_random", "wf_random_pair", "wf_luminance", "pt_lamp_target",
                 "wf_secondary_near_draw", "wf_secondary_shadow_probability", "wf_secondary_static_lamps"]
    source = """#version 430
        layout(local_size_x = 64) in;
        layout(std430, binding = 0) writeonly buffer Output { vec4 results[]; };
        uniform bool paired, has_near;
        uniform float gain;
        const uint WF_FLAG_PLAYABLE = 1u, WF_FLAG_LAMP_GRID = 2u;
        const uint LT2_BAKE_LAMPS_AT = 4u, LT2_BAKE_NO_LAMP = ~0u, LT2_BAKE_LAMP_STILL = 2u;
        struct Params { uvec4 seed; };
        Params own = Params(uvec4(WF_FLAG_PLAYABLE));
        struct PtVertex { vec3 p, face, n, diffuse; vec2 cone; uint triangle; float roughness; };
        int draws = 0, local_draws = 0, shadows = 0;
        uint wf_lamp_word(uint at) { return at == 0u ? 2u : 0u; }
        float wf_lamp_float(uint at) { return at == 2u ? 2.0 : 1.0; }
        bool wf_near_list(uint tri, uint count, out uint at) { at = 0u; return has_near; }
        bool wf_grid_near_list(vec3 p, uint count, out uint at) { at = 0u; return false; }
        uint wf_near_draw(uint at, float u, out float mass) { ++local_draws; mass = 1.; return 0u; }
        float wf_near_chance(uint at, uint k) { return k == 0u ? 1. : 0.; }
        #define wf_grid_near_draw wf_near_draw
        #define wf_grid_near_chance wf_near_chance
        vec3 pt_wf_lamp_draw(uint k, vec3 p, vec3 n, vec3 face, vec2 xi, bool quantize,
                             out vec3 y, out float density, out float bound) {
            ++draws;
            y = vec3(float(k), 0., 1.);
            density = bound = 1.;
            return vec3(gain * (k == 0u ? .3 : .2));
        }
        vec3 wf_visible(vec3 p, vec3 ray, float d, vec2 cone) {
            ++shadows;
            return vec3(ray.x == 0. ? .5 : 1.);
        }
        bool pt_mirror(PtVertex v) { return false; }
        vec3 pt_diffuse_share(PtVertex v, vec3 l) { return vec3(1.); }
        vec3 pt_specular(PtVertex v, vec3 l) { return vec3(0.); }
    """ + "\n".join(function(common, name) for name in functions) + """
        void main() {
            uint i = gl_GlobalInvocationID.x, h = i;
            PtVertex v = PtVertex(vec3(0.), vec3(0.,0.,1.), vec3(0.,0.,1.), vec3(1.), vec2(0.), 0u, 1.);
            vec3 d, s;
            uint winner;
            wf_secondary_static_lamps(v, v.p, h, paired ? 2 : 4, paired, false, d, s, winner);
            results[i] = vec4(d.x, float(draws), float(local_draws), float(shadows));
        }
    """
    try:
        kernel = context.compute_shader(source)
        output = context.buffer(reserve=65536 * 16)
        output.bind_to_storage_buffer(0)

        def sample(gain, has_near=True, paired=True):
            kernel["gain"].value = gain
            kernel["paired"].value = paired
            kernel["has_near"].value = has_near
            kernel.run(1024)
            context.memory_barrier()
            return list(zip(*iter_unpack("=4f", output.read())))

        yield sample
    finally:
        context.release()


@pytest.mark.parametrize("has_near", [False, True])
@pytest.mark.parametrize("paired", [False, True])
def test_static_lamp_energy(sampler, has_near, paired):
    light, draws, local_draws, shadows = sampler(1.0, has_near, paired)
    assert sum(light) / len(light) == pytest.approx(0.35, rel=0.01)
    assert set(draws) == {2 if paired else 4}
    if paired:
        assert set(local_draws) == {int(has_near)}
    assert set(shadows) == {1}


def test_dim_shadow_roulette(sampler):
    light, _, _, shadows = sampler(0.00025)
    assert sum(light) / len(light) == pytest.approx(0.35 * 0.00025, rel=0.08)
    assert 0 < sum(shadows) < len(shadows) / 10
    assert max(light) <= 0.00401

"""Glossy paths keep directional radiance at their originating receiver."""
from struct import iter_unpack

import pytest

from harness import function
from test_pt_stability import LT, egl


def shader(egl, helpers, main, count, structs=""):
    source = "#version 430\n#define WF_DIRECTIONAL 1\n" + """
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 results[]; };
    """ + structs
    for file, names in helpers.items():
        code = (LT / ("lt2_pt_wf_" + file)).read_text()
        source += "\n" + "\n".join(function(code, name) for name in names)
    kernel = egl.compute_shader(source + "\nvoid main() { uint i = gl_GlobalInvocationID.x;\n" + main + "\n}")
    result = egl.buffer(reserve=count * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(count)
    egl.memory_barrier()
    return list(iter_unpack("=4f", result.read()))


def test_glossy_energy_partition(egl):
    # Vary roughness, illumination and the fraction of secondary radiance
    # coming from glossy paths. Include fully directional hits with no
    # reusable energy, and the same glass transmission in both components.
    rows = shader(egl, {"common.glsl": [
        "wf_luminance", "wf_spec_split", "wf_pack_rgb9e5", "wf_unpack_rgb9e5",
        "pt_smith", "pt_fresnel", "pt_specular", "wf_spec_response", "wf_spec_vndf_pdf_pi",
    ]}, """
        PtVertex v;
        v.p = vec3(0.);
        v.face = v.n = v.v = vec3(0., 0., 1.);
        v.f0 = v.f90 = vec3(.04);
        v.roughness = (i & 1u) == 0u ? .08 : .5;
        float nl = float((i / 2u) % 64u + 1u) / 64.;
        vec3 wi = vec3(sqrt(1. - nl * nl), 0., nl);
        vec3 through = vec3(.25, .75, .5);
        vec3 total = through * ((i & 128u) == 0u ? 1. : 64.);
        float fraction = float(i / 256u) / 4.;
        vec3 share, local;
        wf_spec_split(total, total * fraction, 8., share, local);
        vec3 direction;
        vec3 response = wf_spec_response(v, vec4(wi, 1.), -wi, direction);
        float pdf = wf_spec_vndf_pdf_pi(v, direction);
        vec3 reusable = wf_unpack_rgb9e5(wf_pack_rgb9e5(share)) * response / pdf;
        vec3 directional = wf_unpack_rgb9e5(wf_pack_rgb9e5(local)) * response / pdf;
        vec3 expected = total * min(1., 8. / wf_luminance(total)) * response / pdf;
        results[i] = vec4((reusable + directional) / expected, reusable.r / expected.r);
    """, 1280, "struct PtVertex { vec3 p, face, n, v, f0, f90; float roughness; };")
    for i, row in enumerate(rows):
        assert row[:3] == pytest.approx((1., 1., 1.), abs=0.006)
        assert row[3] == pytest.approx((i // 256) / 4, abs=0.006)


def test_glossy_weight_scale_invariance(egl):
    # The previous inverse PDF can exceed the range of a half. The two
    # target densities for this path must acquire the same scale in MIS.
    rows = shader(egl, {
        "common.glsl": ["wf_pack_weighted_radiance", "wf_spec_unpack_history", "wf_luminance"],
        "reuse.comp": ["wf_pair_share", "wf_pair_weight"],
    }, """
        vec3 L = vec3(.481, .12, .76);
        float W = exp2(float(i) / 4. - 32.);
        uint raw = wf_pack_weighted_radiance(L, W);
        vec3 unpacked;
        float scale;
        wf_spec_unpack_history(uvec2(raw, 0xffffffffu), unpacked, scale);
        vec3 dst = vec3(.08, .24, .12);
        vec3 src = vec3(.8, .1, .05);
        // Isolate quantization from the MIS algebra. Evaluate the same
        // rounded radiance once with the original weight, once normalized.
        vec3 rounded = unpacked * (scale / W);
        float a = wf_pair_weight(W, wf_luminance(rounded * dst), .75, wf_luminance(rounded * src), 5u, 2.);
        float b = wf_pair_weight(scale, wf_luminance(unpacked * dst), .75,
                                 wf_luminance(unpacked * src), 5u, 2.);
        results[i] = vec4((rounded - L) / .76, b / a);
    """, 257)
    for row in rows:
        assert max(map(abs, row[:3])) <= 1 / 256
        assert row[3] == pytest.approx(1., abs=1e-6)


def test_local_zero_draw_and_skip(egl):
    rows = shader(egl, {
        "common.glsl": ["wf_pack_weighted_radiance", "wf_spec_unpack_history"],
        "combine.comp": ["wf_directional_mean"],
    }, """
        vec3 L;
        float W;
        wf_spec_unpack_history(uvec2(wf_pack_weighted_radiance(vec3(1.), 0.), 0xffffffffu), L, W);
        vec3 old = vec3(3., 1., .25);
        vec3 fresh = vec3(0.);
        uint n = i == 1u ? 0u : 1u;
        uint prev = i == 2u ? 0u : 3u;
        results[i] = vec4(wf_directional_mean(fresh, n, old, prev), W);
    """, 3)
    assert rows[0] == pytest.approx((2.25, .75, .1875, 0.))
    assert rows[1] == pytest.approx((3., 1., .25, 0.))
    assert rows[2] == pytest.approx((0., 0., 0., 0.))

"""Run the wavefront spatial reuse equations on synthetic paths in EGL."""
from struct import unpack

import pytest

from harness import function
from test_pt_stability import LT, egl


def test_pairwise_reconnection(egl):
    reuse = (LT / "lt2_pt_wf_reuse.comp").read_text()
    helpers = ("wf_pair_share", "wf_pair_weight", "wf_pair_resolve", "wf_reflected_disparity")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
    """ + "\n".join(function(reuse, name) for name in helpers) + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            // One to three valid neighbors, and zero to sixteen center draws.
            uint pairs = i % 3u + 1u;
            float center = float(i / 3u) / 3.;
            float target = .75;
            float sum = 0.;
            for (uint k = 0u; k < pairs; ++k) {
                uint M = 1u + 7u * k;
                float source = exp2(10. * (float(k) - 1.));
                float J = exp2(float(k) - 1.);
                // The same constant contribution expressed in two measures.
                // Shift the center sample back with the reciprocal Jacobian.
                float local = wf_pair_share(center * target, float(M) * source / J);
                float shifted = wf_pair_weight(1. / (target * J), target, J, source, M, center);
                sum += local + shifted;
            }
            float resolved = wf_pair_resolve(sum, float(pairs), target) * target;
            float zero = wf_pair_weight(1., 1., 1., 0., 1u, center);
            // The center and three equal proposals have equal shares.
            float quarter = wf_pair_share(1. / 3., 1.);
            vec3 p = vec3(2., 3., 4.);
            float near_hit = wf_reflected_disparity(p, vec4(p + vec3(0., 0., 2.), 1.));
            float sky = wf_reflected_disparity(p, vec4(1., 0., 0., -1.));
            values[i] = vec4(resolved, zero, quarter, 1. / mix(near_hit, sky, quarter));
        }
    """)
    result = egl.buffer(reserve=51 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(51)
    egl.memory_barrier()
    values = unpack("=204f", result.read())
    assert values[::4] == pytest.approx([1.] * 51)
    assert set(values[1::4]) == {0.}
    assert set(values[2::4]) == {.25}
    assert values[3] == pytest.approx(1 / (.75 / 2 + .25 / 65000))


def test_visibility_tracks_the_winner(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    combine = (LT / "lt2_pt_wf_combine.comp").read_text()
    reuse = (LT / "lt2_pt_wf_reuse.comp").read_text()
    names = ("wf_oct_encode", "wf_pack_bump16", "wf_unpack_bump16", "wf_res_pack_pos",
             "wf_res_unpack_pos", "wf_spec_unpack_pos")
    defines = ("#define WF_RES_", "#define WF_SPEC_CARRIED ", "#define WF_GI_CARRIED ")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { uvec4 values[]; };
    """ + function((LT / "lt2_common.glsl").read_text(), "lt2_unfold") + "\n" +
        "\n".join(line for line in common.splitlines() if line.startswith(defines)) + "\n" +
        "\n".join(function(common, name) for name in names) + "\n" +
        function(combine, "wf_temporal_pos") + "\n" + function(reuse, "wf_needs_visibility") + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            bool glossy = (i & 1u) != 0u;
            bool carried = (i & 2u) != 0u;
            uint count = i / 4u + 1u;
            if (glossy)
                count = min(count, 12u);
            // Exercise the top GI count bit and all glossy normal residual bits.
            uvec4 p = wf_res_pack_pos(vec4(1.), vec3(0., 0., 1.), count, glossy ? 1. : 0., true);
            uvec4 raw = wf_temporal_pos(p, glossy, carried);
            vec4 pos;
            vec3 ns;
            uint M;
            bool eligible;
            float unused;
            if (glossy)
                wf_spec_unpack_pos(raw, pos, ns, M, eligible);
            else
                wf_res_unpack_pos(raw, pos, ns, M, unused, eligible);
            values[i] = uvec4(wf_needs_visibility(false, glossy, raw.w),
                              wf_needs_visibility(true, glossy, raw.w), eligible ? M : 99u,
                              (raw.w >> 8u) & 255u);
        }
    """)
    result = egl.buffer(reserve=64 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(64)
    egl.memory_barrier()
    values = unpack("=256I", result.read())
    for i in range(64):
        center, neighbor, draws, residual = values[4 * i:4 * i + 4]
        assert center == bool(i & 2)
        assert neighbor == 1
        assert draws == min(i // 4 + 1, 12 if i & 1 else 16)
        if i & 1:
            assert residual == 255


def test_temporal_energy_across_pdf_tail(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    combine = (LT / "lt2_pt_wf_combine.comp").read_text()
    names = ("pt_smith", "pt_fresnel", "pt_specular", "wf_spec_vndf_pdf_pi")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
        struct PtVertex { vec3 n, v, f0, f90; float roughness; };
    """ + "\n".join(function(common, name) for name in names) + "\n" +
        function(combine, "wf_temporal_weight") + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            PtVertex v;
            v.n = v.v = vec3(0., 0., 1.);
            v.f0 = v.f90 = vec3(.04);
            v.roughness = .10;
            float nl = float(i + 1u) / 256.;
            vec3 wi = vec3(sqrt(1. - nl * nl), 0., nl);
            float pdf = wf_spec_vndf_pdf_pi(v, wi);
            float target = pt_specular(v, wi).x * nl;
            // At normal incidence D cancels analytically against the VNDF PDF.
            float expected = .04 * 2. * nl / (nl + pt_smith(nl, .0001));
            float measured = wf_temporal_weight(1. / pdf, target, 3.5) * target;
            float diffuse = wf_temporal_weight(1. / nl, nl, 12.) * nl;
            values[i] = vec4(measured / expected, diffuse, pdf,
                             wf_temporal_weight(20. / pdf, pdf, 0.) * pdf);
        }
    """)
    result = egl.buffer(reserve=256 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(256)
    egl.memory_barrier()
    values = unpack("=1024f", result.read())
    assert min(values[2::4]) < .001
    assert max(values[2::4]) > 1000
    assert values[::4] == pytest.approx([1.] * 256, rel=1e-4)
    assert values[1::4] == pytest.approx([1.] * 256)
    assert values[3::4] == pytest.approx([20.] * 256)


def test_diffuse_refresh(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    eligible = next(line for line in common.splitlines() if line.startswith("#define WF_RES_ELIGIBLE_BIT"))
    budget = (LT / "lt2_pt_wf_budget.glsl").read_text()
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { uvec4 values[]; };
    """ + eligible + "\n" + budget + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            uint draws = i == 1u ? 6u : i == 2u ? 5u : 16u;
            uint prev = (draws << 3u) | (i == 3u ? 0u : 1u) | (i == 4u ? 0u : WF_RES_ELIGIBLE_BIT);
            if (i == 5u) prev |= 5u << 9u;
            if (i == 6u) prev |= 7u << 12u;
            bool fresh = i != 5u;
            uint meta = wf_gi_confidence(prev, fresh, 1., i == 7u ? 0. : i == 8u ? 2. : 1.);
            uint skipped = 0u;
            for (uint k = 0u; k < 4u; ++k)
                if (wf_gi_defer((prev & 255u) | meta, 0xfffffffeu + k)) ++skipped;
            values[i] = uvec4(skipped, meta >> 12u, (meta >> 9u) & 7u, meta & ~0xfe00u);
        }
    """)
    result = egl.buffer(reserve=9 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(9)
    egl.memory_barrier()
    rows = [unpack("=4I", result.read(16, offset=i * 16)) for i in range(9)]
    assert [row[0] for row in rows] == [3, 2, 0, 0, 0, 0, 2, 0, 0]
    assert rows[5][2] == 6 and rows[6][1] == 5
    assert all(row[3] == 0 for row in rows)  # Leave winner, normal, kind and M intact.


def test_reciprocal_reconnection(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    names = ("wf_reconnect_jacobian", "wf_gi_jacobian", "wf_spec_jacobian")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 values[]; };
    """ + "\n".join(function(common, name) for name in names) + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            vec3 a = vec3(0., 0., 1.);
            vec3 b = vec3(0., 0., (float(i) + 1.) / 16.);
            vec3 n = a;
            vec4 p = vec4(0., 0., 0., 1.);
            if (i == 64u) p.w = -1.;
            if (i == 65u) p.w = 0.;
            if (i == 66u) b.z = -1.;
            if (i == 67u) b = vec3(1., 0., 1.);
            values[i] = vec4(wf_gi_jacobian(a,b,p,n), wf_gi_jacobian(b,a,p,n),
                             wf_spec_jacobian(a,b,p,n), wf_spec_jacobian(b,a,p,n));
        }
    """)
    result = egl.buffer(reserve=68 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(68)
    egl.memory_barrier()
    values = unpack("=272f", result.read())
    for i in range(68):
        j = (16 / (i + 1)) ** 2 if i < 64 else [1, 0, 0, 2 ** -1.5][i - 64]
        for k, limit in ((0, 4), (2, 2.5)):
            pair = values[4*i+k:4*i+k+2]
            expected = (j, 1 / j) if 1 / limit <= j <= limit else (0, 0)
            assert pair == pytest.approx(expected)


def test_interleaved_glossy_history(egl):
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    names = ("wf_glossy_phase", "wf_glossy_draws", "wf_glossy_history")
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { uvec4 values[]; };
        struct Params { uvec4 seed; };
        Params own;
    """ + "\n".join(function(common, name) for name in names) + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            own.seed = uvec4(i, 0u, 0u, 0u);
            ivec2 p = ivec2(4, 2);
            // No valid hit. A scheduled glossy draw still counts as zero light.
            uint M = wf_glossy_draws(true, p, false, 0u);
            bool still = wf_glossy_history(true, M, p);
            bool moved = wf_glossy_history(true, M, p + ivec2(1, 0));
            bool regular = wf_glossy_draws(false, p, true, 3u) == 1u &&
                wf_glossy_draws(false, p, false, 0u) == 0u && wf_glossy_history(false, 0u, p);
            values[i] = uvec4(M, still, moved, regular);
        }
    """)
    result = egl.buffer(reserve=32)
    result.bind_to_storage_buffer(0)
    kernel.run(2)
    egl.memory_barrier()
    # A one-pixel shift from a previous diffuse turn cannot carry another
    # unopposed sample. A fresh draw can combine with either previous phase.
    assert unpack("=8I", result.read()) == (0, 1, 0, 1, 1, 1, 1, 1)

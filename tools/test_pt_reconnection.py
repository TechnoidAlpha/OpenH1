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

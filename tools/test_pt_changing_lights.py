"""Exercise secondary light selection with divergent lists and a stateful sampler."""
from struct import iter_unpack

from harness import function
from test_pt_stability import LT, egl


def test_secondary_light_order(egl):
    # An explicit light can reject its hit before consuming random numbers.
    # Record the state at each evaluation, including the draw after a flashlight.
    common = (LT / "lt2_pt_wf_common.glsl").read_text()
    shader = egl.compute_shader("""#version 430
        layout(local_size_x = 64) in;
        layout(std430, binding = 0) buffer Result { uvec4 events[]; };
        struct PtVertex { vec3 p; };
        struct Params { vec4 camera[1]; uvec4 seed; };
        Params pass, own;
        const uint WF_FLAG_PLAYABLE = 1u;
        uint id, count = 0u;
        uvec3 lt2_lights_at_ex(vec3 p) { return uvec3(10, id % 8u, 0); }
        uint lt2_light_row(uint index) { return index; }
        uint lt2_changing_flashlight(uvec2 range) { return (id & 32u) != 0u ? 77u : 0xffffffffu; }
        uint wf_next(inout uint h) { return h++; }
        uint lt2_sample_changing_fast(uvec3 range, uint word, out float probability) {
            probability = (id & 128u) == 0u ? 0.25 : 0.0;
            return (id & 256u) == 0u ? 100u + word : 0xffffffffu;
        }
        void wf_direct_suns_and_changing_det(PtVertex v, vec3 o, uint h, vec3 d, vec3 s, vec2 w,
            uint row, float weight, float target, uvec3 det, uint cell) {}
        void wf_direct_suns(PtVertex v, vec3 o, bool primary, uint h, vec3 d, vec3 s) {}
        void wf_eval_changing_light(PtVertex v, vec3 o, uint row, float weight, bool primary,
            bool sampled, inout uint h, vec3 d, vec3 s, vec2 w) {
            events[id * 8u + count++] = uvec4(row, uint(weight), uint(sampled), h);
            if (row != 77u || (id & 64u) != 0u) h += 2u;
        }
    """ + function(common, "wf_direct_suns_and_changing") + """
        void main() {
            id = gl_GlobalInvocationID.x;
            own.seed.w = (id >> 3u) & 1u;
            pass.camera[0] = vec4(0);
            PtVertex v = PtVertex(vec3((id & 16u) == 0u ? 17.0 : 18.0, 0, 0));
            vec3 d = vec3(0), s = vec3(0);
            vec2 w = vec2(0);
            uint h = 0u;
            wf_direct_suns_and_changing(v, v.p, h, false, d, s, w);
            events[id * 8u + 7u] = uvec4(count, h, 0, 0);
        }
    """)
    result = egl.buffer(reserve=512 * 8 * 16)
    result.bind_to_storage_buffer(0)
    shader.run(8)
    egl.memory_barrier()
    events = list(iter_unpack("=4I", result.read()))
    for case in range(512):
        n = case % 8
        if (case & 8) == 0 or n <= 1:
            expected = [(10 + i, 1, 0, 2 * i) for i in range(n)]
            state = 2 * n
        else:
            flashlight = (case & 32) != 0 and (case & 16) == 0
            expected = [(77, 1, 0, 0)] if flashlight else []
            state = 2 if flashlight and case & 64 else 0
            if case & (128 | 256):
                state += 1
            else:
                expected.append((100 + state, 4, 1, state + 1))
                state += 3
        assert events[8 * case:8 * case + len(expected)] == expected, case
        assert events[8 * case + 7] == (len(expected), state, 0, 0), case

"""Exercise the reconstruction fallback and output transfer on EGL."""
from struct import pack, unpack

import pytest

from harness import function
from test_pt_stability import LT, egl


def test_closest_compatible_texel(egl):
    guides = (LT / "lt2_pt_guides.comp").read_text()
    kernel = egl.compute_shader("""#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { ivec4 values[]; };
        struct Params { ivec4 corners, rectangle, read; };
        Params own, pass;
        const uint LT2_IMAGE_INPUTS = 0u, LT2_IMAGE_GUIDES = 1u, LT2_INPUT_PRESENT = 1u;
        uint mask, reads = 0u;
        uvec4 lt2_fetch_uint(uint id, ivec2 q) {
            if (id == LT2_IMAGE_INPUTS) ++reads;
            uint bit = 1u << uint(q.y * 2 + q.x);
            return uvec4(0u, (mask & bit) != 0u ? 1u : 0u, floatBitsToUint(1.), 0u);
        }
        vec3 lt2_pixel_ray(ivec2 q, uint owner) { return vec3(0., 0., 1.); }
        vec3 lt2_unfold(vec2 n) { return vec3(0., 0., 1.); }
    """ + function(guides, "lighting_texel") + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            mask = i / 25u;
            ivec2 p = ivec2(i % 5u, (i / 5u) % 5u);
            own.corners = ivec4(0, 0, 5, 5);
            own.read.x = 2;
            pass.corners = pass.rectangle = ivec4(0, 0, 2, 2);
            ivec2 q;
            vec3 n = vec3(0., 0., 1.);
            bool valid = lighting_texel(p, uvec4(0u), uvec4(0u, 0u, floatBitsToUint(1.), 0u), n, n, q);
            values[i] = ivec4(valid ? q : ivec2(-1), reads, 0);
        }
    """)
    result = egl.buffer(reserve=400 * 16)
    result.bind_to_storage_buffer(0)
    kernel.run(400)
    egl.memory_barrier()
    values = unpack("=1600i", result.read())
    for i in range(400):
        x, y, reads, _ = values[4 * i:4 * i + 4]
        u, v = (i % 5 - 2) * .4 + .5, ((i // 5) % 5 - 2) * .4 + .5
        candidates = [(xx, yy) for yy in range(2) for xx in range(2)
                      if i // 25 & (1 << (2 * yy + xx)) and abs(xx - u) < 1 and abs(yy - v) < 1]
        assert (x, y) == min(candidates, key=lambda q: round((q[0] - u)**2 + (q[1] - v)**2, 5),
                             default=(-1, -1))
        if i // 25 == 15:
            assert reads == 1


@pytest.mark.parametrize("mode,scale", [(0, 1), (1, 2), (2, 1)])
def test_transfer(egl, mode, scale):
    shader = (LT / "lt2_pt_rr_transfer.comp").read_text()
    shader = shader.split('#include "pt_display.glsl"', 1)[1]
    shader = shader.replace("layout(push_constant)", "layout(std140, binding = 3)")
    kernel = egl.compute_shader("#version 430\n" + (LT / "pt_display.glsl").read_text() + shader)
    params = egl.buffer(pack("=4I", mode, 0, 0, 0))
    params.bind_to_uniform_block(3)
    src = [0., .25, .75, .8, .81, .95, 1., 1.5] * 2
    scene = egl.texture((16, 1), 4, pack("=64f", *(v for r in src for v in (r, r, r, .5))), dtype="f4")
    guide = egl.texture((16 // scale, 1), 4, pack(f"={64 // scale}f",
                        *(v for i in range(16 // scale) for v in (0., 0., 0., float(i * scale >= 8)))), dtype="f4")
    target = egl.texture((16, 1), 4, dtype="f2")
    scene.use(0)
    guide.use(1)
    target.bind_to_image(2, read=False, write=True)
    kernel.run(2)
    egl.memory_barrier()
    values = unpack("=64e", target.read())
    assert values[3::4] == (.5,) * 16

    def inverse(x):
        return .8 + .2 * (x - .8) / (1 - x)

    for i, value in enumerate(src):
        linear = value if mode == 1 else value**2.2
        if i >= 8 and linear > .8:
            if mode != 1:
                join = 1 - .2 * .125**.5
                linear = inverse(linear) if linear < join else inverse(join) + 8 * (linear - join)
            if mode != 0:
                linear = .8 + .2 * (linear - .8) / (linear - .6)
        expected = linear if mode == 0 else linear**(1 / 2.2)
        assert values[4 * i] == pytest.approx(expected, rel=.001)

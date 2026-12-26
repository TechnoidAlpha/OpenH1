"""Run the wavefront queue and hash accumulation paths on a subgroup-capable GPU."""
from struct import iter_unpack, pack, unpack

import pytest

from harness import function
from test_pt_stability import LT, egl


def subgroup_kernel(egl, source, width=64):
    if "GL_KHR_shader_subgroup" not in egl.extensions:
        pytest.skip("requires EGL subgroup support")
    return egl.compute_shader("""#version 430
        #extension GL_KHR_shader_subgroup_basic : require
        #extension GL_KHR_shader_subgroup_ballot : require
        #extension GL_KHR_shader_subgroup_arithmetic : require
        layout(local_size_x = GROUP_SIZE) in;
        layout(std430, binding = 0) buffer Output { uint data[]; };
    """.replace("GROUP_SIZE", str(width)) + source)


@pytest.mark.parametrize("buckets,maximum", [(8, 3), (12, 1)])
@pytest.mark.parametrize("width", [64, 128, 320])
def test_queue_offsets(egl, buckets, maximum, width):
    # Larger groups exercise multiple subgroup reservations and the
    # bounded-memory fallback even on devices with 64-lane subgroups.
    budget = (LT / "lt2_pt_wf_budget.glsl").read_text()
    kernel = subgroup_kernel(egl, f"""
        #define WF_RES_ELIGIBLE_BIT 4u
        #define WF_QUEUE_BUCKETS {buckets}u
    """ + budget + """
        void main() {
            uint index = gl_GlobalInvocationID.x, lane = gl_LocalInvocationIndex;
            uint at = index * 4u;
            uint bucket = data[at], count = data[at+1u];
            if (lane < WF_QUEUE_BUCKETS)
                s_bucket_count[lane] = 0u;
            barrier();
            data[at+2u] = wf_queue_offset(bucket, count);
            data[at+3u] = s_bucket_count[bucket];
        }
    """, width)
    records = []
    for group in range(128):
        for lane in range(width):
            bucket = (group * lane + lane // 5) % buckets if group > 2 else 0
            count = (lane ^ (group * 7) ^ (lane >> 2)) % (maximum + 1) if group > 1 else group * maximum
            records.extend((bucket, count, 0, 0))
    buf = egl.buffer(pack(f"={len(records)}I", *records))
    buf.bind_to_storage_buffer(0)
    kernel.run(128)
    egl.memory_barrier()
    rows = list(iter_unpack("=4I", buf.read()))
    for start in range(0, len(rows), width):
        group = rows[start:start + width]
        for bucket in range(buckets):
            matches = [(n, off, total) for b, n, off, total in group if b == bucket]
            expected = sum(n for n, _, _ in matches)
            slots = [off + i for n, off, _ in matches for i in range(n)]
            assert all(total == expected for _, _, total in matches)
            assert sorted(slots) == list(range(expected))


@pytest.mark.parametrize("cells", [1, 2, 11, 64])
def test_cache_sums(egl, cells):
    sharc = (LT / "lt2_pt_sharc.glsl").read_text()
    kernel = subgroup_kernel(egl, """
        #define WF_HAVE_SUBGROUP_SHARC
        #define SHARC_SCALE 1024.0
        #define SHARC_MAX_ACCUM_SAMPLES 4096u
        #define SHARC_BUF 0
        #define SHARC_W_ACCUM_R 0u
        #define SHARC_W_ACCUM_G 1u
        #define SHARC_W_ACCUM_B 2u
        #define SHARC_W_ACCUM_N 3u
        layout(std430, binding = 1) buffer Cache { uint words[]; } lt2_buffers[1];
        uniform uint cells;
    """ + function(sharc, "sharc_add_sample") + """
        void main() {
            uint lane = gl_LocalInvocationIndex;
            if ((lane % 7u) != 0u)
                sharc_add_sample((lane % cells) * 4u, vec3(lane, 2u * lane, lane & 1u) / SHARC_SCALE);
        }
    """)
    kernel["cells"].value = cells
    buf = egl.buffer(reserve=cells * 16)
    buf.clear()
    buf.bind_to_storage_buffer(1)
    kernel.run()
    egl.memory_barrier()
    values = unpack(f"={cells * 4}I", buf.read())
    for cell in range(cells):
        lanes = [lane for lane in range(64) if lane % cells == cell and lane % 7]
        assert values[4 * cell:4 * cell + 4] == (
            sum(lanes), 2 * sum(lanes), sum(lane & 1 for lane in lanes), len(lanes))

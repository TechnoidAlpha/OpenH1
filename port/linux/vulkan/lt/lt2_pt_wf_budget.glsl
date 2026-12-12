// One diffuse history byte. Bit 8 marks the winner, bits 9..11 are
// consecutive frames without a draw, bits 12..15 are the relative
// change in the demodulated estimate. Black/invalid paths always refresh.
#ifndef WF_GI_REFRESH
#define WF_GI_REFRESH 1
#endif

uint wf_gi_confidence(uint previous, bool fresh, float before, float after)
{
    if (!(after > 0.0) || !(before > 0.0))
        return 15u << 12u;
    uint age = fresh ? 0u : min(7u, ((previous >> 9u) & 7u) + 1u);
    float change = abs(after - before) / max(after, before);
    float deviation = float((previous >> 12u) & 15u);
    // Drop confidence at once on a change, rebuild it only on fresh draws.
    deviation = max(ceil(32.0 * change), fresh ? floor(0.75 * deviation) : deviation);
    return (age << 9u) | (uint(min(deviation, 15.0)) << 12u);
}

bool wf_gi_defer(uint meta, uint phase)
{
    uint draws = (meta >> 3u) & 31u;
    uint age = (meta >> 9u) & 7u;
    uint deviation = (meta >> 12u) & 15u;
    if ((meta & WF_RES_ELIGIBLE_BIT) == 0u || (meta & 3u) == 0u || draws < 6u || deviation > 5u || age >= 6u)
        return false;
    // A smooth estimate can skip three of four diffuse draws. A
    // checkerboard receiver already draws diffuse only every other frame.
    uint mask = deviation <= 2u && draws >= 12u ? 3u : 1u;
    return (phase & mask) != 0u;
}

#ifdef WF_QUEUE_BUCKETS
// Each invocation contributes 0..3 consecutive rays or 0..1 material hits.
// Intersect ballots for the bucket index bits to get all peers in one pass.
// The two count bits give the weighted prefix within that peer set.
shared uint s_bucket_count[WF_QUEUE_BUCKETS];
shared uint s_subgroup_start[4 * WF_QUEUE_BUCKETS];

uint wf_queue_offset(uint bucket, uint count)
{
    if (gl_NumSubgroups > 4u)
    {
        // Small subgroups have little contention. Keep shared memory bounded.
        uint offset = count > 0u ? atomicAdd(s_bucket_count[bucket], count) : 0u;
        barrier();
        return offset;
    }

    uvec4 peers = uvec4(~0u);
    for (uint bit = 1u; bit < WF_QUEUE_BUCKETS; bit <<= 1u)
    {
        bool set = (bucket & bit) != 0u;
        uvec4 mask = subgroupBallot(set);
        peers &= set ? mask : ~mask;
    }
    uvec4 lo = peers & subgroupBallot((count & 1u) != 0u);
    uvec4 hi = peers & subgroupBallot((count & 2u) != 0u);
    uint offset = subgroupBallotExclusiveBitCount(lo) + 2u * subgroupBallotExclusiveBitCount(hi);
    uint index = gl_SubgroupID * WF_QUEUE_BUCKETS + bucket;
    uint total = subgroupBallotBitCount(lo) + 2u * subgroupBallotBitCount(hi);
    if (count > 0u && offset == 0u)
        s_subgroup_start[index] = atomicAdd(s_bucket_count[bucket], total);
    barrier();
    return count > 0u ? s_subgroup_start[index] + offset : 0u;
}
#endif
